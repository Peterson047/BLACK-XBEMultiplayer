#include "coop_replication.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "core/log.h"
#include "mp_adapter.h"
#include "coop_client.h"
#include "mp_combat.h"
#include "coop_pickups.h"
#include "coop_registry.h"
#include "mp_world.h"
#include "layout.h"
#include "net/coop_protocol.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"

using namespace kernel;

namespace {

namespace wire = net::coop::repl;
namespace pure = game::coop::repl;
namespace registry = game::coop::registry;

constexpr uint32_t kSnapshotMs = 50;      // the cadence, in host engine time
constexpr uint32_t kTombWindowMs = 500;   // a tomb goes in every snapshot for this long
constexpr uint32_t kLiveSetEvery = 20;    // 1 Hz
constexpr uint32_t kDefPeriodMs = 10000;  // the guaranteed refresh of a definition
constexpr uint32_t kDefFirstSends = 3;    // a new definition, in this many snapshots in a row
constexpr uint64_t kActiveMs = 2000;      // the guest: v2 is being received
constexpr uint64_t kBindRetryMs = 500;
constexpr uint64_t kBindGiveUpMs = 5000;
constexpr float kSearchDistance = 2.0f;
constexpr uint32_t kWorldObjects = 0x5CB4;
constexpr uint32_t kObjectNext = 0xB0;
constexpr uint32_t kObjectType = 0xC4;
constexpr uint32_t kObjectInWorld = 0x13B;
constexpr uint32_t kActorAlive = 0, kActorRecycled = 1, kActorDead = 2, kActorDying = 4;
constexpr uint32_t kStatePeriodMs = 3000;  // the guaranteed refresh of an object, a destructible, an item
constexpr uint64_t kDropGiveUpMs = 10000;  // a drop waits longer: the guest's soldier drops when it dies here
constexpr uint64_t kDropReplayMs = 1500;   // a drop of the host the guest did not make by then is made here
constexpr uint64_t kOrphanDropMs = 4000;   // a drop of the guest no drop of the host took by then is the guest's alone
constexpr uint32_t kDropWeapon = 0x001EA8A0;  // (actor, [+0x308], [+0x30C]), `ret 0xC`
constexpr uint32_t kDropOther = 0x001E7090;   // the same arguments
constexpr uint32_t kActorDropArgA = 0x308, kActorDropArgB = 0x30C;
constexpr uint32_t kActorDropRoll = 0x2C5;
// The object's matrix: the right, up and front rows and the position, each
// four floats (the fourth is not read).
constexpr uint32_t kObjectMatrix = 0x70;
constexpr uint32_t kObjectPosition = 0xA0;
constexpr uint32_t kObjectBody = 0xB4;      // the body of physics, when it has one
constexpr uint32_t kObjectReleased = 0x13A;
constexpr uint32_t kObjectDone = 0x13E;
constexpr uint32_t kObjectLife = 0x1A0;     // type 3: the life; type 4: the parts (12 bytes: life, stage)
constexpr uint32_t kObjectStage = 0x1A4;    // type 3
constexpr uint32_t kObjectTaken = 0x1A8;    // type 4: a byte a part, 6 apart (pending)
constexpr uint32_t kObjectPartCount = 0x1F5;
constexpr uint32_t kItemFlags = 0x152;      // & 8: the script hides it; & 4: the script showed it
constexpr uint32_t kItemTaken = 0x154;
constexpr uint32_t kLetGo = 0x001DDF50;     // ESI = the object: it goes to the physics
constexpr uint32_t kSetMatrix = 0x001CE6C0; // EAX = the object, ECX = 16 floats
constexpr uint32_t kShowItem = 0x001E4530;  // ECX = the item, [esp+4] = 0: the script's show
constexpr uint32_t kUnlink = 0x001CE270;    // ESI = the object, [esp+4] = a byte (0: not out of the lists of 0x0015F3E0)

// BLACK_COOP_REPL_SHOW=1: an item the host's script showed (linked) is shown
// on the guest through the script's own sub_001E4530. Off: in a played
// session the guest died in the physics of the bullets 17 ms after showing an
// item the host's script made at the end of the level (item 83319300, not of
// the pool of 0x002D0D64), most likely an object the guest's own script never
// set up; the item stays hidden on the guest until this is understood.
bool ShowItems() {
    static const bool on = [] { const char* v = std::getenv("BLACK_COOP_REPL_SHOW"); return v && v[0] == '1'; }();
    return on;
}

// An object the host's world no longer has (a tomb, or absent from two
// LiveSets) leaves the guest's through the engine's unlink: by default the
// destructibles (types 3 and 4: a wall the host broke and unlinked takes its
// collision with it), every type with BLACK_COOP_REPL_REMOVE=1, none with =0.
bool RemoveObject(uint32_t type) {
    static const int mode = [] {
        const char* v = std::getenv("BLACK_COOP_REPL_REMOVE");
        return v ? (v[0] == '1' ? 2 : 0) : 1;
    }();
    return mode == 2 || (mode == 1 && (type == 3 || type == 4));
}

// The scheduler's keys: the class of the record in the high half.
enum KeyClass : uint32_t { kKeyDef = 1, kKeyObject = 2, kKeyDestruct = 3, kKeyPickup = 4 };
uint32_t Key(KeyClass c, uint16_t netid) { return (uint32_t(c) << 16) | netid; }

void ReadMatrix(uint32_t object, float m[12]) {
    for (int row = 0; row < 4; ++row)
        for (int i = 0; i < 3; ++i) m[row * 3 + i] = G<float>(object + kObjectMatrix + row * 16 + i * 4);
}

bool Finite(const float* v, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (!std::isfinite(v[i])) return false;
    return true;
}

uint64_t LocalMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
}

float Length3(const float* a, const float* b) {
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// ---------------------------------------------------------------------------
// The host's writer. The engine's thread only.
struct HostActor {
    float last_pos[3] = {0, 0, 0};
    uint16_t last_yaw = 0;
    int16_t last_pitch = 0;
    float frame_pos[3] = {0, 0, 0};
    uint32_t last_ms = 0;
    bool have = false;
    bool have_frame = false;
    bool teleport = false;
};

// An object of the host: its motion, and what was last scheduled of its
// destruction and of its item.
struct HostObject {
    pure::ObjectMotionWatch motion;
    float frame_pos[3] = {0, 0, 0};
    bool have_frame = false;
    bool teleport = false;
    uint32_t destruct_hash = 0;
    bool destruct_known = false;
    uint8_t pickup_flags = 0;
    bool pickup_known = false;
};

struct Writer {
    double host_ms = 0.0;
    uint32_t last_snap_ms = 0;
    bool have_snap = false;
    uint32_t snap_seq = 0;
    uint32_t epoch = 0;
    std::unordered_map<uint16_t, HostActor> actors;
    std::unordered_map<uint16_t, HostObject> objects;
    std::unordered_map<uint16_t, uint32_t> def_revision;  // netid -> the revision last scheduled
    // A new (or changed) definition goes in kDefFirstSends snapshots in a
    // row: the guest binds a drop by it within seconds (its own drop waits
    // kOrphanDropMs), and a lost one would wait for the refresh of 10 s.
    std::unordered_map<uint16_t, uint32_t> def_sends;
    pure::PriorityScheduler scheduler;
    // The second of the bandwidth line.
    uint32_t bw_start_ms = 0;
    uint64_t bw_bytes = 0;
    uint32_t bw_parts = 0, bw_snaps = 0, bw_actors = 0, bw_defs = 0, bw_tombs = 0, bw_live = 0, bw_full = 0;
    uint32_t bw_objects = 0, bw_matrices = 0, bw_destructs = 0, bw_pickups = 0;
    // The whole round.
    uint64_t total_bytes = 0;
    uint32_t total_snaps = 0, total_parts = 0, total_refused = 0;
    uint32_t round_snaps = 0;  // the snapshots of this round (the summary's `snapshots`)
    // The shots of the soldiers (NoteActorShot), by the actor's address: the
    // count and the host's time of the last one.
    struct Shots {
        uint32_t count = 0;
        double ms = -1.0e9;
    };
    std::unordered_map<uint32_t, Shots> shots;
} g_writer;
// A soldier is firing for this long after its last shot.
constexpr double kFiringMs = 300.0;

std::atomic<uint32_t> g_pending_epoch{0};
std::atomic<bool> g_host_reset{false};
std::atomic<bool> g_guest_reset{false};
// The guest: the v2 stream drives the actors. The engine's thread writes it,
// the thread of the network reads it (ApplySnapshot).
std::atomic<bool> g_driving{false};
// The guest's engine time (ms), the sum of its frames' dt. The host's clock
// is sampled against it and not against the wall clock: the two engines run
// their frames at a fixed dt, slower than the wall when the frame rate
// drops (measured under Xvfb: 25 frames a second of 1/30 s, 0.8 s of engine
// time per second), and the host's time only matches the guest's own time,
// not the wall's.
std::atomic<uint64_t> g_engine_ms{0};
double g_engine_ms_exact = 0.0;
// The guest: the bound actors the host has dead and the guest alive, for
// longer than kDeadMismatchMs (the engine's thread counts, the summary reads).
constexpr uint64_t kDeadMismatchMs = 2000;
std::atomic<uint32_t> g_dead_mismatch{0};
// The guest: the host's frame of the moment the guest draws (the world dump
// goes by it), 0 before the first snapshot.
std::atomic<uint32_t> g_host_frame{0};

wire::ActorRec MakeActorRec(const registry::Entry& e, HostActor& h, uint32_t now_ms) {
    if (e.lingering) {
        // Out of the live list, dead: its last pose, its slot not read.
        wire::ActorRec r{};
        r.type = wire::kActor;
        r.netid = e.netid;
        r.flags = wire::kActorRecDead;
        std::memcpy(r.pos, h.have ? h.last_pos : e.last_pos, sizeof r.pos);
        r.yaw = h.last_yaw;
        r.pitch = h.last_pitch;
        r.state = uint8_t(kActorDead);
        return r;
    }
    auto& world = game::coop::World::Get();
    net::coop::ActorState state{};
    world.ReadActorState(e.address, &state);
    wire::ActorRec r{};
    r.type = wire::kActor;
    r.netid = e.netid;
    std::memcpy(r.pos, state.pos, sizeof r.pos);
    const uint32_t actor_state = R32(e.address + layout::coop::kActorState);
    if (actor_state == kActorDead || state.health <= 0.0f || e.died) r.flags |= wire::kActorRecDead;
    if (actor_state == kActorDying) r.flags |= wire::kActorRecDying;
    if (h.teleport) r.flags |= wire::kActorRecTeleport;
    h.teleport = false;
    if (h.have && now_ms != h.last_ms) {
        const float dt = float(now_ms - h.last_ms) / 1000.0f;
        if (dt > 0.0f && dt < 1.0f && !(r.flags & wire::kActorRecTeleport))
            for (int i = 0; i < 3; ++i) r.vel[i] = pure::QuantVelocity((state.pos[i] - h.last_pos[i]) / dt);
    }
    std::memcpy(h.last_pos, state.pos, sizeof h.last_pos);
    h.last_ms = now_ms;
    h.have = true;
    r.yaw = pure::QuantYaw(state.yaw);
    r.pitch = pure::QuantPitch(state.pitch);
    h.last_yaw = r.yaw;
    h.last_pitch = r.pitch;
    r.health = pure::QuantHealth(state.health);
    r.state = uint8_t(actor_state);
    // The state of its animation record and, for the aim (13), its angle;
    // the shots counted since it was made (the guest plays each new one).
    r.anim = uint8_t(R32(e.address + 0x32C));
    uint32_t shots = 0;
    if (const auto it = g_writer.shots.find(e.address); it != g_writer.shots.end()) {
        shots = it->second.count;
        if (g_writer.host_ms - it->second.ms < kFiringMs) r.flags |= wire::kActorRecFiring;
    }
    if (r.anim == 13) r.flags |= wire::kActorRecAiming;
    r.fire = pure::PackFire(shots, G<float>(e.address + 0x32C + 8));
    return r;
}

wire::DefRec MakeDefRec(const registry::Entry& e) {
    wire::DefRec d{};
    d.type = wire::kDef;
    d.kind = e.def_kind ? e.def_kind : e.kind == registry::Kind::kActor ? wire::kDefActor : wire::kDefObject;
    d.netid = e.netid;
    d.aux = e.dropper;
    d.routine = e.routine;
    d.ordinal = e.ordinal;
    d.host_address = e.address;
    d.key_a = e.key_a;
    d.key_b = e.key_b;
    d.class_or_gen = e.class_or_gen;
    d.obj_type = e.obj_type;
    for (int i = 0; i < 3; ++i) d.pos[i] = G<float>(e.address + layout::coop::kActorPosition + i * 4);
    for (float& v : d.pos)
        if (!std::isfinite(v)) v = 0.0f;
    return d;
}

uint32_t DefKey(uint16_t netid) { return Key(kKeyDef, netid); }

// An object's pose: a quaternion when its rows are a rotation, the whole
// matrix when they are not (a scale, a mirror). Returns the size written.
size_t MakeObjectRecord(const registry::Entry& e, HostObject& h, uint8_t* out, bool* matrix) {
    float m[12];
    ReadMatrix(e.address, m);
    if (!Finite(m, 12)) return 0;
    uint8_t flags = 0;
    if (h.motion.AtRest()) flags |= wire::kObjectRest;
    if (R32(e.address + kObjectBody)) flags |= wire::kObjectBody;
    if (h.teleport) flags |= wire::kObjectTeleport;
    if (!G<uint8_t>(e.address + kObjectInWorld)) flags |= wire::kObjectHidden;
    wire::ObjectRec r{};
    if (pure::RowsToQuat(m, r.quat)) {
        r.type = wire::kObject;
        r.flags = flags;
        r.netid = e.netid;
        std::memcpy(r.pos, m + 9, sizeof r.pos);
        std::memcpy(out, &r, sizeof r);
        *matrix = false;
        h.teleport = false;
        h.motion.Sent(m);
        return sizeof r;
    }
    wire::ObjectMatrixRec x{};
    x.type = wire::kObjectMatrix;
    x.flags = flags;
    x.netid = e.netid;
    std::memcpy(x.rows, m, sizeof x.rows);
    std::memcpy(out, &x, sizeof x);
    *matrix = true;
    h.teleport = false;
    h.motion.Sent(m);
    return sizeof x;
}

// A destructible's state: the life and stage of its one life (type 3) or of
// each part (type 4), and whether it is done and was let go.
bool ReadDestruct(uint32_t object, uint16_t netid, wire::DestructHead* head, std::vector<wire::DestructPart>* parts) {
    const uint32_t type = R32(object + kObjectType);
    if (type != 3 && type != 4) return false;
    *head = {};
    head->type = wire::kDestruct;
    head->netid = netid;
    head->kind = uint8_t(type);
    if (G<uint8_t>(object + kObjectDone)) head->flags |= 1;
    if (G<uint8_t>(object + kObjectReleased)) head->flags |= 2;
    parts->clear();
    auto stage8 = [](uint32_t v) { return int8_t(std::clamp<int32_t>(int32_t(v), -128, 127)); };
    auto life = [](float v) { return std::isfinite(v) ? v : 0.0f; };
    if (type == 3) {
        wire::DestructPart p{};
        p.life = life(G<float>(object + kObjectLife));
        p.stage = stage8(R32(object + kObjectStage));
        parts->push_back(p);
    } else {
        const uint32_t table = R32(object + kObjectLife);
        const uint32_t taken = R32(object + kObjectTaken);
        const uint32_t count = std::min<uint32_t>(G<uint8_t>(object + kObjectPartCount), wire::kMaxDestructParts);
        if (table && mem::IsCommitted(table))
            for (uint32_t i = 0; i < count; ++i) {
                wire::DestructPart p{};
                p.life = life(G<float>(table + i * 0xC));
                p.stage = stage8(R32(table + i * 0xC + 4));
                p.taken = taken && mem::IsCommitted(taken) ? G<uint8_t>(taken + i * 6) : 0;
                parts->push_back(p);
            }
    }
    head->part_count = uint8_t(parts->size());
    return true;
}

uint8_t PickupFlags(uint32_t item) {
    uint8_t flags = 0;
    if (G<uint8_t>(item + kItemTaken)) flags |= 1;
    if (G<uint8_t>(item + kObjectInWorld)) flags |= 2;
    if (G<uint8_t>(item + kItemFlags) & 8) flags |= 4;
    return flags;
}

// The probe (BLACK_COOP_PROBE_REPL=<frames>): every <frames>, each side says
// where each actor of a NetId is, so the two can be compared by NetId
// (the guest draws 100 ms behind: a still actor is at the same place).
uint32_t ProbeEvery() {
    static const uint32_t every = [] {
        const char* v = std::getenv("BLACK_COOP_PROBE_REPL");
        return v ? uint32_t(std::max(0, std::atoi(v))) : 0u;
    }();
    return every;
}

void ProbeActor(const char* side, uint16_t netid, uint32_t actor, uint32_t frame, double host_ms) {
    // The facing: the front row of the matrix (+0x90), in degrees.
    const float facing = std::atan2(G<float>(actor + 0x90), G<float>(actor + 0x98)) * 57.29578f;
    LOGI("coop: repl what=probe side=%s frame=%u host_ms=%.0f netid=%u actor=%08X state=%u pos=%.3f,%.3f,%.3f facing=%.1f "
         "anim=%u",
         side, frame, host_ms, netid, actor, R32(actor + layout::coop::kActorState),
         G<float>(actor + layout::coop::kActorPosition), G<float>(actor + layout::coop::kActorPosition + 4),
         G<float>(actor + layout::coop::kActorPosition + 8), facing, R32(actor + 0x32C));
}

// Once a wall-clock second (the engine's time runs slower than the wall
// when the frame rate drops, and the bytes are the network's).
void LogBandwidth(uint32_t host_ms) {
    const uint32_t now_ms = uint32_t(LocalMs());
    if (!g_writer.bw_start_ms) g_writer.bw_start_ms = now_ms;
    if (now_ms - g_writer.bw_start_ms < 1000) return;
    if (net::coop::Verbose()) {
        const float seconds = float(now_ms - g_writer.bw_start_ms) / 1000.0f;
        const auto& sched = g_writer.scheduler;
        LOGI("coop: repl what=bw side=host bytes_per_s=%.0f parts=%u snaps=%u actors=%u defs=%u tombs=%u live=%u "
             "objects=%u matrices=%u destructs=%u pickups=%u full=%u def_worst_age=%.2f object_worst_age=%.2f "
             "destruct_worst_age=%.2f pickup_worst_age=%.2f sets_dropped=%u entities=%zu",
             double(g_writer.bw_bytes) / seconds, g_writer.bw_parts, g_writer.bw_snaps, g_writer.bw_actors,
             g_writer.bw_defs, g_writer.bw_tombs, g_writer.bw_live, g_writer.bw_objects, g_writer.bw_matrices,
             g_writer.bw_destructs, g_writer.bw_pickups, g_writer.bw_full, sched.WorstAge(host_ms, kKeyDef),
             sched.WorstAge(host_ms, kKeyObject), sched.WorstAge(host_ms, kKeyDestruct),
             sched.WorstAge(host_ms, kKeyPickup), game::coop::Adapter::Get().Session().GetWorldSetsDropped(),
             registry::Entries().size());
    }
    g_writer.bw_start_ms = now_ms;
    g_writer.bw_bytes = 0;
    g_writer.bw_parts = g_writer.bw_snaps = g_writer.bw_actors = g_writer.bw_defs = g_writer.bw_tombs = 0;
    g_writer.bw_live = g_writer.bw_full = 0;
    g_writer.bw_objects = g_writer.bw_matrices = g_writer.bw_destructs = g_writer.bw_pickups = 0;
}

// The records of the objects, the destructibles and the items: who is due
// (dirty, or past its refresh) is the scheduler's to say, with the distance
// to the partner's pawn as the weight.
void ScheduleObject(const registry::Entry& e, float weight) {
    HostObject& h = g_writer.objects[e.netid];
    // The refresh of each entity a little apart from the others' (2.25 to 3
    // s), so the ones first sent together do not all come due together.
    const uint32_t period = kStatePeriodMs - (e.netid % 16u) * 50u;
    g_writer.scheduler.Upsert(Key(kKeyObject, e.netid), 2.0f, period, weight);
    if (h.motion.Dirty() || h.teleport) g_writer.scheduler.MarkDirty(Key(kKeyObject, e.netid));
    if (e.obj_type == 3 || e.obj_type == 4) {
        wire::DestructHead head{};
        std::vector<wire::DestructPart> parts;
        g_writer.scheduler.Upsert(Key(kKeyDestruct, e.netid), 3.0f, period, weight);
        if (ReadDestruct(e.address, e.netid, &head, &parts)) {
            const uint32_t hash = pure::DestructHash(head, parts);
            if (!h.destruct_known || hash != h.destruct_hash) {
                h.destruct_known = true;
                h.destruct_hash = hash;
                g_writer.scheduler.MarkDirty(Key(kKeyDestruct, e.netid));
            }
        }
    }
    if (e.obj_type == 7) {
        g_writer.scheduler.Upsert(Key(kKeyPickup, e.netid), 2.0f, period, weight);
        const uint8_t flags = PickupFlags(e.address);
        if (!h.pickup_known || flags != h.pickup_flags) {
            h.pickup_known = true;
            h.pickup_flags = flags;
            g_writer.scheduler.MarkDirty(Key(kKeyPickup, e.netid));
        }
    }
}

void WriteSnapshot(uint32_t now_ms) {
    const auto& entries = registry::Entries();
    pure::PartWriter writer;
    uint32_t actors = 0, defs = 0, tombs = 0, live = 0, objects = 0, matrices = 0, destructs = 0, pickups = 0;
    bool full = false;
    // Always: every actor.
    for (const auto& e : entries) {
        if (e.kind != registry::Kind::kActor) continue;
        const wire::ActorRec r = MakeActorRec(e, g_writer.actors[e.netid], now_ms);
        if (writer.AddAlways(&r, sizeof r)) ++actors;
        else full = true;
    }
    // Always: the tombs of the last half second.
    for (const auto& t : registry::RecentTombs(now_ms, kTombWindowMs)) {
        const wire::TombRec r{wire::kTomb, t.reason, t.netid};
        if (writer.AddAlways(&r, sizeof r)) ++tombs;
        else full = true;
        g_writer.actors.erase(t.netid);
        g_writer.objects.erase(t.netid);
    }
    // Always, once a second: the LiveSet.
    const bool with_live = g_writer.snap_seq % kLiveSetEvery == 0;
    if (with_live) {
        wire::LiveSetRec r{};
        r.type = wire::kLiveSet;
        r.bit_count = wire::kLiveSetBits;
        for (const auto& e : entries) pure::LiveSetSet(&r, e.netid);
        if (writer.AddAlways(&r, sizeof r)) ++live;
        else full = true;
    }
    // The rest by priority: the definitions, the objects, the destructibles
    // and the items.
    const game::coop::PartnerPose partner = game::coop::World::Get().Partner();
    std::unordered_set<uint16_t> present;
    present.reserve(entries.size());
    for (const auto& e : entries) {
        present.insert(e.netid);
        if (e.lingering) continue;
        float pos[3];
        for (int i = 0; i < 3; ++i) pos[i] = G<float>(e.address + layout::coop::kActorPosition + i * 4);
        const float distance = Length3(pos, partner.position);
        const bool actor = e.kind == registry::Kind::kActor;
        const float weight = pure::DistanceWeight(std::isfinite(distance) ? distance : 1e9f);
        g_writer.scheduler.Upsert(DefKey(e.netid), actor ? 8.0f : 1.0f, kDefPeriodMs, actor ? 4.0f : weight);
        auto it = g_writer.def_revision.find(e.netid);
        if (it == g_writer.def_revision.end() || it->second != e.revision) {
            g_writer.def_revision[e.netid] = e.revision;
            g_writer.def_sends[e.netid] = 0;
        }
        if (g_writer.def_sends[e.netid] < kDefFirstSends) g_writer.scheduler.MarkDirty(DefKey(e.netid));
        if (!actor) ScheduleObject(e, weight);
    }
    for (auto it = g_writer.def_revision.begin(); it != g_writer.def_revision.end();) {
        if (present.count(it->first)) {
            ++it;
            continue;
        }
        for (KeyClass c : {kKeyDef, kKeyObject, kKeyDestruct, kKeyPickup}) g_writer.scheduler.Remove(Key(c, it->first));
        g_writer.objects.erase(it->first);
        g_writer.def_sends.erase(it->first);
        it = g_writer.def_revision.erase(it);
    }
    uint8_t record[sizeof(wire::DestructHead) + wire::kMaxDestructParts * sizeof(wire::DestructPart)];
    std::vector<wire::DestructPart> parts;
    uint32_t misses = 0;
    for (const uint32_t key : g_writer.scheduler.Order(now_ms)) {
        const uint16_t netid = uint16_t(key & 0xFFFF);
        const registry::Entry* e = registry::Find(netid);
        if (!e || e->lingering) continue;
        size_t size = 0;
        bool matrix = false;
        HostObject* h = nullptr;
        switch (KeyClass(key >> 16)) {
        case kKeyDef: {
            const wire::DefRec d = MakeDefRec(*e);
            std::memcpy(record, &d, sizeof d);
            size = sizeof d;
            break;
        }
        case kKeyObject: {
            // The pose is taken (and the motion marked sent) only when it fits.
            if (!writer.Fits(sizeof(wire::ObjectMatrixRec))) break;
            h = &g_writer.objects[netid];
            size = MakeObjectRecord(*e, *h, record, &matrix);
            break;
        }
        case kKeyDestruct: {
            wire::DestructHead head{};
            if (!ReadDestruct(e->address, netid, &head, &parts)) break;
            std::memcpy(record, &head, sizeof head);
            std::memcpy(record + sizeof head, parts.data(), parts.size() * sizeof(wire::DestructPart));
            size = sizeof head + parts.size() * sizeof(wire::DestructPart);
            break;
        }
        case kKeyPickup: {
            const wire::PickupRec r{wire::kPickup, PickupFlags(e->address), netid};
            std::memcpy(record, &r, sizeof r);
            size = sizeof r;
            break;
        }
        }
        if (!size) {
            // Nothing to send for it (or no room for a pose): it stays due.
            if (++misses > 8) break;
            continue;
        }
        if (!writer.AddOptional(record, size)) {
            // A big record that does not fit leaves room for small ones.
            if (++misses > 8 || size <= sizeof(wire::DefRec)) break;
            continue;
        }
        g_writer.scheduler.MarkSent(key, now_ms);
        switch (KeyClass(key >> 16)) {
        case kKeyDef:
            ++defs;
            ++g_writer.def_sends[netid];
            break;
        case kKeyObject: ++(matrix ? matrices : objects); break;
        case kKeyDestruct: ++destructs; break;
        case kKeyPickup: ++pickups; break;
        }
    }
    if (full) {
        static uint32_t logged = 0;
        if (logged++ % 100 == 0) LOGI("coop: repl what=full side=host snap=%u actors=%u", g_writer.snap_seq, actors);
    }

    wire::WorldHeader header{};
    header.snap_seq = g_writer.snap_seq;
    header.host_frame = R32(layout::coop::kFrameCount);
    header.host_time_ms = now_ms;
    auto encoded = writer.Encode(header);
    size_t bytes = 0;
    for (const auto& p : encoded) bytes += p.size();
    const size_t count = encoded.size();
    if (!game::coop::Adapter::Get().Session().PublishWorldParts(std::move(encoded))) {
        ++g_writer.total_refused;
        return;
    }
    ++g_writer.snap_seq;
    ++g_writer.total_snaps;
    ++g_writer.round_snaps;
    g_writer.total_parts += uint32_t(count);
    g_writer.total_bytes += bytes;
    ++g_writer.bw_snaps;
    g_writer.bw_parts += uint32_t(count);
    g_writer.bw_bytes += bytes;
    g_writer.bw_actors += actors;
    g_writer.bw_defs += defs;
    g_writer.bw_tombs += tombs;
    g_writer.bw_live += live;
    g_writer.bw_objects += objects;
    g_writer.bw_matrices += matrices;
    g_writer.bw_destructs += destructs;
    g_writer.bw_pickups += pickups;
    g_writer.bw_full += full ? 1 : 0;
}

// The teleport flag: an actor of the host that moved more than 4 u in one
// update of the world. The objects' motion is watched here too, each frame.
void TrackTeleports() {
    for (const auto& e : registry::Entries()) {
        if (e.lingering) continue;
        if (e.kind == registry::Kind::kObject) {
            HostObject& h = g_writer.objects[e.netid];
            float m[12];
            ReadMatrix(e.address, m);
            if (!Finite(m, 12)) continue;
            h.motion.Frame(m);
            if (h.have_frame && Length3(m + 9, h.frame_pos) > pure::kObjectLimits.teleport_distance) h.teleport = true;
            std::memcpy(h.frame_pos, m + 9, sizeof h.frame_pos);
            h.have_frame = true;
            continue;
        }
        HostActor& h = g_writer.actors[e.netid];
        float pos[3];
        for (int i = 0; i < 3; ++i) pos[i] = G<float>(e.address + layout::coop::kActorPosition + i * 4);
        if (h.have_frame && Length3(pos, h.frame_pos) > pure::kActorLimits.teleport_distance) h.teleport = true;
        std::memcpy(h.frame_pos, pos, sizeof pos);
        h.have_frame = true;
    }
}

// ---------------------------------------------------------------------------
// The guest's Reader: the thread of the network writes it, the engine's
// thread takes from it, both under its lock.
struct Track {
    pure::SampleRing ring;
    wire::ActorRec rec{};
    uint32_t host_frame = 0;
    pure::DeathWatch death;
    uint64_t last_ms = 0;
};

// An object of the host as the guest has it: its poses, the newest flags.
struct ObjectTrack {
    pure::ObjectRing ring;
    uint8_t flags = 0;
    uint64_t last_ms = 0;
};

// A destructible of the host: its newest state and since when it holds.
struct DestructTrack {
    wire::DestructHead head{};
    std::vector<wire::DestructPart> parts;
    uint32_t hash = 0;
    uint64_t changed_ms = 0;
};

bool SameDef(const wire::DefRec& a, const wire::DefRec& b) {
    return a.kind == b.kind && a.host_address == b.host_address && a.key_a == b.key_a && a.key_b == b.key_b &&
           a.class_or_gen == b.class_or_gen && a.obj_type == b.obj_type && a.aux == b.aux &&
           a.routine == b.routine && a.ordinal == b.ordinal;
}

// A NetId the host retired: what the guest last knew of it.
struct Gone {
    uint16_t netid = 0;
    uint8_t flags = 0;  // its last ActorRec's flags (dead, dying)
    bool has_def = false;
    wire::DefRec def{};
};
constexpr uint64_t kTombMemoryMs = 10000;  // a late record of a retired NetId is ignored this long

struct Reader {
    std::mutex mutex;
    std::unordered_map<uint16_t, Track> actors;
    std::unordered_map<uint16_t, ObjectTrack> objects;
    std::unordered_map<uint16_t, DestructTrack> destructs;
    std::unordered_map<uint16_t, wire::PickupRec> pickups;
    // The distinct snapshots of the round that came (a part of each, at
    // least): the summary's `snapshots`.
    uint32_t snaps = 0;
    std::deque<uint32_t> recent_snaps;
    // The host's frames of the newest snapshots and their host time: the
    // frame the guest draws (the world dump goes by it).
    std::deque<std::pair<uint32_t, uint32_t>> frames;
    std::unordered_map<uint16_t, wire::DefRec> defs;
    std::vector<wire::DefRec> new_defs;
    std::vector<Gone> gone;
    std::unordered_map<uint16_t, uint64_t> tombed;  // NetId -> local ms of its tomb
    pure::LatestWins latest;
    pure::HostClock clock;
    pure::AbsenceTracker absence;
    uint64_t last_part_ms = 0;
    uint32_t parts = 0, dropped = 0, tombs = 0, absent = 0, livesets = 0;
    uint64_t bytes = 0;

    void Forget(uint16_t netid, uint64_t now) {
        Gone g;
        g.netid = netid;
        if (auto a = actors.find(netid); a != actors.end()) g.flags = a->second.rec.flags;
        if (auto d = defs.find(netid); d != defs.end()) {
            g.has_def = true;
            g.def = d->second;
        }
        actors.erase(netid);
        objects.erase(netid);
        destructs.erase(netid);
        pickups.erase(netid);
        defs.erase(netid);
        latest.Forget(netid);
        absence.Forget(netid);
        tombed[netid] = now;
        gone.push_back(g);
    }
    bool Tombed(uint16_t netid, uint64_t now) {
        auto it = tombed.find(netid);
        if (it == tombed.end()) return false;
        if (now - it->second < kTombMemoryMs) return true;
        tombed.erase(it);
        return false;
    }
    void Clear() {
        actors.clear();
        objects.clear();
        destructs.clear();
        pickups.clear();
        snaps = 0;
        recent_snaps.clear();
        frames.clear();
        defs.clear();
        tombed.clear();
        new_defs.clear();
        gone.clear();
        latest.Clear();
        clock.Reset();
        absence.Clear();
        last_part_ms = 0;
        parts = dropped = tombs = absent = livesets = 0;
        bytes = 0;
    }
} g_reader;

uint32_t DropPercent() {
    static const uint32_t pct = [] {
        const char* v = dev::Env("BLACK_COOP_TEST_DROP_WORLD");
        return v ? uint32_t(std::clamp(std::atoi(v), 0, 100)) : 0u;
    }();
    return pct;
}

// ---------------------------------------------------------------------------
// The guest, the engine's thread.
struct LocalIdent {
    uint8_t kind = 0;  // wire::DefKind
    uint32_t local = 0;
    uint32_t key_a = 0, key_b = 0, class_or_gen = 0;
    uint16_t type = 0;
    wire::DefRec def{};  // the host's definition it was bound for (kind 0: the spawn)
};

struct Pending {
    wire::DefRec def{};
    uint64_t first_ms = 0;
    uint64_t next_ms = 0;
};

struct Guest {
    pure::BindingTable bindings;
    std::unordered_map<uint16_t, LocalIdent> idents;
    std::unordered_map<uint16_t, Pending> pending;
    std::unordered_map<uint16_t, wire::DefRec> defs;  // the newest definition of each NetId
    std::unordered_set<uint16_t> given_up;
    std::unordered_set<uint16_t> gone;
    pure::RenderClock render;
    std::vector<game::coop::repl::ActorView> views;
    // The last record of each bound actor: a tomb takes the Reader's track,
    // and the release still has to know whether the host's actor died.
    struct LastRec {
        wire::ActorRec rec{};
        uint32_t host_frame = 0;
        pure::DeathWatch death;
    };
    std::unordered_map<uint16_t, LastRec> last_recs;
    struct Orphan {
        wire::DefRec def{};
        uint8_t flags = 0;
        uint64_t until_ms = 0;
    };
    std::vector<Orphan> orphans;
    // What the guest did to each bound object: the let go, the tries of a
    // destructible behind the host's, the show of an item.
    struct ObjectState {
        bool let_go = false;
        bool shown = false;
        bool stuck_logged = false, mismatch_logged = false;
        uint32_t tries = 0;
        uint32_t guest_hash = 0;
    };
    std::unordered_map<uint16_t, ObjectState> objects;
    // The guest's own drops, numbered as the host numbers them.
    pure::DropBook drops;
    pure::DropOrdinals drop_ordinals;
    // The NetId each local actor had last: a soldier drops while it dies,
    // and its binding may be gone by then.
    std::unordered_map<uint32_t, uint16_t> actor_netids;
    // The drops of the host the guest's soldier did not make (the engine
    // rolls whether a soldier drops its weapon): made again here, once per
    // dropper and routine.
    std::unordered_set<uint32_t> replayed_drops;
    bool driving = false;
    bool logged_source = false;
    uint64_t last_object_check_ms = 0;
    uint64_t last_stats_ms = 0;
    uint32_t paired = 0xFFFFFFFFu, unpaired = 0xFFFFFFFFu, missing = 0xFFFFFFFFu;
    uint64_t last_pair_log_ms = 0;
    // The bindings, by how.
    uint32_t bind_address = 0, bind_search = 0, bind_spawn = 0, bind_failed = 0, rebinds = 0, bind_drop = 0;
    uint32_t unbound_actor = 0, unbound_object = 0, unbound_drop = 0, unbound_logged = 0;
    // What was written into the guest's objects, all along.
    uint32_t object_writes = 0, let_go = 0, shown = 0, taken = 0, guest_drops = 0, orphan_drops = 0, drop_replays = 0;
    uint32_t destruct_replays = 0, destruct_stuck = 0, parts_mismatch = 0, removed = 0;
    // The interpolation, the last second.
    float max_extrap_ms = 0.0f;
    uint32_t held = 0, stepped = 0, frames = 0;
    double max_clock_err = 0.0;

    void Clear() {
        bindings.Clear();
        idents.clear();
        last_recs.clear();
        orphans.clear();
        pending.clear();
        defs.clear();
        given_up.clear();
        gone.clear();
        render.Reset();
        views.clear();
        objects.clear();
        drops.Clear();
        drop_ordinals.Clear();
        actor_netids.clear();
        replayed_drops.clear();
        paired = unpaired = missing = 0xFFFFFFFFu;
        bind_address = bind_search = bind_spawn = bind_failed = rebinds = bind_drop = 0;
        unbound_actor = unbound_object = unbound_drop = unbound_logged = 0;
        object_writes = let_go = shown = taken = guest_drops = orphan_drops = drop_replays = 0;
        destruct_replays = destruct_stuck = parts_mismatch = removed = 0;
    }
} g_guest;

const char* KindName(uint8_t kind) {
    switch (kind) {
    case wire::kDefActor: return "actor";
    case wire::kDefObject: return "object";
    case wire::kDefPickup: return "pickup";
    case wire::kDefDrop: return "drop";
    }
    return "spawn";
}

bool ActorStill(const LocalIdent& id) {
    const uint32_t a = id.local;
    if (!mem::IsCommitted(a) || R32(a) != layout::coop::kActorVtable) return false;
    const uint32_t state = R32(a + layout::coop::kActorState);
    if (state == kActorRecycled) return false;
    if (R32(a + layout::coop::kActorGeneration) != id.class_or_gen) return false;
    const uint32_t ka = R32(a + layout::coop::kActorKeyA), kb = R32(a + layout::coop::kActorKeyB);
    // The death clears the key: a key that went to zero is the same actor.
    return (ka == id.key_a && kb == id.key_b) || (!ka && !kb && state != kActorAlive);
}

// An item (type 7) of the level is the same item out of the world too: the
// host's script shows items the guest's script never shows (the PickupRec's
// linked bit shows them here).
bool ObjectStill(const LocalIdent& id) {
    const uint32_t o = id.local;
    return mem::IsCommitted(o) && game::coop::client::OriginalVtable(o) == id.class_or_gen &&
           R32(o + 8) == id.key_a && R32(o + 0xC) == id.key_b && R32(o + kObjectType) == id.type &&
           (id.kind == wire::kDefPickup || G<uint8_t>(o + kObjectInWorld) != 0);
}

void Bind(uint16_t netid, uint32_t local, const wire::DefRec& def, uint8_t kind, const char* how) {
    LocalIdent id;
    id.kind = kind;
    id.local = local;
    id.def = def;
    id.key_a = R32(local + layout::coop::kActorKeyA);
    id.key_b = R32(local + layout::coop::kActorKeyB);
    id.type = uint16_t(R32(local + kObjectType));
    id.class_or_gen = kind == wire::kDefActor ? R32(local + layout::coop::kActorGeneration)
                                              : game::coop::client::OriginalVtable(local);
    g_guest.bindings.Bind(netid, local);
    // The local object may have had another NetId: that one is unbound now.
    for (auto it = g_guest.idents.begin(); it != g_guest.idents.end();) {
        if (it->second.local == local && it->first != netid) it = g_guest.idents.erase(it);
        else ++it;
    }
    g_guest.idents[netid] = id;
    g_guest.given_up.erase(netid);
    if (kind == wire::kDefActor || net::coop::Verbose())
        LOGI("coop: repl what=bind side=guest how=%s kind=%s netid=%u local=%08X host=%08X key=%08X/%08X", how,
             KindName(kind), netid, local, def.host_address, id.key_a, id.key_b);
}

void UnbindNetId(uint16_t netid) {
    g_guest.bindings.Unbind(netid);
    g_guest.idents.erase(netid);
    g_guest.last_recs.erase(netid);
    g_guest.objects.erase(netid);
}

// One definition against the guest's world. True when it is bound.
bool TryBind(const wire::DefRec& def, const std::vector<uint32_t>& actors, const std::vector<uint32_t>& objects,
             const std::unordered_map<uint16_t, Track>& tracks) {
    auto free_local = [](uint32_t local) { return !g_guest.bindings.NetIdOf(local); };
    if (def.kind == wire::kDefActor) {
        // An actor bound by a spawn whose NetId the host never defined is
        // free for the definition that is the same actor. A ScriptSpawn the
        // host's script makes while the level reloads goes out with the
        // NetId of the round that is over (the session holds it for the
        // round), and the start of the round gives the same actor a new one:
        // the guest kept the old one and the new one stayed unbound
        // (`unbound_actor=1` after every restart).
        auto stale = [](uint32_t local) {
            const uint16_t old = g_guest.bindings.NetIdOf(local);
            if (!old) return true;
            auto ident = g_guest.idents.find(old);
            return ident != g_guest.idents.end() && ident->second.def.kind == 0 && !g_guest.defs.count(old);
        };
        auto take = [&](uint32_t local) {
            const uint16_t old = g_guest.bindings.NetIdOf(local);
            if (!old || old == def.netid) return;
            LOGI("coop: repl what=rebind side=guest kind=actor netid=%u old=%u local=%08X reason=spawn_netid", def.netid,
                 old, local);
            UnbindNetId(old);
            ++g_guest.rebinds;
        };
        // (1) the same address: the same actor of the same generation.
        for (uint32_t a : actors) {
            if (a != def.host_address || !stale(a)) continue;
            const uint32_t ka = R32(a + layout::coop::kActorKeyA), kb = R32(a + layout::coop::kActorKeyB);
            const uint32_t state = R32(a + layout::coop::kActorState);
            if (R32(a + layout::coop::kActorGeneration) != def.class_or_gen ||
                uint16_t(R32(a + kObjectType)) != def.obj_type)
                break;
            if ((ka == def.key_a && kb == def.key_b) || (!ka && !kb && state != kActorAlive)) {
                take(a);
                Bind(def.netid, a, def, wire::kDefActor, "address");
                ++g_guest.bind_address;
                return true;
            }
            break;
        }
        // (2) the key, the generation and the type: one, never a guess between two.
        uint32_t found = 0, count = 0;
        for (uint32_t a : actors) {
            if (!stale(a)) continue;
            if (R32(a + layout::coop::kActorKeyA) != def.key_a || R32(a + layout::coop::kActorKeyB) != def.key_b ||
                R32(a + layout::coop::kActorGeneration) != def.class_or_gen ||
                uint16_t(R32(a + kObjectType)) != def.obj_type)
                continue;
            found = a;
            ++count;
        }
        if (count == 1 && (def.key_a || def.key_b)) {
            take(found);
            Bind(def.netid, found, def, wire::kDefActor, "search");
            ++g_guest.bind_search;
            return true;
        }
        (void)tracks;
        return false;
    }
    // A soldier's drop: the guest's own drop of the same number - the
    // dropper's NetId, the routine and the ordinal.
    if (def.kind == wire::kDefDrop) {
        const uint32_t o = g_guest.drops.Match({def.aux, def.routine, def.ordinal});
        if (o && free_local(o) && mem::IsCommitted(o) && game::coop::client::OriginalVtable(o) == def.class_or_gen &&
            R32(o + kObjectType) == def.obj_type && G<uint8_t>(o + kObjectInWorld)) {
            Bind(def.netid, o, def, def.kind, "drop");
            g_guest.drops.Forget(o);
            ++g_guest.bind_drop;
            return true;
        }
        // A drop with a key (none measured) can still be the same address.
        if (!def.key_a && !def.key_b) return false;
    }
    // An object: (1) the same address, class, key, type, in the world (an
    // item: in the world or not).
    {
        const uint32_t o = def.host_address;
        LocalIdent probe;
        probe.kind = def.kind;
        probe.local = o;
        probe.class_or_gen = def.class_or_gen;
        probe.key_a = def.key_a;
        probe.key_b = def.key_b;
        probe.type = def.obj_type;
        if (o && free_local(o) && ObjectStill(probe)) {
            Bind(def.netid, o, def, def.kind, "address");
            ++g_guest.bind_address;
            return true;
        }
    }
    // (2) one object of that key, class and type within 2 u.
    uint32_t found = 0, count = 0;
    for (uint32_t o : objects) {
        if (game::coop::client::OriginalVtable(o) != def.class_or_gen || R32(o + 8) != def.key_a ||
            R32(o + 0xC) != def.key_b || R32(o + kObjectType) != def.obj_type)
            continue;
        float pos[3];
        for (int i = 0; i < 3; ++i) pos[i] = G<float>(o + layout::coop::kActorPosition + i * 4);
        if (!(Length3(pos, def.pos) <= kSearchDistance)) continue;
        ++count;
        found = o;
    }
    if (count == 1 && free_local(found)) {
        Bind(def.netid, found, def, def.kind, "search");
        ++g_guest.bind_search;
        return true;
    }
    return false;
}

// The NetId of the dropper whose drop ReplayDrop is making (its links are
// noted as that dropper's whatever the address of the soldier now holds).
uint16_t g_replaying_dropper = 0;

// A drop of the host that the guest's soldier did not make: the soldier's
// own drop routine, on the guest's copy of the dropper - while it is still a
// soldier of the manager (dying, or a corpse) and when it made nothing of
// that routine yet. The link inside it is noted as the guest's drop
// (NoteGuestDrop), with the next ordinal: the definition binds to it.
bool ReplayDrop(const wire::DefRec& def) {
    if (!def.aux || (def.routine != 1 && def.routine != 2)) return false;
    const uint32_t key = (uint32_t(def.aux) << 8) | def.routine;
    if (g_guest.replayed_drops.count(key) || g_guest.drop_ordinals.Count(def.aux, def.routine)) return false;
    uint32_t actor = 0;
    for (const auto& [local, netid] : g_guest.actor_netids)
        if (netid == def.aux) actor = local;
    if (!actor || !mem::IsCommitted(actor) || R32(actor) != layout::coop::kActorVtable ||
        R32(actor + layout::coop::kActorState) == kActorAlive)
        return false;
    const uint32_t manager = R32(layout::coop::kActorManager);
    const uint32_t dying = manager ? R32(manager + 0x79CC) : 0;
    bool in_manager = false;
    for (uint32_t i = 0; dying && i < std::min<uint32_t>(R32(manager + 0x79C4), 64); ++i)
        in_manager = in_manager || R32(dying + i * 4) == actor;
    const uint32_t state = R32(actor + layout::coop::kActorState);
    if (!in_manager && state != kActorDead && state != kActorDying) return false;
    g_guest.replayed_drops.insert(key);
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    // The weapon's drop rolls the engine's dice (actor+0x2C5: 1 drops, 0 a
    // 25% chance through sub_001CD6C0, 0x001EA9ED): the host's said yes.
    const uint8_t roll = G<uint8_t>(actor + kActorDropRoll);
    if (def.routine == 1) G<uint8_t>(actor + kActorDropRoll) = 1;
    g_replaying_dropper = def.aux;
    CallGuest(ctx, def.routine == 1 ? kDropWeapon : kDropOther,
              {actor, R32(actor + kActorDropArgA), R32(actor + kActorDropArgB)});
    g_replaying_dropper = 0;
    G<uint8_t>(actor + kActorDropRoll) = roll;
    ctx = saved;
    ++g_guest.drop_replays;
    LOGI("coop: repl what=drop_replay side=guest netid=%u dropper=%u actor=%08X routine=%u state=%u made=%u", def.netid,
         def.aux, actor, def.routine, state, g_guest.drop_ordinals.Count(def.aux, def.routine));
    return true;
}

void GuestPairing(const std::unordered_map<uint16_t, Track>& tracks, uint64_t now) {
    std::vector<uint32_t> live;
    game::coop::World::Get().EnumerateActors(&live);
    uint32_t paired = 0, unpaired = 0, missing = 0;
    for (uint32_t a : live) {
        if (g_guest.bindings.NetIdOf(a)) ++paired;
        else ++unpaired;
    }
    for (const auto& [netid, track] : tracks)
        if (now - track.last_ms < 1000 && !g_guest.bindings.Local(netid) && !g_guest.gone.count(netid)) ++missing;
    const bool changed = paired != g_guest.paired || unpaired != g_guest.unpaired || missing != g_guest.missing;
    if (!changed && !(net::coop::Verbose() && now - g_guest.last_pair_log_ms >= 5000)) return;
    g_guest.paired = paired;
    g_guest.unpaired = unpaired;
    g_guest.missing = missing;
    g_guest.last_pair_log_ms = now;
    game::coop::World::Get().ReportPairing(paired, unpaired, missing);
}

uint32_t MatrixScratch() {
    static uint32_t scratch = mem::AllocSystem(0x40, 16);
    return scratch;
}

// The objects bound to the host's, at the time the guest draws (S4): let go
// to the physics once when the host's has a body and this one none (its
// collision follows it from then on), and the host's pose written through
// the engine's own "set the matrix" while it moves, or once when it differs.
void ApplyObjectPoses(const std::unordered_map<uint16_t, ObjectTrack>& tracks, double render_ms) {
    X86Context& ctx = CurrentContext();
    for (const auto& [netid, id] : g_guest.idents) {
        if (id.kind == wire::kDefActor) continue;
        auto t = tracks.find(netid);
        if (t == tracks.end()) continue;
        const pure::ObjectPose pose = pure::InterpolateObject(t->second.ring, render_ms, pure::kObjectLimits);
        if (!pose.ok || !Finite(pose.rows, 9) || !Finite(pose.pos, 3)) continue;
        const uint32_t o = id.local;
        // An object out of the world (an item the script has not shown) is
        // not moved: the engine's "set the matrix" relinks what it draws.
        if (!G<uint8_t>(o + kObjectInWorld) || (t->second.flags & wire::kObjectHidden)) continue;
        auto& state = g_guest.objects[netid];
        if ((t->second.flags & wire::kObjectBody) && !R32(o + kObjectBody) && !state.let_go) {
            state.let_go = true;
            ctx.esi = o;
            CallGuest(ctx, kLetGo, {});
            ++g_guest.let_go;
            if (net::coop::Verbose())
                LOGI("coop: repl what=let_go side=guest netid=%u object=%08X body=%08X", netid, o, R32(o + kObjectBody));
        }
        float target[12];
        std::memcpy(target, pose.rows, sizeof pose.rows);
        std::memcpy(target + 9, pose.pos, sizeof pose.pos);
        // Against what the object has now, not what was written last: the
        // object's own first update (the one it was linked in, a drop) or
        // anything else that moved it is put back too.
        float now_matrix[12];
        ReadMatrix(o, now_matrix);
        // The guest's player pushed it (its physics moved it since the last
        // frame's write): the host is asked to push its own (coop_combat, E1).
        game::coop::combat::GuestPush(netid, o, target + 9, now_matrix + 9);
        if (!pure::ShouldWriteObject(target, now_matrix, pose.moving)) continue;
        float m[16] = {};
        for (int row = 0; row < 4; ++row)
            for (int i = 0; i < 3; ++i) m[row * 4 + i] = target[row * 3 + i];
        m[15] = 1.0f;
        std::memcpy(HostPtr(MatrixScratch()), m, sizeof m);
        ctx.eax = o;
        ctx.ecx = MatrixScratch();
        CallGuest(ctx, kSetMatrix, {});
        ++g_guest.object_writes;
    }
}

// The guest's state of a destructible, as the host's record has it.
uint32_t GuestDestructState(uint32_t o, uint8_t kind, std::vector<wire::DestructPart>* parts) {
    wire::DestructHead head{};
    head.kind = kind;
    parts->clear();
    if (kind == 3) {
        wire::DestructPart p{};
        p.life = G<float>(o + kObjectLife);
        p.stage = int8_t(std::clamp<int32_t>(int32_t(R32(o + kObjectStage)), -128, 127));
        parts->push_back(p);
    } else {
        const uint32_t table = R32(o + kObjectLife), taken = R32(o + kObjectTaken);
        const uint32_t count = std::min<uint32_t>(G<uint8_t>(o + kObjectPartCount), wire::kMaxDestructParts);
        if (table && mem::IsCommitted(table))
            for (uint32_t i = 0; i < count; ++i) {
                wire::DestructPart p{};
                p.life = G<float>(table + i * 0xC);
                p.stage = int8_t(std::clamp<int32_t>(int32_t(R32(table + i * 0xC + 4)), -128, 127));
                p.taken = taken && mem::IsCommitted(taken) ? G<uint8_t>(taken + i * 6) : 0;
                parts->push_back(p);
            }
    }
    head.part_count = uint8_t(parts->size());
    return pure::DestructHash(head, *parts);
}

// The destructibles (S5): one the host's record has held for 500 ms and the
// guest is behind of - its event was lost or skipped - is made good with the
// replay of a damage built from the two states: a part a frame (the native
// tick of an object of parts runs between two), four tries, then stuck.
void ReconcileDestructs(const std::unordered_map<uint16_t, DestructTrack>& tracks, uint64_t now) {
    using game::coop::ReplayResult;
    auto& world = game::coop::World::Get();
    static uint32_t generation = 0;
    std::vector<wire::DestructPart> mine;
    for (const auto& [netid, track] : tracks) {
        const uint32_t o = g_guest.bindings.Local(netid);
        if (!o) continue;
        auto id = g_guest.idents.find(netid);
        if (id == g_guest.idents.end() || id->second.kind == wire::kDefActor) continue;
        const uint8_t kind = track.head.kind;
        if ((kind != 3 && kind != 4) || R32(o + kObjectType) != kind) continue;
        auto& state = g_guest.objects[netid];
        const uint32_t hash = GuestDestructState(o, kind, &mine);
        if (hash != state.guest_hash) {
            state.guest_hash = hash;
            state.tries = 0;  // it moved: the count starts again
        }
        if (mine.size() != track.parts.size()) {
            if (!state.mismatch_logged) {
                state.mismatch_logged = true;
                ++g_guest.parts_mismatch;
                LOGI("coop: repl what=parts_mismatch side=guest netid=%u object=%08X host_parts=%zu guest_parts=%zu",
                     netid, o, track.parts.size(), mine.size());
            }
            continue;
        }
        // The first part behind the host's, that the native routine can take.
        int32_t part = -1;
        pure::DestructAction action = pure::DestructAction::kNone;
        for (size_t i = 0; i < mine.size(); ++i) {
            const auto& h = track.parts[i];
            const auto& g = mine[i];
            const pure::DestructAction a =
                pure::DestructDecision(h.life, h.stage, g.life, g.stage, now - track.changed_ms, state.tries);
            if (a != pure::DestructAction::kReplay && a != pure::DestructAction::kStuck) continue;
            if (g.taken) {
                part = -2;  // pending: the tick clears it first
                break;
            }
            part = int32_t(i);
            action = a;
            break;
        }
        if (part < 0) continue;
        if (world.DestructionPending(o)) continue;  // the host's event is on its way
        if (action == pure::DestructAction::kStuck) {
            if (!state.stuck_logged) {
                state.stuck_logged = true;
                ++g_guest.destruct_stuck;
                LOGI("coop: repl what=destruct_stuck side=guest netid=%u object=%08X part=%d host=%.2f/%d guest=%.2f/%d "
                     "tries=%u",
                     netid, o, part, track.parts[part].life, track.parts[part].stage, mine[part].life, mine[part].stage,
                     state.tries);
            }
            continue;
        }
        const auto& h = track.parts[part];
        const auto& g = mine[part];
        net::coop::Event event;
        auto& st = event.state;
        st.start_epoch = game::coop::Adapter::Get().Session().GetStartEpoch();
        st.event_type = uint8_t(net::coop::EventType::Destruction);
        st.native_a = R32(o + 8);
        st.native_b = R32(o + 0xC);
        st.activation.arg6 = game::coop::client::OriginalVtable(o);
        for (int i = 0; i < 3; ++i) st.activation.transform[i] = G<float>(o + kObjectPosition + i * 4);
        st.extra = o;
        st.object_type = kind;
        st.event_id = uint32_t(part);
        st.radius = g.life;
        // The same stage: the difference of the lives. An earlier stage: its
        // life goes, and the next replay takes the next stage.
        float damage = g.stage == h.stage ? pure::DestructDamage(g.life, h.life) : g.life + 0.001f;
        if (!(damage > 0.0f)) damage = 0.001f;
        st.value = damage;
        st.generation = 0xFF000000u | (++generation & 0xFFFFFF);
        st.activation.arg7 = uint32_t(int32_t(g.stage));
        st.activation.arg8 = 1;
        const ReplayResult result = world.ReconcileObject(event);
        if (result == ReplayResult::kNoActor) return;  // not this frame
        ++state.tries;
        if (result == ReplayResult::kApplied) ++g_guest.destruct_replays;
        LOGI("coop: reconcile what=destruct side=guest netid=%u object=%08X kind=%u part=%d host=%.2f/%d guest=%.2f/%d "
             "damage=%.3f try=%u result=%s",
             netid, o, kind, part, h.life, h.stage, g.life, g.stage, damage, state.tries,
             result == ReplayResult::kApplied ? "applied" : "refused");
        return;  // one replay a frame
    }
}

// The items (S6): the host took it - taken here too, in silence, unless the
// guest's own request for it is still unanswered (the grant gives it through
// the engine); the host's script showed it - shown here.
void ApplyPickups(const std::unordered_map<uint16_t, wire::PickupRec>& recs) {
    X86Context& ctx = CurrentContext();
    for (const auto& [netid, rec] : recs) {
        const uint32_t o = g_guest.bindings.Local(netid);
        if (!o || R32(o + kObjectType) != 7) continue;
        auto& state = g_guest.objects[netid];
        if ((rec.flags & 1) && !G<uint8_t>(o + kItemTaken)) {
            if (game::coop::pickups::BlocksTaken(o)) continue;
            game::coop::pickups::TakeSilently(o);
            ++g_guest.taken;
            if (net::coop::Verbose()) LOGI("coop: repl what=taken side=guest netid=%u item=%08X", netid, o);
            continue;
        }
        if (ShowItems() && (rec.flags & 2) && !(rec.flags & 1) && !G<uint8_t>(o + kObjectInWorld) && !state.shown &&
            !(G<uint8_t>(o + kItemFlags) & 0x0C)) {
            state.shown = true;
            ctx.ecx = o;
            CallGuest(ctx, kShowItem, {0});
            ++g_guest.shown;
            LOGI("coop: repl what=shown side=guest netid=%u item=%08X linked=%u", netid, o, G<uint8_t>(o + kObjectInWorld));
        }
    }
}

// The objects that tick natively on the guest for a while, and how many
// updates are left (the engine's thread only).
std::vector<std::pair<uint32_t, uint32_t>> g_tick_once;

}  // namespace

namespace game {
namespace coop {
namespace repl {

uint64_t NowMs() { return LocalMs(); }

void NoteActorShot(uint32_t actor) {
    if (!actor) return;
    auto& shots = g_writer.shots[actor];
    ++shots.count;
    shots.ms = g_writer.host_ms;
}

void Reset(uint32_t epoch) {
    {
        std::lock_guard<std::mutex> lock(g_reader.mutex);
        g_reader.Clear();
    }
    g_host_frame.store(0, std::memory_order_release);
    g_pending_epoch.store(epoch, std::memory_order_release);
    g_host_reset.store(true, std::memory_order_release);
    g_guest_reset.store(true, std::memory_order_release);
    registry::Reset(epoch);
}

void HostFrame() {
    if (!World::Get().IsHost()) return;
    if (g_host_reset.exchange(false, std::memory_order_acq_rel)) {
        const double host_ms = g_writer.host_ms;
        const uint64_t bytes = g_writer.total_bytes;
        g_writer.actors.clear();
        g_writer.objects.clear();
        g_writer.def_revision.clear();
        g_writer.def_sends.clear();
        g_writer.shots.clear();
        g_writer.round_snaps = 0;
        g_writer.scheduler.Clear();
        g_writer.snap_seq = 0;
        g_writer.have_snap = false;
        g_writer.epoch = g_pending_epoch.load(std::memory_order_acquire);
        g_writer.host_ms = host_ms;  // the host's engine time never goes back
        g_writer.total_bytes = bytes;
    }
    // The host's engine time: the frames of the world, not the wall clock,
    // so a paused host is a held one.
    g_writer.host_ms += double(FrameSeconds()) * 1000.0;
    const uint32_t now_ms = uint32_t(g_writer.host_ms);
    registry::Frame(now_ms);
    if (!registry::Active()) return;
    TrackTeleports();
    if (g_writer.have_snap && now_ms - g_writer.last_snap_ms < kSnapshotMs) return;
    // On the cadence; a long frame does not make a burst.
    g_writer.last_snap_ms = g_writer.have_snap && now_ms - g_writer.last_snap_ms < 2 * kSnapshotMs
                                ? g_writer.last_snap_ms + kSnapshotMs
                                : now_ms;
    g_writer.have_snap = true;
    if (const uint32_t every = ProbeEvery()) {
        static uint32_t last = 0;
        const uint32_t frame = R32(layout::coop::kFrameCount);
        if (frame - last >= every) {
            last = frame;
            for (const auto& e : registry::Entries())
                if (e.kind == registry::Kind::kActor && !e.lingering) ProbeActor("host", e.netid, e.address, frame, now_ms);
        }
    }
    WriteSnapshot(now_ms);
    LogBandwidth(now_ms);
}

void OnWorldPart(const wire::DecodedPart& part) {
    // The test of the loss (BLACK_COOP_TEST_DROP_WORLD=<pct>): a fixed seed,
    // so two runs lose the same parts.
    if (const uint32_t pct = DropPercent()) {
        static uint32_t seed = 0x12345678u;
        seed = seed * 1664525u + 1013904223u;
        if ((seed >> 8) % 100 < pct) {
            std::lock_guard<std::mutex> lock(g_reader.mutex);
            ++g_reader.dropped;
            return;
        }
    }
    const uint64_t now = LocalMs();
    const auto& h = part.header;
    std::lock_guard<std::mutex> lock(g_reader.mutex);
    g_reader.clock.Sample(h.host_time_ms, g_engine_ms.load(std::memory_order_acquire));
    g_reader.last_part_ms = now;
    ++g_reader.parts;
    if (g_reader.frames.empty() || SnapAfter(h.host_frame, g_reader.frames.back().first)) {
        g_reader.frames.emplace_back(h.host_frame, h.host_time_ms);
        if (g_reader.frames.size() > 32) g_reader.frames.pop_front();
    }
    if (std::find(g_reader.recent_snaps.begin(), g_reader.recent_snaps.end(), h.snap_seq) ==
        g_reader.recent_snaps.end()) {
        ++g_reader.snaps;
        g_reader.recent_snaps.push_back(h.snap_seq);
        if (g_reader.recent_snaps.size() > 64) g_reader.recent_snaps.pop_front();
    }
    for (const auto& r : part.actors) {
        if (g_reader.Tombed(r.netid, now)) continue;  // a late part of a retired NetId
        Track& t = g_reader.actors[r.netid];
        pure::Sample s;
        s.snap = h.snap_seq;
        s.host_ms = h.host_time_ms;
        std::memcpy(s.pos, r.pos, sizeof s.pos);
        for (int i = 0; i < 3; ++i) s.vel[i] = pure::Velocity(r.vel[i]);
        s.yaw = pure::Yaw(r.yaw);
        s.pitch = pure::Pitch(r.pitch);
        s.teleport = (r.flags & wire::kActorRecTeleport) != 0;
        // The ring keeps the order of host time on its own; the newest
        // record wins the rest.
        t.ring.Push(s);
        if (!g_reader.latest.Accept(r.netid, wire::kActor, h.snap_seq)) continue;
        t.rec = r;
        t.host_frame = h.host_frame;
        t.death.Observe((r.flags & (wire::kActorRecDead | wire::kActorRecDying)) != 0, h.snap_seq, now);
        t.last_ms = now;
    }
    // The objects: the poses go into the ring (it keeps the order of host
    // time on its own), the newest record wins the flags. A pose and a
    // matrix are one component.
    auto object_sample = [&](uint16_t netid, uint8_t flags, const pure::ObjectSample& sample) {
        if (g_reader.Tombed(netid, now)) return;
        ObjectTrack& t = g_reader.objects[netid];
        t.ring.Push(sample);
        if (!g_reader.latest.Accept(netid, wire::kObject, h.snap_seq)) return;
        t.flags = flags;
        t.last_ms = now;
    };
    for (const auto& r : part.objects) object_sample(r.netid, r.flags, pure::SampleOf(r, h.snap_seq, h.host_time_ms));
    for (const auto& r : part.matrices) object_sample(r.netid, r.flags, pure::SampleOf(r, h.snap_seq, h.host_time_ms));
    for (const auto& d : part.destructs) {
        if (g_reader.Tombed(d.head.netid, now)) continue;
        if (!g_reader.latest.Accept(d.head.netid, wire::kDestruct, h.snap_seq)) continue;
        DestructTrack& t = g_reader.destructs[d.head.netid];
        const uint32_t hash = pure::DestructHash(d.head, d.parts);
        if (!t.changed_ms || hash != t.hash) t.changed_ms = now;
        t.hash = hash;
        t.head = d.head;
        t.parts = d.parts;
    }
    for (const auto& r : part.pickups) {
        if (g_reader.Tombed(r.netid, now)) continue;
        if (!g_reader.latest.Accept(r.netid, wire::kPickup, h.snap_seq)) continue;
        g_reader.pickups[r.netid] = r;
    }
    for (const auto& d : part.defs) {
        if (g_reader.Tombed(d.netid, now)) continue;
        if (!g_reader.latest.Accept(d.netid, wire::kDef, h.snap_seq)) continue;
        auto it = g_reader.defs.find(d.netid);
        const bool changed = it == g_reader.defs.end() || !SameDef(it->second, d);
        g_reader.defs[d.netid] = d;
        if (changed) g_reader.new_defs.push_back(d);
    }
    for (const auto& t : part.tombs) {
        if (!g_reader.defs.count(t.netid) && !g_reader.actors.count(t.netid)) continue;
        ++g_reader.tombs;
        g_reader.Forget(t.netid, now);
    }
    for (const auto& live : part.livesets) {
        ++g_reader.livesets;
        std::vector<uint16_t> known;
        known.reserve(g_reader.defs.size() + g_reader.actors.size());
        for (const auto& [netid, def] : g_reader.defs) known.push_back(netid);
        for (const auto& [netid, track] : g_reader.actors)
            if (!g_reader.defs.count(netid)) known.push_back(netid);
        for (const auto& [netid, track] : g_reader.objects)
            if (!g_reader.defs.count(netid)) known.push_back(netid);
        for (uint16_t netid : g_reader.absence.Observe(live, h.snap_seq, known)) {
            ++g_reader.absent;
            g_reader.Forget(netid, now);
        }
    }
}

void GuestFrame() {
    if (!World::Get().IsGuest()) return;
    if (g_guest_reset.exchange(false, std::memory_order_acq_rel)) g_guest.Clear();
    g_guest.views.clear();
    if (!client::Enabled()) {
        g_guest.driving = false;
        g_driving.store(false, std::memory_order_release);
        return;
    }
    const uint64_t now = LocalMs();
    const double dt = FrameSeconds();
    g_engine_ms_exact += dt * 1000.0;
    const uint64_t engine_ms = uint64_t(g_engine_ms_exact);
    g_engine_ms.store(engine_ms, std::memory_order_release);
    std::vector<wire::DefRec> new_defs;
    std::vector<Gone> gone;
    std::unordered_map<uint16_t, Track> tracks;
    std::unordered_map<uint16_t, ObjectTrack> object_tracks;
    std::unordered_map<uint16_t, DestructTrack> destruct_tracks;
    std::unordered_map<uint16_t, wire::PickupRec> pickup_recs;
    bool clock_valid = false;
    double offset = 0.0;
    uint32_t newest_host = 0;
    uint64_t last_part = 0;
    {
        std::lock_guard<std::mutex> lock(g_reader.mutex);
        new_defs.swap(g_reader.new_defs);
        gone.swap(g_reader.gone);
        tracks = g_reader.actors;
        object_tracks = g_reader.objects;
        destruct_tracks = g_reader.destructs;
        pickup_recs = g_reader.pickups;
        clock_valid = g_reader.clock.Valid();
        offset = g_reader.clock.Offset();
        newest_host = g_reader.clock.NewestHostMs();
        last_part = g_reader.last_part_ms;
    }
    const bool driving = clock_valid && last_part && now - last_part < kActiveMs;
    if (driving != g_guest.driving || !g_guest.logged_source) {
        LOGI("coop: repl what=source side=guest source=%s", driving ? "v2" : "none");
        g_guest.logged_source = true;
    }
    g_guest.driving = driving;
    g_driving.store(driving, std::memory_order_release);
    if (!clock_valid) return;
    // The clock the guest draws at: the engine's dt, pulled towards the
    // host's time - 100 ms. Ahead of the newest sample it is held by the caps
    // of the extrapolation.
    double render_ms = g_guest.render.Advance(dt, engine_ms, offset);
    (void)newest_host;
    {
        // The host's frame the guest draws: the newest snapshot not after it.
        std::lock_guard<std::mutex> lock(g_reader.mutex);
        for (auto it = g_reader.frames.rbegin(); it != g_reader.frames.rend(); ++it)
            if (double(it->second) <= render_ms) {
                g_host_frame.store(it->first, std::memory_order_release);
                break;
            }
    }
    g_guest.max_clock_err = std::max(g_guest.max_clock_err, std::fabs(g_guest.render.Error()));

    for (const auto& d : new_defs) {
        if (d.kind == wire::kDefDrop && net::coop::Verbose())
            LOGI("coop: repl what=def side=guest kind=drop netid=%u dropper=%u routine=%u ordinal=%u", d.netid, d.aux,
                 d.routine, d.ordinal);
        g_guest.defs[d.netid] = d;
        g_guest.gone.erase(d.netid);
        auto it = g_guest.idents.find(d.netid);
        if (it != g_guest.idents.end()) {
            // Bound by the spawn, or for this same definition: it stays.
            if (it->second.def.kind == 0 || SameDef(it->second.def, d)) {
                it->second.def = d;
                continue;
            }
            UnbindNetId(d.netid);
            ++g_guest.rebinds;
        }
        g_guest.pending[d.netid] = {d, now, now};
    }

    // The tombs after the definitions: a definition and the tomb of the
    // same NetId in one batch is a NetId that is gone.
    for (const Gone& g : gone) {
        const uint16_t netid = g.netid;
        g_guest.gone.insert(netid);
        g_guest.pending.erase(netid);
        g_guest.defs.erase(netid);
        auto it = g_guest.idents.find(netid);
        if (it == g_guest.idents.end()) {
            // An actor of the host that left before the guest bound it (it
            // died at once, or the guest's spawn came late): its actor on
            // the guest is an orphan, bound when it shows up so coop_actors
            // can make its death good or release it.
            if (g.has_def && g.def.kind == wire::kDefActor)
                g_guest.orphans.push_back({g.def, g.flags, now + kTombMemoryMs});
            continue;
        }
        // An object leaves its binding, and the world of the guest when
        // BLACK_COOP_REPL_REMOVE=1 (off until it is measured: the unlink is
        // the engine's, sub_001CE270); an actor keeps it until coop_actors
        // released it or it is a corpse the engine recycles on its own.
        if (it->second.kind != wire::kDefActor) {
            const uint32_t o = it->second.local;
            UnbindNetId(netid);
            if (mem::IsCommitted(o) && RemoveObject(R32(o + kObjectType)) && G<uint8_t>(o + kObjectInWorld)) {
                X86Context& ctx = CurrentContext();
                const X86Context saved = ctx;
                ctx.esi = o;
                CallGuest(ctx, kUnlink, {0});
                ctx = saved;
                ++g_guest.removed;
                LOGI("coop: repl what=remove side=guest netid=%u object=%08X type=%u removed=%u", netid, o,
                     R32(o + kObjectType), g_guest.removed);
            }
        } else if (!g_guest.last_recs.count(netid)) {
            g_guest.last_recs[netid].rec.flags = g.flags;
        }
    }
    if (!g_guest.orphans.empty()) {
        std::vector<uint32_t> live;
        World::Get().EnumerateActors(&live);
        for (auto it = g_guest.orphans.begin(); it != g_guest.orphans.end();) {
            const wire::DefRec& d = it->def;
            uint32_t found = 0, count = 0;
            for (uint32_t a : live) {
                if (g_guest.bindings.NetIdOf(a) || R32(a + layout::coop::kActorState) != kActorAlive) continue;
                if (R32(a + layout::coop::kActorKeyA) != d.key_a || R32(a + layout::coop::kActorKeyB) != d.key_b ||
                    R32(a + layout::coop::kActorGeneration) != d.class_or_gen ||
                    uint16_t(R32(a + kObjectType)) != d.obj_type)
                    continue;
                found = a;
                ++count;
            }
            if (count == 1) {
                Bind(d.netid, found, d, wire::kDefActor, "orphan");
                g_guest.last_recs[d.netid].rec.flags = it->flags;
                it = g_guest.orphans.erase(it);
                continue;
            }
            if (now > it->until_ms) it = g_guest.orphans.erase(it);
            else ++it;
        }
    }

    // The bindings still hold: the actors every frame, the objects once a second.
    const bool check_objects = now - g_guest.last_object_check_ms >= 1000;
    if (check_objects) g_guest.last_object_check_ms = now;
    for (auto it = g_guest.idents.begin(); it != g_guest.idents.end();) {
        const bool actor = it->second.kind == wire::kDefActor;
        if (!actor && !check_objects) {
            ++it;
            continue;
        }
        if (actor ? ActorStill(it->second) : ObjectStill(it->second)) {
            ++it;
            continue;
        }
        const uint16_t netid = it->first;
        if (net::coop::Verbose())
            LOGI("coop: repl what=unbind side=guest reason=changed kind=%s netid=%u local=%08X", KindName(it->second.kind),
                 netid, it->second.local);
        g_guest.bindings.Unbind(netid);
        it = g_guest.idents.erase(it);
        auto def = g_guest.defs.find(netid);
        if (def != g_guest.defs.end() && !g_guest.gone.count(netid)) g_guest.pending[netid] = {def->second, now, now};
    }

    // The definitions not bound yet: every 500 ms for 5 s, then once unbound.
    bool due = false;
    for (const auto& [netid, p] : g_guest.pending) due = due || p.next_ms <= now;
    if (due) {
        std::vector<uint32_t> actors;
        World::Get().EnumerateActors(&actors);
        std::vector<uint32_t> objects;
        if (const uint32_t world = R32(layout::kWorld)) {
            uint32_t count = 0;
            for (uint32_t o = R32(world + kWorldObjects); o && count < 4096; o = R32(o + kObjectNext), ++count) {
                if (!mem::IsCommitted(o)) break;
                const uint32_t type = R32(o + kObjectType);
                if ((type == 3 || type == 4 || type == 7) && G<uint8_t>(o + kObjectInWorld)) objects.push_back(o);
            }
        }
        for (auto it = g_guest.pending.begin(); it != g_guest.pending.end();) {
            Pending& p = it->second;
            if (p.next_ms > now) {
                ++it;
                continue;
            }
            if (TryBind(p.def, actors, objects, tracks)) {
                it = g_guest.pending.erase(it);
                continue;
            }
            if (p.def.kind == wire::kDefDrop && (HostDropsOnly() || now - p.first_ms >= kDropReplayMs) &&
                ReplayDrop(p.def)) {
                p.next_ms = now;  // the drop the replay made binds at once
                ++it;
                continue;
            }
            ++g_guest.bind_failed;
            if (now - p.first_ms >= (p.def.kind == wire::kDefDrop ? kDropGiveUpMs : kBindGiveUpMs)) {
                if (p.def.kind == wire::kDefActor) ++g_guest.unbound_actor;
                else ++g_guest.unbound_object;
                if (p.def.kind == wire::kDefDrop) ++g_guest.unbound_drop;
                if (g_guest.unbound_logged++ < 40 || p.def.kind == wire::kDefActor)
                    LOGI("coop: repl what=unbound side=guest kind=%s netid=%u host=%08X key=%08X/%08X class=%08X type=%u "
                         "pos=%.2f,%.2f,%.2f dropper=%u routine=%u ordinal=%u",
                         KindName(p.def.kind), p.def.netid, p.def.host_address, p.def.key_a, p.def.key_b,
                         p.def.class_or_gen, p.def.obj_type, p.def.pos[0], p.def.pos[1], p.def.pos[2], p.def.aux,
                         p.def.routine, p.def.ordinal);
                g_guest.given_up.insert(it->first);
                it = g_guest.pending.erase(it);
                continue;
            }
            p.next_ms = now + kBindRetryMs;
            ++it;
        }
    }

    // The objects, the destructibles and the items of the host. The
    // engine's calls set registers of their own: the update of the world
    // runs right after this with the ones the engine gave it.
    {
        X86Context& ctx = CurrentContext();
        const X86Context saved = ctx;
        ApplyObjectPoses(object_tracks, render_ms);
        ReconcileDestructs(destruct_tracks, now);
        ApplyPickups(pickup_recs);
        ctx = saved;
    }
    // A drop of the guest's own that no drop of the host took is the guest's
    // alone (its soldier dropped what the host's did not): the item goes,
    // taken in silence, so the guest's world has only the host's items.
    for (const uint32_t o : g_guest.drops.TakeExpired(now, kOrphanDropMs)) {
        if (g_guest.bindings.NetIdOf(o) || !mem::IsCommitted(o) || R32(o + kObjectType) != 7 ||
            G<uint8_t>(o + kItemTaken))
            continue;
        X86Context& ctx = CurrentContext();
        const X86Context saved = ctx;
        pickups::TakeSilently(o);
        ctx = saved;
        ++g_guest.orphan_drops;
        LOGI("coop: repl what=drop_orphan side=guest item=%08X pos=%.2f,%.2f,%.2f orphans=%u", o,
             G<float>(o + kObjectPosition), G<float>(o + kObjectPosition + 4), G<float>(o + kObjectPosition + 8),
             g_guest.orphan_drops);
    }

    // The bound actors at the time the guest draws.
    for (const auto& [netid, id] : g_guest.idents) {
        if (id.kind != wire::kDefActor) continue;
        g_guest.actor_netids[id.local] = netid;
        auto t = tracks.find(netid);
        ActorView view;
        view.netid = netid;
        view.actor = id.local;
        view.gone = g_guest.gone.count(netid) != 0;
        if (t != tracks.end()) {
            view.pose = Interpolate(t->second.ring, render_ms, kActorLimits);
            view.rec = t->second.rec;
            view.host_frame = t->second.host_frame;
            view.death = t->second.death;
            g_guest.last_recs[netid] = {view.rec, view.host_frame, view.death};
            if (view.pose.ok) {
                g_guest.max_extrap_ms = std::max(g_guest.max_extrap_ms, view.pose.extrapolated_ms);
                g_guest.held += view.pose.held ? 1 : 0;
                g_guest.stepped += view.pose.stepped ? 1 : 0;
            }
        } else if (!view.gone) {
            continue;  // no record yet
        } else if (auto last = g_guest.last_recs.find(netid); last != g_guest.last_recs.end()) {
            view.rec = last->second.rec;
            view.host_frame = last->second.host_frame;
            view.death = last->second.death;
        }
        g_guest.views.push_back(view);
    }
    // The deaths the guest still has not shown: the host's actor dead for
    // more than kDeadMismatchMs and the guest's alive (the summary's
    // dead_mismatch, which the gate wants at zero at the end).
    {
        uint32_t mismatch = 0;
        for (const auto& v : g_guest.views) {
            if (!(v.rec.flags & (wire::kActorRecDead | wire::kActorRecDying)) || !v.death.dead_snaps) continue;
            if (now - v.death.first_dead_ms < kDeadMismatchMs) continue;
            if (mem::IsCommitted(v.actor) && R32(v.actor) == layout::coop::kActorVtable &&
                R32(v.actor + layout::coop::kActorState) == kActorAlive)
                ++mismatch;
        }
        g_dead_mismatch.store(mismatch, std::memory_order_release);
    }
    ++g_guest.frames;
    if (const uint32_t every = ProbeEvery()) {
        static uint32_t last = 0;
        const uint32_t frame = R32(layout::coop::kFrameCount);
        if (frame - last >= every) {
            last = frame;
            for (const auto& v : g_guest.views)
                if (!v.gone) ProbeActor("guest", v.netid, v.actor, frame, render_ms);
        }
    }

    if (driving) GuestPairing(tracks, now);

    if (now - g_guest.last_stats_ms >= 1000) {
        if (net::coop::Verbose() && g_guest.last_stats_ms) {
            uint32_t parts = 0, dropped = 0;
            {
                std::lock_guard<std::mutex> lock(g_reader.mutex);
                parts = g_reader.parts;
                dropped = g_reader.dropped;
            }
            LOGI("coop: repl what=interp side=guest actors=%zu extrap_ms=%.0f held=%u stepped=%u snaps=%u "
                 "clock_err=%.1f lag_ms=%.0f frames=%u parts=%u dropped_test=%u bound=%zu pending=%zu",
                 g_guest.views.size(), g_guest.max_extrap_ms, g_guest.held, g_guest.stepped, g_guest.render.Snaps(),
                 g_guest.max_clock_err, double(newest_host) - render_ms, g_guest.frames, parts, dropped,
                 g_guest.bindings.Size(), g_guest.pending.size());
        }
        g_guest.last_stats_ms = now;
        g_guest.max_extrap_ms = 0.0f;
        g_guest.held = g_guest.stepped = g_guest.frames = 0;
        g_guest.max_clock_err = 0.0;
    }
}

bool GuestDrivesActors() { return client::Enabled() && g_driving.load(std::memory_order_acquire); }

void BindSpawned(uint16_t netid, uint32_t actor) {
    if (!netid || !actor) return;
    wire::DefRec def{};
    auto known = g_guest.defs.find(netid);
    if (known != g_guest.defs.end()) def = known->second;
    Bind(netid, actor, def, wire::kDefActor, "spawn");
    // Bound by the spawn: a definition that comes later keeps it.
    g_guest.idents[netid].def.kind = 0;
    g_guest.pending.erase(netid);
    ++g_guest.bind_spawn;
}

uint16_t GuestNetIdOf(uint32_t local) { return g_guest.bindings.NetIdOf(local); }

uint32_t GuestLocalOf(uint16_t netid) { return g_guest.bindings.Local(netid); }

bool HostActorPosition(uint32_t key_a, uint32_t key_b, uint32_t generation, uint16_t type, float pos[3]) {
    for (const auto& [netid, def] : g_guest.defs) {
        if (def.kind != wire::kDefActor || def.key_a != key_a || def.key_b != key_b || def.class_or_gen != generation ||
            def.obj_type != type)
            continue;
        std::lock_guard<std::mutex> lock(g_reader.mutex);
        auto it = g_reader.actors.find(netid);
        if (it == g_reader.actors.end()) return false;
        std::memcpy(pos, it->second.rec.pos, sizeof it->second.rec.pos);
        return true;
    }
    return false;
}

void NoteGuestDrop(uint32_t object, uint32_t dropper, uint8_t routine) {
    if (!client::Enabled() || !object) return;
    const uint32_t type = R32(object + kObjectType);
    if (type != 3 && type != 4 && type != 7) return;
    // An item of the pool that comes back as a new drop is not the one it
    // was bound as (the same class, no key: the check of the bindings does
    // not see it change).
    if (const uint16_t old = g_guest.bindings.NetIdOf(object)) {
        if (net::coop::Verbose())
            LOGI("coop: repl what=unbind side=guest reason=redropped netid=%u local=%08X", old, object);
        UnbindNetId(old);
    }
    // A drop the replication made again is the host's dropper's.
    uint16_t netid = g_replaying_dropper ? g_replaying_dropper : g_guest.bindings.NetIdOf(dropper);
    if (!netid) {
        auto it = g_guest.actor_netids.find(dropper);
        if (it != g_guest.actor_netids.end()) netid = it->second;
    }
    const uint8_t ordinal = g_guest.drop_ordinals.Next(netid ? netid : 0x10000u | dropper, routine);
    g_guest.drops.Note({netid, routine, ordinal}, object, LocalMs());
    ++g_guest.guest_drops;
    // The definition may have come first: it is tried again now.
    for (auto& [id, p] : g_guest.pending)
        if (p.def.kind == wire::kDefDrop && p.def.aux == netid && p.def.routine == routine && p.def.ordinal == ordinal)
            p.next_ms = 0;
    if (net::coop::Verbose())
        LOGI("coop: repl what=drop side=guest object=%08X type=%u dropper=%u actor=%08X routine=%u ordinal=%u "
             "pos=%.2f,%.2f,%.2f drops=%u",
             object, type, netid, dropper, routine, ordinal, G<float>(object + kObjectPosition),
             G<float>(object + kObjectPosition + 4), G<float>(object + kObjectPosition + 8), g_guest.guest_drops);
}

bool ReplayingDrop() { return g_replaying_dropper != 0; }

bool HostDropsOnly() {
    static const bool own = [] { const char* v = std::getenv("BLACK_COOP_GUEST_OWN_DROPS"); return v && v[0] == '1'; }();
    return !own;
}

void TickOnce(uint32_t object, uint32_t updates) {
    if (!object || !updates) return;
    for (auto& [o, left] : g_tick_once)
        if (o == object) {
            left = std::max(left, updates);
            return;
        }
    g_tick_once.emplace_back(object, updates);
}

bool TakeTickOnce(uint32_t object) {
    for (auto it = g_tick_once.begin(); it != g_tick_once.end(); ++it) {
        if (it->first != object) continue;
        if (--it->second == 0) g_tick_once.erase(it);
        return true;
    }
    return false;
}

uint32_t GuestHostFrame() { return g_host_frame.load(std::memory_order_acquire); }

uint32_t SnapshotCount() {
    if (World::Get().IsHost()) return g_writer.round_snaps;
    std::lock_guard<std::mutex> lock(g_reader.mutex);
    return g_reader.snaps;
}

void Unbind(uint16_t netid) { UnbindNetId(netid); }

const std::vector<ActorView>& Actors() { return g_guest.views; }

void LogSummary() {
    if (World::Get().IsHost()) {
        LOGI("coop: repl what=summary side=host snaps=%u snapshots=%u parts=%u bytes=%llu refused=%u sets_dropped=%u "
             "entities=%zu",
             g_writer.round_snaps, g_writer.total_snaps, g_writer.total_parts,
             static_cast<unsigned long long>(g_writer.total_bytes), g_writer.total_refused,
             Adapter::Get().Session().GetWorldSetsDropped(), registry::Entries().size());
        return;
    }
    uint32_t parts = 0, dropped = 0, tombs = 0, absent = 0, livesets = 0, snaps = 0;
    {
        std::lock_guard<std::mutex> lock(g_reader.mutex);
        snaps = g_reader.snaps;
        parts = g_reader.parts;
        dropped = g_reader.dropped;
        tombs = g_reader.tombs;
        absent = g_reader.absent;
        livesets = g_reader.livesets;
    }
    LOGI("coop: repl what=summary side=guest source=%s snaps=%u parts=%u dropped_test=%u refused=%u livesets=%u "
         "tombs=%u absent=%u bound=%zu address=%u search=%u spawn=%u drop=%u failed=%u rebinds=%u unbound_actor=%u "
         "unbound_object=%u unbound_drop=%u guest_drops=%u orphan_drops=%u drop_replays=%u reconciled_deaths=%u "
         "dead_mismatch=%u "
         "object_writes=%u let_go=%u taken=%u shown=%u destruct_replays=%u destruct_stuck=%u parts_mismatch=%u "
         "removed=%u",
         g_guest.driving ? "v2" : "none", snaps, parts, dropped, Adapter::Get().Session().GetWorldRefused(), livesets,
         tombs, absent, g_guest.bindings.Size(), g_guest.bind_address, g_guest.bind_search, g_guest.bind_spawn,
         g_guest.bind_drop, g_guest.bind_failed, g_guest.rebinds, g_guest.unbound_actor, g_guest.unbound_object,
         g_guest.unbound_drop, g_guest.guest_drops, g_guest.orphan_drops, g_guest.drop_replays,
         World::Get().ReconciledDeaths(),
         g_dead_mismatch.load(std::memory_order_acquire), g_guest.object_writes, g_guest.let_go, g_guest.taken,
         g_guest.shown, g_guest.destruct_replays, g_guest.destruct_stuck, g_guest.parts_mismatch, g_guest.removed);
}

}  // namespace repl
}  // namespace coop
}  // namespace game
