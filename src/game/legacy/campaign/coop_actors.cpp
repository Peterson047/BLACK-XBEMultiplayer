#include "mp_match.h"
#include "coop_actors.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <cmath>
#include <deque>
#include <mutex>
#include <vector>

#include "core/log.h"
#include "coop_anim_probe.h"
#include "mp_puppet.h"
#include "coop_client.h"
#include "coop_replication.h"
#include "mp_world.h"
#include "layout.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

using net::coop::ScriptSpawnKind;
using net::coop::ScriptSpawnState;

// The native spawners the host's script called (coop_world.cpp hooks them).
constexpr uint32_t kSpawnPoint = 0x001B3030;     // ESI = the spawn point; AL = born
constexpr uint32_t kSpawnGroup = 0x001B3130;     // [esp+4] = the group
constexpr uint32_t kSpawnTemplate = 0x001EB150;  // [esp+4] = the list, [esp+8] = the template
// The living actors of the manager.
constexpr uint32_t kLiveArray = 0x79BC;
constexpr uint32_t kLiveCapacity = 0x79B4;
constexpr uint32_t kActorController = 0x324;
constexpr uint32_t kControllerBrain = 0x280;  // the current target of the AI, -1 is none
constexpr uint32_t kActorState = 0x384;       // 0 alive, 1 recycled, 2 dead

std::mutex g_mutex;
// The actors made in this frame. The engine's "set the position" relinks
// the actor's object of render in the lists of the world, and an actor born
// in this very update is not linked yet (measured: the write in the frame of
// the spawn took the guest down in sub_001CE660). The host's state goes in
// from the next frame on.
std::vector<uint32_t> g_born_now;
std::deque<net::coop::Event> g_spawns;
std::deque<net::coop::Event> g_damages;
// The actors the client made for the host. The engine recycles a corpse
// into its pool and gives the same address to the next soldier: a puppet is
// its address and its identity, and it is no longer this puppet when the
// identity changed. Whether it left the host's world is the world v2's to
// say (a tomb, or two LiveSets without it).
struct Puppet {
    uint32_t actor = 0;
    uint32_t key_a = 0, key_b = 0, generation = 0;
    // The speed of the host's record, for the clip of the walk.
    bool have_pos = false;
    float speed = 0.0f;
    bool walking = false;
    uint32_t slow_frames = 0;
    // The fire of the host's soldier (ActorRec::fire and its flags): the
    // shots the guest has not played yet, the aim, the shot clip left.
    bool have_fire = false;
    uint8_t shots = 0;
    uint8_t pending = 0;
    bool aiming = false;
    float aim = 0.0f;
    float pitch = 0.0f;
    float shot_left = 0.0f;
    bool Same() const {
        return actor && R32(actor) == layout::coop::kActorVtable && R32(actor + kActorState) != 1 &&
               R32(actor + layout::coop::kActorKeyA) == key_a && R32(actor + layout::coop::kActorKeyB) == key_b &&
               R32(actor + layout::coop::kActorGeneration) == generation;
    }
};
std::vector<Puppet> g_puppets;
constexpr uint32_t kRelease = 0x001DA1A0;  // [esp+4] = the manager, [esp+8] = the actor
// The round, as the engine's thread sees it. g_puppets, g_born_now and
// g_epoch belong to the engine's thread, which walks them without a lock:
// Reset (the thread of the network) only drops the queues, which are under
// g_mutex, and leaves the new round in g_pending_epoch; Frame takes it at
// its top and clears the puppets there.
uint32_t g_epoch = 0;
std::atomic<uint32_t> g_pending_epoch{0};
std::atomic<bool> g_reset_pending{false};
int g_spawning = 0;
// How many frames the spawn at the head of the queue has waited for room in
// the pool. The order is the host's, so a spawn that waits holds the ones
// behind it; one that never finds room is dropped instead of holding them
// for good (the legacy path, coop_world.cpp, has kMaxActorWaits too).
constexpr uint32_t kMaxSpawnWaits = 240;
uint32_t g_head_waits = 0;

struct Counters {
    uint32_t spawned = 0;   // actors made for the host
    uint32_t refused = 0;   // spawns whose object is not the host's
    uint32_t waiting = 0;   // spawns that found no room in the pool yet
    uint32_t written = 0;   // states written, last frame
    uint32_t dropped = 0;   // spawns that waited too long and were dropped
    uint32_t damages = 0;   // damages of the host shown
    uint32_t released = 0;  // actors that left the host's world
    uint32_t snapped = 0;   // v2: poses more than 3 u from where the actor was
    uint32_t reconciled = 0;  // v2: deaths the guest never saw, made good
    uint32_t shots = 0;       // v2: the host soldiers' shots played
} g_counters;

// The host's frame of the last damage of each actor (EventState.extra): the
// life of a v2 record older than it is not taken (docs/COOP-REPLICACAO-V2.md, 4).
struct DamageFrame {
    uint32_t key_a, key_b, generation, host_frame;
};
std::vector<DamageFrame> g_damage_frames;

uint32_t LastDamageFrame(uint32_t a, uint32_t b, uint32_t generation) {
    for (const auto& d : g_damage_frames)
        if (d.key_a == a && d.key_b == b && d.generation == generation) return d.host_frame;
    return 0;
}

void NoteDamageFrame(const net::coop::EventState& s) {
    for (auto& d : g_damage_frames)
        if (d.key_a == s.native_a && d.key_b == s.native_b && d.generation == s.generation) {
            d.host_frame = std::max(d.host_frame, s.extra);
            return;
        }
    g_damage_frames.push_back({s.native_a, s.native_b, s.generation, s.extra});
}

// A damage of the host for this actor is still in the queue.
bool DamagePending(uint32_t a, uint32_t b, uint32_t generation) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return std::any_of(g_damages.begin(), g_damages.end(), [&](const net::coop::Event& e) {
        return e.state.native_a == a && e.state.native_b == b && e.state.generation == generation;
    });
}

// What the host read from the object before it spawned: the same words here
// say that the object is the same (coop_world.cpp, SpawnFingerprint).
void Fingerprint(ScriptSpawnKind kind, uint32_t object, uint32_t out[2]) {
    out[0] = out[1] = 0;
    switch (kind) {
    case ScriptSpawnKind::kPoint: out[0] = R32(object + 0x18); out[1] = R32(object + 0x1C); break;
    case ScriptSpawnKind::kGroup: out[0] = R32(object + 0x50); out[1] = G<uint8_t>(object + 0x54); break;
    case ScriptSpawnKind::kTemplate: out[0] = R32(object + 100); break;
    }
}

const char* KindName(ScriptSpawnKind kind) {
    switch (kind) {
    case ScriptSpawnKind::kPoint: return "point";
    case ScriptSpawnKind::kGroup: return "group";
    case ScriptSpawnKind::kTemplate: return "template";
    }
    return "unknown";
}

enum class Result { kDone, kWait };

// One spawn of the host, made here with the same native call on the same
// object. The group's wave and the point's count are the host's to say: the
// guest's own script never advanced them.
Result Spawn(const net::coop::Event& event) {
    if (game::coop::pvp::Enabled()) return Result::kDone;
    ScriptSpawnState spawn;
    std::memcpy(&spawn, event.state.text, sizeof(spawn));
    const ScriptSpawnKind kind = ScriptSpawnKind(spawn.kind);
    const uint32_t object = spawn.object;
    auto refuse = [&](const char* reason) {
        ++g_counters.refused;
        LOGI("coop: actors what=spawn result=refused reason=%s fn=%s obj=%08X", reason, KindName(kind), object);
        return Result::kDone;
    };
    if (!object || !spawn.count || spawn.count > 4 || !mem::IsCommitted(object)) return refuse("object");
    uint32_t fingerprint[2];
    Fingerprint(kind, object, fingerprint);
    if (fingerprint[0] != spawn.fingerprint[0]) return refuse("fingerprint");
    if (kind == ScriptSpawnKind::kGroup) G<uint8_t>(object + 0x54) = uint8_t(spawn.fingerprint[1]);
    else if (fingerprint[1] != spawn.fingerprint[1] && kind == ScriptSpawnKind::kPoint)
        W32(object + 0x1C, spawn.fingerprint[1]);

    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    uint32_t before[4] = {};
    if (kind == ScriptSpawnKind::kGroup)
        for (int i = 0; i < 4; ++i) before[i] = R32(object + 0x74 + i * 4);
    uint32_t result = 0;
    ++g_spawning;
    switch (kind) {
    case ScriptSpawnKind::kPoint: ctx.esi = object; result = CallGuest(ctx, kSpawnPoint, {}); break;
    case ScriptSpawnKind::kGroup: CallGuest(ctx, kSpawnGroup, {object}); break;
    case ScriptSpawnKind::kTemplate: result = CallGuest(ctx, kSpawnTemplate, {object, spawn.arg}); break;
    }
    --g_spawning;
    ctx = saved;

    uint32_t born[4] = {};
    uint32_t count = 0;
    if (kind == ScriptSpawnKind::kPoint && (result & 0xFF)) born[count++] = R32(object + 0x24);
    if (kind == ScriptSpawnKind::kTemplate && result) born[count++] = result;
    if (kind == ScriptSpawnKind::kGroup)
        for (int i = 0; i < 4; ++i) {
            const uint32_t now = R32(object + 0x74 + i * 4);
            if (now && now != before[i]) born[count++] = now;
        }
    if (!count) {
        if (g_counters.waiting++ % 60 == 0)
            LOGI("coop: actors what=spawn result=waiting fn=%s obj=%08X", KindName(kind), object);
        return Result::kWait;
    }
    // The identity of the entity is the host's: the key the object gave and
    // the host's generation.
    for (uint32_t b = 0; b < count; ++b) {
        const uint32_t a = R32(born[b] + layout::coop::kActorKeyA), k = R32(born[b] + layout::coop::kActorKeyB);
        bool matched = false;
        for (uint32_t h = 0; h < spawn.count; ++h) {
            if (spawn.actors[h].native_a != a || spawn.actors[h].native_b != k) continue;
            W32(born[b] + layout::coop::kActorGeneration, spawn.actors[h].generation);
            // The world v2: the host's NetId, bound at once.
            if (spawn.netid[h] && event.state.start_epoch == g_epoch)
                game::coop::repl::BindSpawned(spawn.netid[h], born[b]);
            g_born_now.push_back(born[b]);
            // The guard of the world's own births holds for this one too:
            // the partner's body and the rest of the frame wait for its
            // first tick (World::BornThisFrame).
            game::coop::World::Get().MarkBornThisFrame();
            g_puppets.erase(std::remove_if(g_puppets.begin(), g_puppets.end(),
                                           [&](const Puppet& p) { return p.actor == born[b]; }),
                            g_puppets.end());
            g_puppets.push_back({born[b], a, k, spawn.actors[h].generation});
            matched = true;
            ++g_counters.spawned;
            LOGI("coop: actors what=spawn result=born fn=%s obj=%08X actor=%08X key=%08X/%08X/%u", KindName(kind), object,
                 born[b], a, k, spawn.actors[h].generation);
            break;
        }
        if (!matched)
            LOGI("coop: actors what=spawn result=other fn=%s obj=%08X actor=%08X key=%08X/%08X", KindName(kind), object,
                 born[b], a, k);
    }
    return Result::kDone;
}

// The world v2 (S3): the actors bound to a NetId of the host take the pose
// the replication interpolated at host time - 100 ms, the speed of the walk
// from the record's velocity, the life when the two are alive and the record
// is not older than the last damage, and the death the guest never saw.
void WriteStatesV2() {
    auto& world = game::coop::World::Get();
    g_counters.written = 0;
    static std::vector<uint16_t> mismatched;
    for (const auto& view : game::coop::repl::Actors()) {
        const uint32_t actor = view.actor;
        if (view.gone || !view.pose.ok) continue;
        if (std::find(g_born_now.begin(), g_born_now.end(), actor) != g_born_now.end()) continue;
        const uint32_t state = R32(actor + kActorState);
        const bool host_dead = (view.rec.flags & (net::coop::repl::kActorRecDead | net::coop::repl::kActorRecDying)) != 0;
        if (state != 0) {
            // The host's actor alive and the guest's dead: only said.
            if (!host_dead && view.rec.state == 0 &&
                std::find(mismatched.begin(), mismatched.end(), view.netid) == mismatched.end()) {
                mismatched.push_back(view.netid);
                LOGI("coop: repl what=resurrect_mismatch side=guest netid=%u actor=%08X state=%u", view.netid, actor,
                     state);
            }
            continue;
        }
        const uint32_t a = R32(actor + layout::coop::kActorKeyA), k = R32(actor + layout::coop::kActorKeyB);
        const uint32_t generation = R32(actor + layout::coop::kActorGeneration);
        if (const uint32_t controller = R32(actor + kActorController)) W32(controller + kControllerBrain, 0xFFFFFFFF);
        if (host_dead && game::coop::repl::ShouldReconcileDeath(view.death, game::coop::repl::NowMs(), state,
                                                                DamagePending(a, k, generation))) {
            if (world.ReconcileDeath(actor)) ++g_counters.reconciled;
            continue;
        }
        const float here[3] = {G<float>(actor + layout::coop::kActorPosition),
                               G<float>(actor + layout::coop::kActorPosition + 4),
                               G<float>(actor + layout::coop::kActorPosition + 8)};
        const float dx = view.pose.pos[0] - here[0], dy = view.pose.pos[1] - here[1], dz = view.pose.pos[2] - here[2];
        if (dx * dx + dy * dy + dz * dz > 9.0f) ++g_counters.snapped;
        world.WriteActorPose(actor, view.pose.pos, view.pose.yaw, view.pose.pitch);
        if (!host_dead && view.rec.state == 0 && view.host_frame >= LastDamageFrame(a, k, generation)) {
            const float health = game::coop::repl::Health(view.rec.health);
            if (std::fabs(G<float>(actor + layout::coop::kActorHealth) - health) > 0.13f && health > 0.0f)
                G<float>(actor + layout::coop::kActorHealth) = health;
        }
        for (auto& puppet : g_puppets) {
            if (puppet.actor != actor) continue;
            puppet.have_pos = true;
            puppet.speed = std::sqrt(view.pose.vel[0] * view.pose.vel[0] + view.pose.vel[2] * view.pose.vel[2]);
            // The shots the host counted since the last record: each one is
            // played once (a lost snapshot loses none; more than a few in
            // one record are the backlog of a pause, and only three play).
            const uint8_t shots = game::coop::repl::FireShots(view.rec.fire);
            if (puppet.have_fire)
                puppet.pending = uint8_t(std::min<uint32_t>(
                    puppet.pending + game::coop::repl::NewShots(puppet.shots, shots), 3));
            puppet.have_fire = true;
            puppet.shots = shots;
            puppet.aiming = (view.rec.flags & net::coop::repl::kActorRecAiming) != 0;
            puppet.aim = game::coop::repl::FireAim(view.rec.fire);
            puppet.pitch = view.pose.pitch;
        }
        ++g_counters.written;
    }
}

// The world v2: an actor the host's world no longer has (a tomb, or absent
// from two LiveSets) leaves the guest's - when it is alive. A dying actor
// and a corpse are the engine's (their tick plays the fall and recycles
// them); their binding stays until the engine recycles them.
void ReleaseGoneV2() {
    g_puppets.erase(std::remove_if(g_puppets.begin(), g_puppets.end(), [](const Puppet& p) { return !p.Same(); }),
                    g_puppets.end());
    const uint32_t manager = R32(layout::coop::kActorManager);
    if (!manager) return;
    for (const auto& view : game::coop::repl::Actors()) {
        if (!view.gone) continue;
        const uint32_t actor = view.actor;
        if (R32(actor) != layout::coop::kActorVtable || R32(actor + kActorState) != 0) continue;
        if (std::find(g_born_now.begin(), g_born_now.end(), actor) != g_born_now.end()) continue;
        // A damage of the host on its way is its death: it plays first.
        if (DamagePending(R32(actor + layout::coop::kActorKeyA), R32(actor + layout::coop::kActorKeyB),
                          R32(actor + layout::coop::kActorGeneration)))
            continue;
        // The host's actor died there (its last records said so) and the
        // guest never saw it: the death is made good, not a release.
        if (view.rec.flags & (net::coop::repl::kActorRecDead | net::coop::repl::kActorRecDying)) {
            if (game::coop::World::Get().ReconcileDeath(actor)) ++g_counters.reconciled;
            continue;
        }
        X86Context& ctx = CurrentContext();
        LOGI("coop: actors what=release source=v2 netid=%u actor=%08X key=%08X/%08X/%u", view.netid, actor,
             R32(actor + layout::coop::kActorKeyA), R32(actor + layout::coop::kActorKeyB),
             R32(actor + layout::coop::kActorGeneration));
        CallGuest(ctx, kRelease, {manager, actor});
        ++g_counters.released;
        game::coop::repl::Unbind(view.netid);
        g_puppets.erase(std::remove_if(g_puppets.begin(), g_puppets.end(),
                                       [&](const Puppet& p) { return p.actor == actor; }),
                        g_puppets.end());
    }
}

// The animation of a living puppet, with no tick: the three calls of the
// tail of the actor's tick the partner's body makes too (coop_body.cpp,
// Body::Animate) - the record to the clip, the anim set's own choice of the
// walk, the advance of the clip - on the soldier's own controller of the
// animation, which the native activation made whole. The anim set finds the
// controller through its slot in the table of the controllers, so the
// soldier's controller is put in its slot for the length of the calls.
constexpr uint32_t kActorAnim = 0x328;
constexpr uint32_t kActorSpeed = 0x2D8;
constexpr uint32_t kActorRecord = 0x32C;
constexpr uint32_t kAnimSlot = 0xAC;
constexpr uint32_t kAnimClip = 0x54;
constexpr uint32_t kAnimTable = 0x002D12C8;
constexpr uint32_t kAnimTableArray = 0x900;
constexpr uint32_t kAnimTableCurrent = 0x8F8;
constexpr uint32_t kAnimTableOther = 0x910;
constexpr uint32_t kStateSwitch = 0x0017F270;  // ECX = the controller: the record -> the clip
constexpr uint32_t kAnimChoice = 0x0017E280;   // ESI = the controller: the anim set's own choice
constexpr uint32_t kAnimTick = 0x001801B0;     // EAX = the controller, [esp+4] = dt, [esp+8] = 0
constexpr float kWalkEnter = 0.6f, kWalkLeave = 0.25f;
constexpr uint32_t kWalkLeaveFrames = 8;
// The states of the record (the partner's body uses the same, coop_body.cpp):
// standing, the shot, the aim with its angle in +0x08.
constexpr uint32_t kStateStand = 1, kStateShot = 7, kStateAim = 13;
constexpr float kShotSeconds = 0.12f;

// One shot of the host's soldier, on its copy that does not tick: the gun's
// sound where the soldier is and the native tracer from its muzzle (the
// actor's vfunc +0x4C, the matrix the native shot starts at), bounded by the
// world. Presentation only: the damage is the host's.
void PlayShot(const Puppet& puppet) {
    const uint32_t actor = puppet.actor;
    const uint32_t system = R32(0x002D1990), world = R32(layout::kWorld);
    if (!system || !world) return;
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    // The sound: the gun's words in its catalogue entry ([weapon+0xE8]+0x10,
    // +0x10/+0x14), on the world's channel, as the partner's body plays it.
    const uint32_t weapon = R32(actor + 0x29C);
    const uint32_t entry = weapon ? R32(weapon + 0xE8) : 0;
    const uint32_t effects = entry ? R32(entry + 0x10) : 0;
    uint32_t key_a = effects ? R32(effects + 0x10) : 0, key_b = effects ? R32(effects + 0x14) : 0;
    if (!key_a && !key_b) {
        key_a = 0x1B5F6830u;  // the generic shot of the native shot
        key_b = 0x9731828Du;
    }
    ctx.esi = system + 0x65690;
    CallGuest(ctx, 0x00169960, {key_a, key_b, actor, 1, 0});
    ctx = saved;
    // The tracer.
    static const uint32_t scratch = mem::AllocSystem(0xC0, 16);
    const uint32_t muzzle = R32(R32(actor) + 0x4C);
    if (!scratch || !muzzle) return;
    ctx.ecx = actor;
    CallGuest(ctx, muzzle, {scratch + 0x80});
    ctx = saved;
    float origin[4] = {G<float>(scratch + 0xB0), G<float>(scratch + 0xB4), G<float>(scratch + 0xB8), 1.0f};
    // The front of the actor (+0x90), tilted by the pitch of its record.
    float direction[3] = {G<float>(actor + 0x90), 0.0f, G<float>(actor + 0x98)};
    const float flat = std::sqrt(direction[0] * direction[0] + direction[2] * direction[2]);
    if (!(flat > 0.1f)) return;
    const float cp = std::cos(puppet.pitch), sp = std::sin(puppet.pitch);
    direction[0] = direction[0] / flat * cp;
    direction[1] = sp;
    direction[2] = direction[2] / flat * cp;
    constexpr float kRange = 100.0f;
    float end[4] = {origin[0] + direction[0] * kRange, origin[1] + direction[1] * kRange,
                    origin[2] + direction[2] * kRange, 1.0f};
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(origin[i]) || !std::isfinite(end[i])) return;
    std::memcpy(HostPtr(scratch), origin, 16);
    std::memcpy(HostPtr(scratch + 0x10), end, 16);
    std::memset(HostPtr(scratch + 0x20), 0, 0x40);
    ctx.eax = scratch;
    ctx.ecx = scratch + 0x10;
    const bool hit = (CallGuest(ctx, 0x001DAFF0, {world, 6, actor, 1, scratch + 0x20}) & 0xFF) != 0;
    ctx = saved;
    const float fraction = hit ? G<float>(scratch + 0x40) : 1.0f;
    if (!std::isfinite(fraction) || fraction < 0.0f || fraction > 1.0f) return;
    for (int i = 0; i < 3; ++i) G<float>(scratch + 0x10 + i * 4) = origin[i] + direction[i] * kRange * fraction;
    ctx.edx = system + 0x4E2C0;
    ctx.ebx &= ~0xFFu;  // the probabilistic native tracer of the soldiers' shots
    CallGuest(ctx, 0x00168E20, {scratch, scratch + 0x10});
    ctx = saved;
}

void Animate(Puppet& puppet, float dt) {
    const uint32_t actor = puppet.actor;
    const uint32_t anim = R32(actor + kActorAnim);
    const uint32_t table = R32(kAnimTable);
    if (!anim || !table) return;
    const uint32_t slot = R32(anim + kAnimSlot);
    const uint32_t slots = R32(table + kAnimTableArray);
    if (slot >= 16 || !slots) return;
    if (puppet.speed > kWalkEnter) {
        puppet.walking = true;
        puppet.slow_frames = 0;
    } else if (puppet.walking && puppet.speed < kWalkLeave && ++puppet.slow_frames >= kWalkLeaveFrames) {
        puppet.walking = false;
    }
    X86Context& ctx = CurrentContext();
    const uint32_t saved_slot = R32(slots + slot * 4);
    const uint32_t saved_current = R32(table + kAnimTableCurrent);
    const uint32_t saved_other = R32(table + kAnimTableOther);
    W32(slots + slot * 4, anim);
    G<float>(actor + kActorSpeed) = puppet.walking ? std::max(puppet.speed, kWalkEnter) : 0.0f;
    const uint32_t controller = R32(actor + kActorController);
    if (controller) {
        G<uint8_t>(controller + 0x4A) = puppet.walking ? 1 : 0;  // the anim set picks the walk
        G<float>(controller + 0x20) = puppet.walking ? 1.0f : 0.0f;  // the plain walk
    }
    // A shot of the host's soldier: one a frame, its clip for a moment.
    if (puppet.pending) {
        --puppet.pending;
        ++g_counters.shots;
        PlayShot(puppet);
        puppet.shot_left = kShotSeconds;
    }
    if (puppet.walking) {
        G<uint8_t>(anim + 0x234) = 1;
        ctx.esi = anim;
        CallGuest(ctx, kAnimChoice, {});
    } else {
        // Standing, the soldier shoots and aims as the host's does (its
        // record's state and angle); otherwise it stands.
        uint32_t state = kStateStand;
        if (puppet.shot_left > 0.0f) {
            state = kStateShot;
        } else if (puppet.aiming) {
            state = kStateAim;
            G<float>(actor + kActorRecord + 8) = puppet.aim;
        }
        W32(actor + kActorRecord, state);
        ctx.eax = actor + kActorRecord;
        ctx.ecx = anim;
        CallGuest(ctx, kStateSwitch, {});
    }
    puppet.shot_left = std::max(0.0f, puppet.shot_left - dt);
    // The shot's clip held past its 27th frame (of 30) went NaN on the
    // partner's body (coop_body.cpp, clip_time_sane): a soldier that keeps
    // firing starts it over before that.
    const uint32_t clip = R32(anim + kAnimClip);
    if (clip && R32(actor + kActorRecord) == kStateShot && G<float>(clip + 0x1C) > 8.0f &&
        G<float>(clip + 0x14) >= G<float>(clip + 0x1C) - 4.0f) {
        G<float>(clip + 0x14) = 0.0f;
        G<float>(clip + 0x18) = 0.0f;
    }
    if (clip && !std::isfinite(G<float>(clip + 0x14))) G<float>(clip + 0x14) = 0.0f;
    uint32_t bits = 0;
    std::memcpy(&bits, &dt, 4);
    const uint32_t saved_state = R32(actor + kActorState);
    W32(actor + kActorState, 1);  // as the body does for the length of the tick
    ctx.eax = anim;
    CallGuest(ctx, kAnimTick, {bits, 0});
    W32(actor + kActorState, saved_state);
    if (clip && !std::isfinite(G<float>(clip + 0x14))) {
        G<float>(clip + 0x14) = 0.0f;
        G<float>(clip + 0x18) = 0.0f;
        for (uint32_t o = 0x30; o < 0x4C; o += 4) G<float>(clip + o) = o == 0x3C ? 1.0f : 0.0f;
    }
    W32(slots + slot * 4, saved_slot);
    W32(table + kAnimTableCurrent, saved_current);
    W32(table + kAnimTableOther, saved_other);
}

void AnimateAll() {
    static const bool on = [] { const char* v = std::getenv("BLACK_COOP_ACTORS_ANIMATE"); return !(v && v[0] == '0'); }();
    if (!on) return;
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - last).count();
    last = now;
    if (!std::isfinite(dt) || dt < 0.0f) dt = 0.0f;
    dt = std::min(dt, 0.1f);
    for (auto& puppet : g_puppets) {
        if (!puppet.Same() || R32(puppet.actor + kActorState) != 0 || !puppet.have_pos) continue;
        if (std::find(g_born_now.begin(), g_born_now.end(), puppet.actor) != g_born_now.end()) continue;
        Animate(puppet, dt);
    }
}

// The host's damages, in the order they came. One whose actor is not here
// (it is not born yet, or it is already gone) is dropped: the world v2 says
// the rest. One whose actor was born in this very frame waits for the next
// one: the actor has not had its first tick, and the death chain on it is
// the one that wrote past the stack (World::BornThisFrame).
void ApplyDamages() {
    std::vector<net::coop::Event> later;
    for (;;) {
        net::coop::Event event;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (g_damages.empty()) break;
            event = g_damages.front();
            g_damages.pop_front();
        }
        if (event.state.start_epoch != g_epoch) continue;
        const bool newborn = std::any_of(g_born_now.begin(), g_born_now.end(), [&](uint32_t actor) {
            return R32(actor + layout::coop::kActorKeyA) == event.state.native_a &&
                   R32(actor + layout::coop::kActorKeyB) == event.state.native_b &&
                   R32(actor + layout::coop::kActorGeneration) == event.state.generation;
        });
        if (newborn) {
            later.push_back(event);
            continue;
        }
        NoteDamageFrame(event.state);
        if (game::coop::World::Get().PlayHostDamage(event)) ++g_counters.damages;
    }
    if (later.empty()) return;
    // Back at the head, in their order: the next frame takes them first.
    std::lock_guard<std::mutex> lock(g_mutex);
    g_damages.insert(g_damages.begin(), later.begin(), later.end());
}

void Log() {
    static uint32_t frames = 0;
    if (frames++ % 150 != 0) return;
    LOGI("coop: actors what=summary spawned=%u refused=%u waiting=%u dropped=%u written=%u damages=%u released=%u "
         "puppets=%zu snapped=%u reconciled=%u shots=%u",
         g_counters.spawned, g_counters.refused, g_counters.waiting, g_counters.dropped, g_counters.written,
         g_counters.damages, g_counters.released, g_puppets.size(), g_counters.snapped, g_counters.reconciled,
         g_counters.shots);
    static const bool probe = [] { const char* v = std::getenv("BLACK_COOP_PROBE_ACTORS"); return v && v[0] == '1'; }();
    if (!probe) return;
    const uint32_t manager = R32(layout::coop::kActorManager);
    const uint32_t array = manager ? R32(manager + kLiveArray) : 0;
    if (!array) return;
    const uint32_t capacity = std::min<uint32_t>(R32(manager + kLiveCapacity), 64);
    for (uint32_t i = 0; i < capacity; ++i) {
        const uint32_t actor = R32(array + i * 4);
        if (!actor) continue;
        const uint32_t controller = R32(actor + kActorController);
        const uint32_t attach = R32(actor + 0x258);
        const uint32_t node = attach ? R32(attach + 8) : 0;
        if (node)
            LOGI("coop: actors what=gun actor=%08X node=%08X gun=%.2f,%.2f,%.2f", actor, node, G<float>(node + 0x70),
                 G<float>(node + 0x74), G<float>(node + 0x78));
        LOGI("coop: actors what=actor actor=%08X key=%08X/%08X/%u type=%u state=%u brain=%d pos=%.2f,%.2f,%.2f speed=%.2f clip=%s",
             actor, R32(actor + layout::coop::kActorKeyA), R32(actor + layout::coop::kActorKeyB),
             R32(actor + layout::coop::kActorGeneration), R32(actor + layout::coop::kActorType),
             R32(actor + kActorState), controller ? int32_t(R32(controller + kControllerBrain)) : -2,
             G<float>(actor + layout::coop::kActorPosition), G<float>(actor + layout::coop::kActorPosition + 4),
             G<float>(actor + layout::coop::kActorPosition + 8), G<float>(actor + 0x2D8),
             game::coop_anim::ClipOf(actor).c_str());
    }
}

}  // namespace

namespace game {
namespace coop {
namespace actors {

void QueueDamage(const net::coop::Event& event) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_damages.push_back(event);
}

void QueueSpawn(const net::coop::Event& event) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_spawns.push_back(event);
}

bool Spawning() { return g_spawning > 0; }

void Reset(uint32_t epoch) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_spawns.clear();
        g_damages.clear();
    }
    g_pending_epoch.store(epoch, std::memory_order_release);
    g_reset_pending.store(true, std::memory_order_release);
}

void Frame() {
    // The new round, on the engine's thread: the puppets of the old one go.
    if (g_reset_pending.exchange(false, std::memory_order_acq_rel)) {
        g_epoch = g_pending_epoch.load(std::memory_order_acquire);
        g_puppets.clear();
        g_born_now.clear();
        g_damage_frames.clear();
        g_head_waits = 0;
    }
    if (!client::Enabled()) return;
    // The update of the world runs right after this, with the registers the
    // engine gave it (EAX = the world): the engine's calls below set
    // registers of their own (measured: the update began with EAX at the
    // scratch of the state and read world+0x5AE0 out of it).
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    g_born_now.clear();
    for (;;) {
        net::coop::Event event;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (g_spawns.empty()) break;
            event = g_spawns.front();
            if (event.state.start_epoch != g_epoch) {
                g_spawns.pop_front();
                continue;
            }
        }
        // A spawn with no room yet keeps its place: the order is the host's.
        // Not for ever: one that waited kMaxSpawnWaits frames is dropped, and
        // the ones behind it go on.
        if (Spawn(event) == Result::kWait) {
            if (++g_head_waits < kMaxSpawnWaits) break;
            ++g_counters.dropped;
            ScriptSpawnState spawn;
            std::memcpy(&spawn, event.state.text, sizeof(spawn));
            LOGI("coop: actors what=spawn result=dropped reason=no_room fn=%s obj=%08X event_seq=%u waits=%u",
                 KindName(ScriptSpawnKind(spawn.kind)), spawn.object, event.state.event_seq, g_head_waits);
        }
        g_head_waits = 0;
        // The head is popped only when it is still the event that was made:
        // a Reset in between (the thread of the network) emptied the queue
        // and the head now is a spawn of the new round.
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_spawns.empty() && g_spawns.front().state.start_epoch == event.state.start_epoch &&
            g_spawns.front().state.event_seq == event.state.event_seq)
            g_spawns.pop_front();
    }
    // The one source of the actors' poses is the world v2, while it is
    // received (repl what=source says when).
    const bool v2 = game::coop::repl::GuestDrivesActors();
    if (v2) WriteStatesV2();
    ApplyDamages();
    if (v2) ReleaseGoneV2();
    AnimateAll();
    Log();
    ctx = saved;
}

}  // namespace actors
}  // namespace coop
}  // namespace game
