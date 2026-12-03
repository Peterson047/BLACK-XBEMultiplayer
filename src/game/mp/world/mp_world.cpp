#include "mp_world.h"
#include "mp_jump.h"
#include "mp_match.h"
#include "tdm_native_session.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdlib>
#include <chrono>
#include <string>
#include <unordered_map>
#include <thread>

#include "core/log.h"
#include "mp_adapter.h"
#include "coop_actors.h"
#include "coop_pickups.h"
#include "coop_registry.h"
#include "coop_replication.h"
#include "mp_puppet.h"
#include "coop_client.h"
#include "mp_combat.h"
#include "multiplayer.h"
#include "mp_adapter.h"
#include "layout.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"

using namespace kernel;

namespace {

// how deep the guest is inside the replay of a host event. The damage
// routine has to run then; everywhere else on the guest it is cut.
int g_replay_depth = 0;

// The guest's scratch memory: the engine reads 16 byte vectors with movaps,
// so they have to live in the guest's memory and be aligned. The transform
// and the damage keep their own places, so a call inside a call cannot
// overwrite what the outer one is reading.
constexpr uint32_t kScratchDirection = 0x00;   // the direction of the transform
constexpr uint32_t kScratchPosition = 0x10;   // the position of the transform
constexpr uint32_t kScratchHit = 0x20;        // the direction of the damage
constexpr uint32_t kScratchEvent = 0x30;      // the damage event of the engine
constexpr uint32_t kScratchSize = 0x100;
thread_local bool g_local_bullet = false;
// The damage of the local protagonist's death after a lost co-op: the host
// does not publish it.
thread_local bool g_silent_damage = false;
thread_local float g_bullet_origin[3]{};
// The watchdog's counters (BLACK_COOP_WATCHDOG=1).
std::atomic<uint32_t> g_world_updates{0};
std::atomic<uint32_t> g_actor_ticks{0};

uint32_t Scratch() {
    static uint32_t scratch = mem::AllocSystem(kScratchSize, 16);
    return scratch;
}

// the float the engine's routine takes as a 32 bit word
uint32_t Bits(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, 4);
    return bits;
}

float AsFloat(uint32_t bits) {
    float value = 0.0f;
    std::memcpy(&value, &bits, 4);
    return value;
}

// the state of an actor: 0 alive, 1 recycled, 2 dead (LAYOUT.md §2)
constexpr uint32_t kActorAlive = 0;
constexpr uint32_t kActorRecycled = 1;
constexpr uint32_t kActorDead = 2;

// How many frames a damage waits for the actor it is about. The two copies
// of the level activate the objects of the level at their own pace, so the
// guest's actor can be a few frames behind the host's.
constexpr uint32_t kMaxActorWaits = 240;
// A held command must not persist after a guest stops sending input. At 30 FPS
// this is two seconds; the exact cadence is a later tuning choice.
constexpr uint32_t kRemoteInputTimeoutFrames = 60;

// How often the pose of the partner goes to the guest even when it did not
// change. The pose is a state and not an event: a lost one is replaced by
// the next one, so the keep alive is only there for a guest that missed
// one. At 30 FPS this is half a second.
constexpr uint32_t kPoseKeepAliveFrames = 15;

bool TraceNativeActorSpawns() {
    static const bool enabled = [] {
        const char* value = std::getenv("BLACK_COOP_TRACE_SPAWN");
        return value && value[0] == '1';
    }();
    return enabled;
}

bool TraceLocalPlayerState() {
    static const bool enabled = [] {
        const char* value = std::getenv("BLACK_COOP_TRACE_PLAYER");
        return value && value[0] == '1';
    }();
    return enabled;
}

bool TraceCoopInput() {
    static const bool enabled = [] {
        const char* value = std::getenv("BLACK_COOP_TRACE_INPUT");
        return value && value[0] == '1' && value[1] == '\0';
    }();
    return enabled;
}

bool ShouldTracePlayerFrame(uint32_t frame) {
    // Actor ticks may be reached more than once, or concurrently, in a frame.
    // Log no more than once at each 60-frame boundary without a hot-path lock.
    if (frame % 60 != 0) return false;
    static std::atomic<uint64_t> last_frame{UINT64_MAX};
    uint64_t previous = last_frame.load(std::memory_order_relaxed);
    while (previous != static_cast<uint64_t>(frame)) {
        if (last_frame.compare_exchange_weak(previous, static_cast<uint64_t>(frame), std::memory_order_relaxed))
            return true;
    }
    return false;
}

bool ValidTraceVector(const float* vector, float limit) {
    return std::isfinite(vector[0]) && std::isfinite(vector[1]) && std::isfinite(vector[2]) &&
           std::abs(vector[0]) <= limit && std::abs(vector[1]) <= limit && std::abs(vector[2]) <= limit;
}

void LogLocalPlayerState(uint32_t frame, net::coop::Phase phase, uint32_t epoch, game::coop::Role role) {
    const uint32_t world = R32(layout::kWorld);
    if (!world) {
        LOGI("coop: player-trace role=%s epoch=%u phase=%u frame=%u world=0 valid=0",
             role == game::coop::Role::kHost ? "host" : "guest", epoch, static_cast<unsigned>(phase), frame);
        return;
    }

    // This is the embedded player block, not an actor pointer or camera object.
    const uint32_t player = world + layout::kWorldPlayer;
    constexpr uint32_t kPlayerPosition = 0xA0;
    constexpr uint32_t kPlayerForward = 0xF0;
    constexpr uint32_t kPlayerEye = 0x100;
    constexpr uint32_t kPlayerWeapon = 0x29C;
    float body[3] = {G<float>(player + kPlayerPosition), G<float>(player + kPlayerPosition + 4),
                     G<float>(player + kPlayerPosition + 8)};
    float eye[3] = {G<float>(player + kPlayerEye), G<float>(player + kPlayerEye + 4),
                    G<float>(player + kPlayerEye + 8)};
    float forward[3] = {G<float>(player + kPlayerForward), G<float>(player + kPlayerForward + 4),
                        G<float>(player + kPlayerForward + 8)};
    const bool valid = ValidTraceVector(body, 100000.0f) && ValidTraceVector(eye, 100000.0f) &&
                       ValidTraceVector(forward, 2.0f);
    if (!valid) {
        LOGI("coop: player-trace role=%s epoch=%u phase=%u frame=%u world=0x%08X player=0x%08X valid=0",
             role == game::coop::Role::kHost ? "host" : "guest", epoch, static_cast<unsigned>(phase), frame, world,
             player);
        return;
    }

    LOGI("coop: player-trace role=%s epoch=%u phase=%u frame=%u world=0x%08X player=0x%08X valid=1 "
         "body=(%.2f,%.2f,%.2f) eye=(%.2f,%.2f,%.2f) forward=(%.3f,%.3f,%.3f) weapon=0x%08X",
         role == game::coop::Role::kHost ? "host" : "guest", epoch, static_cast<unsigned>(phase), frame, world,
         player,
         body[0], body[1], body[2], eye[0], eye[1], eye[2], forward[0], forward[1], forward[2],
         R32(player + kPlayerWeapon));
}

bool IsActorInLiveList(uint32_t manager, uint32_t actor) {
    if (!manager || !actor || manager != R32(layout::coop::kActorManager)) return false;
    const uint32_t used = R32(manager + layout::coop::kActorCount);
    const uint32_t capacity = R32(manager + layout::coop::kActorCapacity);
    const uint32_t list = R32(manager + layout::coop::kActorList);
    // The live array is sparse after removals, so scan its bounded capacity;
    // still reject inconsistent manager counts before trusting the table.
    if (!list || capacity == 0 || capacity > 64 || used == 0 || used > capacity) return false;
    for (uint32_t i = 0; i < capacity; ++i) {
        if (R32(list + i * sizeof(uint32_t)) == actor) return true;
    }
    return false;
}

void LogNativeActorSpawn(uint32_t actor, uint32_t raw_eax, uint32_t raw_stack4, uint32_t raw_stack8,
                         uint32_t manager_before, uint32_t live_before) {
    const uint32_t manager = R32(layout::coop::kActorManager);
    if (!actor || !manager) {
        LOGI("coop: spawn-trace result=empty actor=0x%08X manager=0x%08X", actor, manager);
        return;
    }
    const uint32_t capacity = R32(manager + layout::coop::kActorCapacity);
    const bool in_live_list = manager == manager_before && IsActorInLiveList(manager, actor);
    // EAX is expected to be the new actor on success, but only dereference it
    // after the current manager's bounded live list confirms that identity.
    if (!in_live_list || R32(actor) != layout::coop::kActorVtable ||
        R32(actor + layout::coop::kActorState) != kActorAlive) {
        LOGI("coop: spawn-trace candidate=0x%08X raw_eax=0x%08X raw_stack=(0x%08X,0x%08X) "
             "validated=0 manager=0x%08X manager_before=0x%08X live_before=%u",
             actor, raw_eax, raw_stack4, raw_stack8, manager, manager_before, live_before);
        return;
    }
    const uint32_t controller = R32(actor + layout::coop::kActorController);
    const uint32_t live_after = R32(manager + layout::coop::kActorCount);
    LOGI("coop: spawn-trace actor=0x%08X validated=1 raw_eax=0x%08X raw_stack=(0x%08X,0x%08X) "
         "manager=0x%08X manager_before=0x%08X "
         "live=%u->%u capacity=%u type=%u state=%u key=%08X:%08X generation=%u "
         "group=0x%08X hp=%.2f pos=(%.2f,%.2f,%.2f) weapon=0x%08X "
         "controller=0x%08X anim=0x%08X physics=%u/%u/%u",
         actor, raw_eax, raw_stack4, raw_stack8, manager, manager_before, live_before, live_after, capacity,
         R32(actor + 0xC4),
         R32(actor + layout::coop::kActorState), R32(actor + layout::coop::kActorKeyA),
         R32(actor + layout::coop::kActorKeyB), R32(actor + layout::coop::kActorGeneration),
         R32(actor + 0x388), G<float>(actor + layout::coop::kActorHealth),
         G<float>(actor + layout::coop::kActorPosition), G<float>(actor + layout::coop::kActorPosition + 4),
         G<float>(actor + layout::coop::kActorPosition + 8), R32(actor + 0x29C), controller,
         R32(actor + 0x328), G<uint8_t>(actor + 0x3AC), G<uint8_t>(actor + 0x3AD),
         G<uint8_t>(actor + 0x3AF));
}

}  // namespace

// The numbers in the pure header are the mirror of the ones in layout.h, so
// the pure decisions can be tested without the game. The world layer checks
// that they are the same when it is built.
static_assert(layout::coop::kActorUnitTable == game::coop::kUnitTableOffset, "the unit table moved");
static_assert(layout::coop::kActorUnitStride == game::coop::kUnitStride, "the stride of a unit moved");
static_assert(layout::coop::kActorManagerSize == game::coop::kManagerSize, "the size of the manager moved");

namespace game {
namespace coop {
namespace {

// the world direction of an actor: the engine keeps it at actor+0x20, and it
// is the transform of the actor's own direction (actor+0x60) by the actor's
// matrix, which is what sub_00012600 computes.
void ReadDirection(uint32_t actor, float* direction) {
    for (int i = 0; i < 3; i++) direction[i] = G<float>(actor + layout::coop::kActorDirection + i * 4);
}

// the yaw and the pitch of a world direction. The convention is the one the
// the game already uses for the player: the yaw turns around the up
// axis and the pitch tilts it.
void DirectionToAngles(const float* direction, float* yaw, float* pitch) {
    float length =
        std::sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
    if (length <= 1e-4f) {
        *yaw = 0.0f;
        *pitch = 0.0f;
        return;
    }
    *yaw = std::atan2(direction[0], direction[2]);
    *pitch = std::asin(std::clamp(direction[1] / length, -1.0f, 1.0f));
}

// the world direction of a yaw and a pitch, the way round of the above.
void AnglesToDirection(float yaw, float pitch, float* direction) {
    float cos_pitch = std::cos(pitch);
    direction[0] = std::sin(yaw) * cos_pitch;
    direction[1] = std::sin(pitch);
    direction[2] = std::cos(yaw) * cos_pitch;
}

// The actor's own frame: the matrix's three rows at actor+0x70, +0x80 and
// +0x90 are the actor's axes. The engine turns a direction of the actor's own
// frame into a world direction with the sum of the rows scaled by it, so the
// transpose of that sum is the way back.
void WorldToLocalDirection(uint32_t actor, const float* world, float* local) {
    for (int i = 0; i < 3; i++) {
        local[i] = world[0] * G<float>(actor + layout::coop::kActorBasis + i * 4) +
                   world[1] * G<float>(actor + layout::coop::kActorBasis + 16 + i * 4) +
                   world[2] * G<float>(actor + layout::coop::kActorBasis + 32 + i * 4);
    }
}

}  // namespace

World& World::Get() {
    static World instance;
    return instance;
}

void World::SetRole(Role role) { role_.store(role, std::memory_order_release); }

void World::SetEpoch(uint32_t epoch) {
    if (epoch == epoch_.load(std::memory_order_acquire)) return;
    epoch_.store(epoch, std::memory_order_release);
    order_.Reset(epoch);
}

// The round handler calls this from the thread of the network. The modules
// of the client keep their per-round state on the engine's thread, which
// walks it without a lock: their Reset only drops their queues and leaves
// the rest for the engine's thread, at the top of its next frame.
//
// The order of the events and the counters stay here, on this thread: the
// order is only ever read and written by the thread of the network (the
// session's event handler), and the counters are atomic and count the new
// round's first events, which this thread may apply before the engine's
// next frame - reset later, they would lose those and the two summaries
// would disagree.
void World::ResetRound(uint32_t epoch) {
    epoch_.store(epoch, std::memory_order_release);
    actors::Reset(epoch);
    pickups::Reset(epoch);
    repl::Reset(epoch);
    combat::ResetRound();
    order_.Reset(epoch);
    counters_.Reset();
    hits_sent_ = 0;
    hits_asked_ = 0;
    hits_applied_ = 0;
    hits_refused_ = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        guest_hits_.clear();
        pending_events_.clear();
        outgoing_events_.clear();
        object_replay_frames_.Reset();
    }
    // a new round: the partner of the previous one is gone. The partner is
    // the engine's thread's (UpdatePartnerPose walks it), so it goes there.
    partner_reset_pending_.store(true, std::memory_order_release);
}

void World::EngineFrame() {
    if (partner_reset_pending_.exchange(false, std::memory_order_acq_rel)) {
        ResetPartner();
        reconciled_objects_.clear();
    }
}

// The actors the manager holds. The live list is an array of pointers with a
// fixed number of slots and the slots that are not in use are null, so they
// are skipped; the engine walks the same array the same way.
//
// The body of the partner is in that list too - it has to be, or the engine
// would not draw it - and it is not an actor of the level: it is not in the
// snapshot of the host and it is not paired with anything. It is skipped
// here, so the pairing of the two copies of the level does not see an actor
// that the other side does not have.
uint32_t World::EnumerateActors(std::vector<uint32_t>* actors) const {
    actors->clear();
    uint32_t manager = R32(layout::coop::kActorManager);
    if (!manager) return 0;
    uint32_t list = R32(manager + layout::coop::kActorList);
    if (!list) return 0;
    uint32_t capacity = R32(manager + layout::coop::kActorCapacity);
    uint32_t used = R32(manager + layout::coop::kActorCount);
    if (capacity > 64) capacity = 64;
    const uint32_t body = Body::Get().Actor();
    for (uint32_t i = 0; i < capacity; i++) {
        uint32_t actor = R32(list + i * 4);
        if (!actor) continue;
        if (R32(actor) != layout::coop::kActorVtable) continue;
        // a recycled actor is out of the world: its identity is cleared and
        // the engine does not draw it
        if (R32(actor + layout::coop::kActorState) == kActorRecycled) continue;
        // the body of the partner is not an actor of the level
        if (body && actor == body) continue;
        actors->push_back(actor);
    }
    return used;
}

// The host: what the snapshot says about one actor.
void World::ReadActorState(uint32_t actor, net::coop::ActorState* state) const {
    state->native_a = R32(actor + layout::coop::kActorKeyA);
    state->native_b = R32(actor + layout::coop::kActorKeyB);
    state->generation = R32(actor + layout::coop::kActorGeneration);
    state->type = static_cast<uint16_t>(R32(actor + layout::coop::kActorType));
    for (int i = 0; i < 3; i++) {
        state->pos[i] = G<float>(actor + layout::coop::kActorPosition + i * 4);
    }
    float direction[3] = {0.0f, 0.0f, 0.0f};
    ReadDirection(actor, direction);
    DirectionToAngles(direction, &state->yaw, &state->pitch);
    // The facing is the actor's matrix: its front row (+0x90, the front of a
    // yaw is (sin, 0, cos)). The direction at +0x20 is where the actor is
    // told to turn, and the guest's puppets drew the soldiers facing that -
    // with their backs to the players while the host's aimed at them.
    {
        const uint32_t front = actor + layout::coop::kActorBasis + 32;
        const float fx = G<float>(front), fz = G<float>(front + 8);
        if (std::isfinite(fx) && std::isfinite(fz) && fx * fx + fz * fz > 0.25f) state->yaw = std::atan2(fx, fz);
    }
    state->health = G<float>(actor + layout::coop::kActorHealth);
    uint32_t actor_state = R32(actor + layout::coop::kActorState);
    bool dead = actor_state == kActorDead || state->health <= 0.0f;
    state->flags = dead ? net::coop::kActorDead : 0;
}

// The engine's thread: the copy of the live actors.
//
// The thread that draws must not read the engine's memory: the engine
// changes it while it runs. The list of the actors can lose a slot between
// the read of the pointer and the read of the actor, and the read of an
// actor that is not there any more is a wild read in the address space of
// the host. So the engine's own thread takes the copy, and the thread that
// draws works on the copy.
void World::TakeActorCopy() {
    std::vector<uint32_t> actors;
    EnumerateActors(&actors);
    std::vector<ActorCopy> copy;
    copy.reserve(actors.size());
    for (uint32_t actor : actors) {
        ActorCopy entry;
        entry.actor = actor;
        ReadActorState(actor, &entry.state);
        copy.push_back(entry);
    }
    const uint32_t frame = R32Frame();
    std::lock_guard<std::mutex> lock(mutex_);
    actor_copy_ = std::move(copy);
    actor_copy_valid_ = true;
    actor_copy_frame_ = frame;
}

// The copy the engine's thread left. The lock is the world's own, and it is
// not held while the code calls out.
std::vector<World::ActorCopy> World::CopyActors(uint32_t* frame) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (frame) *frame = actor_copy_frame_;
    return actor_copy_;
}

bool World::PlayHostDamage(const net::coop::Event& event) {
    return ReplayDamage(event, 1) == ReplayResult::kApplied;
}

// The guest, the world v2: the pose the replication interpolated, through
// the engine's own "set the direction" and "set the position" - no chase,
// no life. A dead or recycled actor gets nothing (WriteActorState says why).
void World::WriteActorPose(uint32_t actor, const float pos[3], float yaw, float pitch) {
    if (R32(actor + layout::coop::kActorState) != kActorAlive) return;
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]) || !std::isfinite(yaw) ||
        !std::isfinite(pitch))
        return;
    X86Context& ctx = CurrentContext();
    const uint32_t scratch = Scratch();
    float world[3] = {0.0f, 0.0f, 0.0f};
    AnglesToDirection(yaw, pitch, world);
    float local[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    WorldToLocalDirection(actor, world, local);
    std::memcpy(HostPtr(scratch + kScratchDirection), local, 16);
    const float position[4] = {pos[0], pos[1], pos[2], 1.0f};
    std::memcpy(HostPtr(scratch + kScratchPosition), position, 16);
    ctx.eax = scratch + kScratchDirection;
    ctx.ecx = actor;
    CallGuest(ctx, layout::coop::kSetDirection, {});
    ctx.eax = scratch + kScratchPosition;
    ctx.ecx = actor;
    CallGuest(ctx, layout::coop::kSetPosition, {});
    // The engine's "set the direction" only says where to turn: the turn is
    // the native tick's, and the guest's soldiers do not tick. The facing
    // goes into the matrix, the way the partner's body writes its own
    // (Body::WriteTransform): the rows are the right, the up and the front.
    const float c = std::cos(yaw), sn = std::sin(yaw);
    const uint32_t basis = actor + layout::coop::kActorBasis;
    const float rows[3][3] = {{c, 0.0f, -sn}, {0.0f, 1.0f, 0.0f}, {sn, 0.0f, c}};
    for (int r = 0; r < 3; ++r)
        for (int i = 0; i < 3; ++i) G<float>(basis + r * 16 + i * 4) = rows[r][i];
}

// The guest, the world v2: a death the guest never saw (its ActorDamaged was
// lost or skipped). It is made the way the test kill makes one - the guest's
// life plus 1000, radius 1, type 1 - through ReplayDamage, flagged so its
// line says reason=reconcile and carries no seq (the gate's seq= lines are
// the events of the host, in their order).
bool World::ReconcileDeath(uint32_t actor) {
    if (R32(actor + layout::coop::kActorState) != kActorAlive) return false;
    const float health = G<float>(actor + layout::coop::kActorHealth);
    net::coop::Event event;
    auto& s = event.state;
    s.start_epoch = epoch_.load(std::memory_order_acquire);
    s.event_seq = 0;
    s.event_type = static_cast<uint8_t>(net::coop::EventType::ActorDamaged);
    s.damage_type = 1;
    s.native_a = R32(actor + layout::coop::kActorKeyA);
    s.native_b = R32(actor + layout::coop::kActorKeyB);
    s.generation = R32(actor + layout::coop::kActorGeneration);
    s.object_type = static_cast<uint16_t>(R32(actor + layout::coop::kActorType));
    s.value = (std::isfinite(health) ? health : 0.0f) + 1000.0f;
    s.radius = 1.0f;
    for (int i = 0; i < 3; ++i) s.pos[i] = G<float>(actor + layout::coop::kActorPosition + i * 4);
    s.dir[2] = 1.0f;
    s.activation.transform[0] = health;
    s.activation.transform[1] = 0.0f;
    const bool applied = ReplayDamage(event, 1, true) == ReplayResult::kApplied;
    if (applied) reconciled_deaths_.fetch_add(1, std::memory_order_acq_rel);
    return applied;
}

// The guest, the world v2: the pairing from the bindings. It is said when it
// changed (the replication asks), and the gate reads the last one.
void World::ReportPairing(uint32_t paired, uint32_t unpaired, uint32_t missing) {
    counters_.unpaired = unpaired;
    const std::string epoch = std::to_string(epoch_.load(std::memory_order_acquire));
    LOGI("%s", FormatLog("pair", {{"epoch", epoch},
                                   {"paired", std::to_string(paired)},
                                   {"unpaired", std::to_string(unpaired)},
                                   {"missing", std::to_string(missing)},
                                   {"source", "v2"}})
                       .c_str());
    if (unpaired != last_unpaired_) {
        last_unpaired_ = unpaired;
        LOGI("%s", FormatLog("unpaired", {{"side", "guest"}, {"count", std::to_string(unpaired)}, {"epoch", epoch}})
                           .c_str());
    }
    if (missing != last_missing_) {
        last_missing_ = missing;
        LOGI("%s", FormatLog("unpaired", {{"side", "host"}, {"count", std::to_string(missing)}, {"epoch", epoch}})
                           .c_str());
    }
}

// The guest: the host's damage, through the engine's own damage routine. The
// routine runs the whole death chain, so the guest's mission script advances
// the way the host's does.
ReplayResult World::ReplayDamage(const net::coop::Event& event, uint32_t waits, bool reconcile) {
    const net::coop::EventState& state = event.state;

    // the actor the event is about
    uint32_t actor = 0;
    std::vector<uint32_t> actors;
    EnumerateActors(&actors);
    for (uint32_t candidate : actors) {
        if (R32(candidate + layout::coop::kActorKeyA) != state.native_a) continue;
        if (R32(candidate + layout::coop::kActorKeyB) != state.native_b) continue;
        if (R32(candidate + layout::coop::kActorGeneration) != state.generation) continue;
        if (static_cast<uint16_t>(R32(candidate + layout::coop::kActorType)) != state.object_type) continue;
        actor = candidate;
        break;
    }
    if (!actor) {
        // The same script object, activated in another order on the other
        // side: the generation is the manager's activation counter and the
        // two processes do not count in the same order.
        //
        // The pair at actor+0x08 / actor+0x0C is the engine's own key for
        // the script object, so one candidate with that pair and that type
        // is the actor. When there are several, the position tells them
        // apart: the same script object can be activated again, and the
        // second one is somewhere else.
        std::vector<uint32_t> candidates;
        for (uint32_t candidate : actors) {
            if (R32(candidate + layout::coop::kActorKeyA) != state.native_a) continue;
            if (R32(candidate + layout::coop::kActorKeyB) != state.native_b) continue;
            if (static_cast<uint16_t>(R32(candidate + layout::coop::kActorType)) != state.object_type) continue;
            candidates.push_back(candidate);
        }
        if (candidates.size() == 1) {
            actor = candidates.front();
        } else if (candidates.size() > 1) {
            // The position that tells them apart is the position of the
            // actor, and not the point of the impact: the impact is where
            // the hit landed, and it says nothing about which actor of the
            // script object was hit. The host's snapshot carries the actor
            // with the whole identity, so the position of the host's actor
            // is the one that identifies it.
            float host_position[3] = {0.0f, 0.0f, 0.0f};
            if (HostActorPosition(state, host_position)) {
                float best_distance = 0.0f;
                for (uint32_t candidate : candidates) {
                    const float dx = G<float>(candidate + layout::coop::kActorPosition) - host_position[0];
                    const float dy = G<float>(candidate + layout::coop::kActorPosition + 4) - host_position[1];
                    const float dz = G<float>(candidate + layout::coop::kActorPosition + 8) - host_position[2];
                    const float distance = dx * dx + dy * dy + dz * dz;
                    if (!actor || distance < best_distance) {
                        actor = candidate;
                        best_distance = distance;
                    }
                }
                // The candidate that is too far away is another actor: the
                // damage is not put in it.
                if (best_distance > kPairDistance) actor = 0;
            }
            // Without the position of the host's actor there is nothing that
            // tells the candidates apart, and the damage is not put in an
            // arbitrary one: the world would go on without the death.
        }
    }
    if (!actor) {
        // The guest does not have the actor the event is about: it is either
        // already gone, which the death chain explains, or it is not there
        // yet, which the level script of the guest will fix.
        //
        // The line is written once, when the wait starts: the event is
        // tried again in every frame, and a log that says the same thing
        // every frame hides the one thing that matters.
        if (waits == 0) {
            counters_.skipped++;
            std::string keys;
            for (uint32_t candidate : actors) {
                keys += " " + std::to_string(R32(candidate + layout::coop::kActorKeyA)) + "/" +
                        std::to_string(R32(candidate + layout::coop::kActorKeyB)) + "/" +
                        std::to_string(R32(candidate + layout::coop::kActorGeneration)) + "/" +
                        std::to_string(R32(candidate + layout::coop::kActorType));
            }
            LOGI("%s", game::coop::FormatLog("apply", {{"kind", "damage"},
                                                       {"reason", "no_actor"},
                                                       {"epoch", std::to_string(state.start_epoch)},
                                                       {"want", std::to_string(state.native_a) + "/" +
                                                                     std::to_string(state.native_b) + "/" +
                                                                     std::to_string(state.generation) + "/" +
                                                                     std::to_string(state.object_type)},
                                                       {"have", keys}})
                               .c_str());
        }
        // The actor may still come: the two copies of the level activate the
        // objects of the level at their own pace, so the guest's actor can
        // be a frame or two behind the host's.
        return ReplayResult::kNoActor;
    }

    // a dead actor takes no more damage, and the routine is not safe to run
    // twice for the same hit
    uint32_t actor_state = R32(actor + layout::coop::kActorState);
    if (actor_state != kActorAlive) {
        counters_.skipped++;
        LOGI("%s", FormatLog("apply", {{"kind", "damage"},
                                       {"reason", "not_alive"},
                                       {"actor", std::to_string(actor)},
                                       {"state", std::to_string(actor_state)}})
                           .c_str());
        return ReplayResult::kSkipped;
    }

    // the guest's memory for what the routine reads: the direction and the
    // damage event, both 16 byte vectors in the guest's memory
    uint32_t scratch = Scratch();
    float direction[4] = {state.dir[0], state.dir[1], state.dir[2], 0.0f};
    std::memcpy(HostPtr(scratch + kScratchHit), direction, 16);
    uint32_t event_ptr = scratch + kScratchEvent;
    float origin[4] = {state.pos[0], state.pos[1], state.pos[2], 0.0f};
    std::memcpy(HostPtr(event_ptr), origin, 16);
    float damage = state.value;
    float radius = state.radius;
    std::memcpy(HostPtr(event_ptr + layout::coop::kDamageEventDamage), &damage, 4);
    std::memcpy(HostPtr(event_ptr + layout::coop::kDamageEventRadius), &radius, 4);
    W32(event_ptr + layout::coop::kDamageEventType, state.damage_type);
    W32(event_ptr + layout::coop::kDamageEventFlag, state.flags);
    W32(event_ptr + 0x20, 0);  // the countdown of the event
    W32(event_ptr + 0x24, 0);

    // the call: the engine's own damage routine, with the arguments it takes
    X86Context& ctx = CurrentContext();
    const float before = G<float>(actor + layout::coop::kActorHealth);
    const uint32_t controller = R32(actor + layout::coop::kActorController);
    const uint32_t mode = controller ? R32(controller + 0x90) : 0;
    const uint32_t part = controller ? R32(controller + 0xCA8) : 0;
    // The controller's hit state, the way the host had it: the routine
    // reads the body part and skips the damage for some of them.
    const uint32_t guest_controller = R32(actor + layout::coop::kActorController);
    uint32_t saved_mode = 0;
    uint32_t saved_part = 0;
    if (guest_controller) {
        saved_mode = R32(guest_controller + 0x90);
        saved_part = R32(guest_controller + 0xCA8);
        W32(guest_controller + 0x90, state.hit_state & 0xFF);
        W32(guest_controller + 0xCA8, (state.hit_state >> 8) & 0xFF);
    }
    // Start from the host's pre-hit health, regardless of snapshot order.
    G<float>(actor + layout::coop::kActorHealth) = state.activation.transform[0];
    g_replay_depth++;
    ctx.ecx = actor;
    CallGuest(ctx, layout::coop::kDamageMethod,
              {actor + layout::coop::kActorPosition, scratch + kScratchHit, Bits(damage), event_ptr,
               Bits(radius), state.damage_type, state.flags});
    g_replay_depth--;
    // The restore only happens when the actor is still alive. The death
    // chain releases the controller and the physics, and writing to a
    // released controller is a write into freed memory: the host's heap
    // comes apart a moment later, far away from here.
    if (guest_controller && R32(actor + layout::coop::kActorState) == kActorAlive) {
        W32(guest_controller + 0x90, saved_mode);
        W32(guest_controller + 0xCA8, saved_part);
    }
    if (R32(actor + layout::coop::kActorState) == kActorAlive)
        G<float>(actor + layout::coop::kActorHealth) = state.activation.transform[1];
    const float after = G<float>(actor + layout::coop::kActorHealth);
    counters_.applied++;
    if (reconcile) {
        // Rare, and the evidence of a lost death: always said. No seq: it is
        // not an event of the host.
        LOGI("%s", FormatLog("apply", {{"kind", "damage"},
                                       {"reason", "reconcile"},
                                       {"actor", std::to_string(actor)},
                                       {"key_a", std::to_string(state.native_a)},
                                       {"key_b", std::to_string(state.native_b)},
                                       {"generation", std::to_string(state.generation)},
                                       {"before", LogNumber(before)},
                                       {"state", std::to_string(R32(actor + layout::coop::kActorState))}})
                           .c_str());
        LOGI("coop: reconcile what=death side=guest actor=%08X key=%u/%u/%u state=%u", actor, state.native_a,
             state.native_b, state.generation, R32(actor + layout::coop::kActorState));
        return ReplayResult::kApplied;
    }
    // Two lines per damage of the host: only in the verbose log.
    if (!net::coop::Verbose()) return ReplayResult::kApplied;
    LOGI("%s", game::coop::FormatLog("damage", {{"side", "guest"},
                                    {"actor", std::to_string(actor)},
                                    {"before", game::coop::LogNumber(before)},
                                    {"after", game::coop::LogNumber(after)},
                                    {"mode", std::to_string(mode)},
                                    {"part", std::to_string(part)}})
                           .c_str());
    LOGI("%s", FormatLog("apply", {{"kind", "damage"},
                                   {"actor", std::to_string(actor)},
                                   {"key_a", std::to_string(state.native_a)},
                                   {"key_b", std::to_string(state.native_b)},
                                   {"generation", std::to_string(state.generation)},
                                   {"damage", LogNumber(damage)},
                                   // The state word, not the life: a dead actor
                                   // is recycled and its slot says nothing
                                   // about the life any more.
                                   {"state", std::to_string(R32(actor + layout::coop::kActorState))},
                                   {"seq", std::to_string(state.event_seq)}})
                       .c_str());
    return ReplayResult::kApplied;
}

// The guest: the living actor with this identity, or zero.
//
// The pair at actor+0x08 / actor+0x0C is the engine's own key for the script
// object, so two actors with the same pair are the same object of the level.
uint32_t World::FindLiveActor(uint32_t key_a, uint32_t key_b) const {
    if (key_a == 0 && key_b == 0) return 0;  // the player of this process
    std::vector<uint32_t> actors;
    EnumerateActors(&actors);
    for (uint32_t actor : actors) {
        if (R32(actor + layout::coop::kActorKeyA) != key_a) continue;
        if (R32(actor + layout::coop::kActorKeyB) != key_b) continue;
        return actor;
    }
    return 0;
}

// The guest: the position of the host's actor with this identity, from the
// world v2's newest record of the NetId that has it.
bool World::HostActorPosition(const net::coop::EventState& state, float* position) {
    return repl::HostActorPosition(state.native_a, state.native_b, state.generation, state.object_type, position);
}

// The host: the engine activated an actor, and the guest has to activate its
// own copy of it.
//
// The event carries what the activation needs and what does not travel: the
// identity and the type are already in the event, the descriptor travels as
// its place in the manager's table of units, and the transform of the spawn
// travels as its content, because it lives in the stack of the caller.
void World::SetEventPublisher(EventPublisher publisher) {
    std::lock_guard<std::mutex> lock(mutex_);
    publisher_ = std::move(publisher);
}

void World::PublishActivation(const ActivationCall& call) {
    if (!IsHost() || !call.actor) return;
    // A client does not activate: its actors are the host's spawns and the
    // world v2 (S7). Only a guest that simulates is told.
    if (!client::GuestSimulates()) return;
    // The player of this process is not an object of the level: each side
    // has its own, and the engine gives it no identity.
    if (call.key_a == 0 && call.key_b == 0) return;
    const uint32_t manager = R32(layout::coop::kActorManager);
    if (!manager) return;
    const int32_t offset = static_cast<int32_t>(call.descriptor - manager);
    if (!IsUnitDescriptor(offset)) {
        // The descriptor is not a unit of the level: the guest would have no
        // way of finding its own copy, so the activation is not published.
        // It has to be visible: a silent divergence is the worst outcome.
        counters_.divergent++;
        LOGI("%s", FormatLog("divergence", {{"reason", "descriptor"},
                                             {"epoch", std::to_string(epoch_.load(std::memory_order_acquire))},
                                             {"descriptor", std::to_string(call.descriptor)},
                                             {"manager", std::to_string(manager)}})
                           .c_str());
        return;
    }
    net::coop::Event event;
    event.state.start_epoch = epoch_.load(std::memory_order_acquire);
    event.state.event_type = static_cast<uint8_t>(net::coop::EventType::ActorActivated);
    event.state.native_a = call.key_a;
    event.state.native_b = call.key_b;
    event.state.generation = R32(call.actor + layout::coop::kActorGeneration);
    event.state.object_type = static_cast<uint16_t>(R32(call.actor + layout::coop::kActorType));
    for (int i = 0; i < 3; i++) {
        event.state.pos[i] = G<float>(call.actor + layout::coop::kActorPosition + i * 4);
    }
    event.state.activation.descriptor_offset = offset;
    event.state.activation.third = call.third;
    event.state.activation.arg6 = call.arg6;
    event.state.activation.arg7 = call.arg7;
    event.state.activation.arg8 = call.arg8;
    event.state.activation.arg9 = call.arg9;
    for (int i = 0; i < 4; i++) event.state.activation.transform[i] = call.transform[i];
    counters_.events++;
    LOGI("%s", FormatLog("activate", {{"side", "host"},
                                       {"actor", std::to_string(call.actor)},
                                       {"key_a", std::to_string(call.key_a)},
                                       {"key_b", std::to_string(call.key_b)},
                                       {"generation", std::to_string(event.state.generation)},
                                       {"type", std::to_string(event.state.object_type)},
                                       {"unit", std::to_string(offset)}})
                           .c_str());
    // The event goes out now, from the engine's thread, so it keeps the
    // place of the activation in the order of the events. The damage of the
    // actor that was just activated has to come after it.
    // The publisher is called with a copy of it and with the lock let go:
    // it goes to the session and to the network, and the lock of the world
    // layer is never held while another lock is taken.
    EventPublisher publisher;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        publisher = publisher_;
    }
    if (publisher) {
        publisher(event);
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    outgoing_events_.push_back(event);
}

// The guest: what the host published about this object of the level.
// The list of the activations is under the lock: the guest's own script
// activates the objects of the level on the engine's thread and the word of
// the host arrives on the thread that draws. The pointer is only good while
// the lock is held, so the caller keeps it.
World::HostActivation* World::FindHostActivation(uint32_t key_a, uint32_t key_b) {
    std::lock_guard<std::mutex> lock(mutex_);
    return FindHostActivationLocked(key_a, key_b);
}

World::HostActivation* World::FindHostActivationLocked(uint32_t key_a, uint32_t key_b) {
    for (HostActivation& known : host_activations_) {
        if (known.key_a == key_a && known.key_b == key_b) return &known;
    }
    return nullptr;
}

// The guest: the host activated an actor, and the guest has to have it too.
//
// The guest's own level script runs the whole level, so it activates the
// objects of the level on its own - but it does not do it at the same time as
// the host, because the level script reacts to where the player is and the
// two players are in different places.
//
// The word of the host is what tells the guest which generation the object
// of the level has. The guest's engine gives the actor the generation of its
// own counter, and the two counters do not count in the same order, so the
// guest takes the host's number: the host is the authority of the world,
// and the two sides have to agree on which actor is which.
bool World::ApplyActivation(const net::coop::Event& event) {
    if (!IsGuest()) return false;
    const net::coop::EventState& state = event.state;
    const net::coop::ActivationState& activation = state.activation;

    // The list of the activations of the host is under the lock: the guest's
    // own script activates the objects of the level on the engine's thread
    // and the word of the host arrives on the thread that draws. Two threads
    // growing the same vector would corrupt the heap, and the corruption
    // would show up far away from here.
    uint32_t existing = 0;
    ActivationAction action = ActivationAction::kWait;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        HostActivation* known = FindHostActivationLocked(state.native_a, state.native_b);
        if (!known) {
            known = &host_activations_.emplace_back();
            known->key_a = state.native_a;
            known->key_b = state.native_b;
        }
        // The guest's own level script was ahead of the host: it activated
        // the object before the host's word came, and its actor takes the
        // host's generation now, so the two sides agree on which actor is
        // which.
        existing = FindLiveActor(state.native_a, state.native_b);
        action = DecideActivation(state, known->ledger, existing != 0);
        if (action == ActivationAction::kAdopt) {
            known->ledger.own--;
            W32(existing + layout::coop::kActorGeneration, state.generation);
        } else if (action == ActivationAction::kWait) {
            known->ledger.generations.push_back(state.generation);
        }
    }
    if (action == ActivationAction::kReject) {
        // The descriptor is not a unit of the level: the guest has no way of
        // finding its own copy of it.
        counters_.skipped++;
        LOGI("%s", FormatLog("apply", {{"kind", "activation"},
                                       {"reason", "descriptor"},
                                       {"epoch", std::to_string(state.start_epoch)},
                                       {"unit", std::to_string(activation.descriptor_offset)}})
                           .c_str());
        return false;
    }
    if (action == ActivationAction::kAdopt) {
        counters_.adopted++;
        LOGI("%s", FormatLog("apply", {{"kind", "activation"},
                                       {"reason", "adopted"},
                                       {"actor", std::to_string(existing)},
                                       {"key_a", std::to_string(state.native_a)},
                                       {"key_b", std::to_string(state.native_b)},
                                       {"generation", std::to_string(state.generation)}})
                           .c_str());
        return true;
    }
    // The guest does not have the actor yet: its own level script will
    // activate it. The host's generation is kept, and the actor the guest's
    // script makes takes it.
    LOGI("%s", FormatLog("apply", {{"kind", "activation"},
                                   {"reason", "waiting"},
                                   {"key_a", std::to_string(state.native_a)},
                                   {"key_b", std::to_string(state.native_b)},
                                   {"generation", std::to_string(state.generation)},
                                   {"unit", std::to_string(activation.descriptor_offset)}})
                       .c_str());
    return true;
}

// The guest: the engine's own level script activated an actor.
//
// The guest's script activates the objects of the level on its own. When it
// activates one the host has already activated, the two copies would have
// two actors of the same object of the level, and the engine matches objects
// with the pair of the identity, so the two would fight over the same key.
//
// The engine's own actor wins: it is the one the script knows about. It
// takes the generation the host gave, so the two sides still agree on which
// actor is which.
void World::AfterGuestActivation(uint32_t actor, uint32_t key_a, uint32_t key_b) {
    if (!IsGuest() || !actor) return;
    if (key_a == 0 && key_b == 0) return;  // the player of this process
    // The list of the activations of the host is under the lock: the word of
    // the host arrives on the thread that draws and the guest's own script
    // takes a generation out of it on the engine's thread.
    uint32_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        HostActivation* known = FindHostActivationLocked(key_a, key_b);
        if (!known) return;
        // The generation of the host that goes with this actor: the queue is
        // in the order the host made them, and the guest's script activates
        // the objects in the same order.
        if (!TakeGeneration(&known->ledger, &generation)) {
            // The host has not activated this object yet: the guest's actor
            // keeps the generation of the guest's own counter.
            return;
        }
    }
    W32(actor + layout::coop::kActorGeneration, generation);
    counters_.adopted++;
    LOGI("%s", FormatLog("apply", {{"kind", "activation"},
                                   {"reason", "took"},
                                   {"actor", std::to_string(actor)},
                                   {"key_a", std::to_string(key_a)},
                                   {"key_b", std::to_string(key_b)},
                                   {"generation", std::to_string(generation)}})
                       .c_str());
}

bool World::ApplyEvent(const net::coop::Event& event) {
    if (!IsGuest()) {
        LOGE("%s", FormatLog("error", {{"reason", "not_the_guest"}, {"what", "event"}}).c_str());
        return false;
    }
    const net::coop::EventState& state = event.state;

    // the order: a packet of a round that is over, or one that was already
    // applied, is dropped. The routine is not safe to run twice.
    EventOrderResult result = order_.Accept(state.start_epoch, state.event_seq);
    if (result != EventOrderResult::kAccepted) {
        counters_.divergent++;
        LOGI("%s", FormatLog("divergence",
                             {{"reason", result == EventOrderResult::kStaleEpoch ? "stale_epoch" : "out_of_order"},
                              {"epoch", std::to_string(state.start_epoch)},
                              {"seq", std::to_string(state.event_seq)}})
                           .c_str());
        return false;
    }
    // the event counts on both sides, so the two summaries agree
    counters_.events++;
    // The client runs none of the old replay: the world is the host's, and it
    // will reach the guest as state (docs/COOP-CLIENTE.md).
    if (client::Enabled() && state.event_type == static_cast<uint8_t>(net::coop::EventType::ScriptSpawn)) {
        // The host made an actor: the client makes it too (coop_actors).
        actors::QueueSpawn(event);
        return true;
    }
    if (state.event_type == static_cast<uint8_t>(net::coop::EventType::PickupGranted) ||
        state.event_type == static_cast<uint8_t>(net::coop::EventType::PickupRefused)) {
        // The host's answer to the guest's request for an item (coop_pickups).
        pickups::QueueAnswer(event);
        return true;
    }
    if (state.event_type == static_cast<uint8_t>(net::coop::EventType::PartnerHurt)) {
        // The host's soldiers hurt the pawn: the guest's protagonist takes
        // it on the engine's thread (coop_combat, stage 3 B).
        combat::QueueHurt(event);
        return true;
    }
    if (state.event_type == static_cast<uint8_t>(net::coop::EventType::PickupTaken) ||
        state.event_type == static_cast<uint8_t>(net::coop::EventType::ObjectMotion)) {
        // Retired: the taken bit and the pose of the world v2 say it.
        return true;
    }
    if (client::Enabled()) {
        // The test of a lost event (BLACK_COOP_TEST_SKIP_EVENT=<type>:<count>):
        // the first <count> events of that type are counted and not shown,
        // so the world v2 has to make them good from the state - a death
        // (0, reason=reconcile), a destruction (7, reconcile what=destruct).
        static const std::pair<int, int> skip = [] {
            const char* v = dev::Env("BLACK_COOP_TEST_SKIP_EVENT");
            int type = -1, count = 0;
            if (v) std::sscanf(v, "%d:%d", &type, &count);
            return std::make_pair(type, count);
        }();
        static std::atomic<int> skipped{0};
        if (skip.first == int(state.event_type) && skipped.load() < skip.second) {
            skipped.fetch_add(1);
            LOGI("coop: test what=skip_event type=%u event_seq=%u key=%u/%u/%u", state.event_type, state.event_seq,
                 state.native_a, state.native_b, state.generation);
            return true;
        }
    }
    if (client::Enabled() && state.event_type == static_cast<uint8_t>(net::coop::EventType::ActorDamaged)) {
        // A damage of the host: its reaction and its death, shown on the
        // client's copy of the actor (coop_actors).
        actors::QueueDamage(event);
        return true;
    }
    if (client::DropsReplay(state.event_type)) return true;
    if (state.event_type == static_cast<uint8_t>(net::coop::EventType::ActorActivated)) {
        // The activation of an actor: it is the engine's memory, so it waits
        // for the engine's thread.
        if (Current()) return ApplyActivation(event);
        QueueEvent(event);
        return true;
    }
    if (state.event_type == static_cast<uint8_t>(net::coop::EventType::ScriptSpawn) ||
        state.event_type == static_cast<uint8_t>(net::coop::EventType::Destruction) ||
        state.event_type == static_cast<uint8_t>(net::coop::EventType::ScriptSignal)) {
        // A birth: it waits for the top of the update of the world, where
        // the engine's own spawners run (ProcessPendingSpawns).
        QueueEvent(event);
        return true;
    }
    if (state.event_type != static_cast<uint8_t>(net::coop::EventType::ActorDamaged)) {
        // the other kinds of event are the session's business
        return false;
    }
    if (Current()) {
        // the engine runs on a guest thread, and the routine is the engine's
        const ReplayResult result = ReplayDamage(event, 0);
        if (result == ReplayResult::kNoActor) {
            // The actor is not there yet: the damage waits for it, and the
            // events behind it wait too.
            QueueEvent(event);
        }
        return result == ReplayResult::kApplied;
    }
    // not on a guest thread: the event waits for the next frame of the guest
    QueueEvent(event);
    return true;
}

// The guest: the event goes into the queue, in the order of the sequence.
//
// The queue is in the order of the sequence: the event goes after the ones
// that are older. An event that waits for its actor holds the ones behind
// it, because the engine's death chain is not safe out of order and the
// protocol asks for the activation before the damage of the actor it
// activated.
void World::QueueEvent(const net::coop::Event& event) {
    PendingEvent pending;
    pending.event = event;
    pending.waits = 0;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = pending_events_.begin();
    while (it != pending_events_.end() && it->event.state.event_seq < event.state.event_seq) ++it;
    pending_events_.insert(it, pending);
}

// The guest: the events that arrived outside the engine's thread, in the
// order of the sequence.
//
// The event that waits for its actor stays at the head of the queue and the
// ones behind it wait for it: the order of the events is the order of the
// protocol, and the engine's death chain is not safe out of order.
void World::ProcessPendingEvents() {
    while (true) {
        PendingEvent item;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (pending_events_.empty()) break;
            // nothing touches a soldier in the frame it was made again
            if (born_frame_ == R32Frame()) break;
            item = pending_events_.front();
            // A birth is made at the top of the update of the world, not in
            // the tick of an actor: the list of the actors is being walked
            // here. The events behind it wait for it.
            if (item.event.state.event_type == static_cast<uint8_t>(net::coop::EventType::ScriptSpawn) ||
                item.event.state.event_type == static_cast<uint8_t>(net::coop::EventType::Destruction) ||
                item.event.state.event_type == static_cast<uint8_t>(net::coop::EventType::ScriptSignal))
                break;
            pending_events_.erase(pending_events_.begin());
        }
        if (item.event.state.event_type == static_cast<uint8_t>(net::coop::EventType::ActorActivated)) {
            // The activation comes before the damage of the actor it
            // activated, or the guest would have no actor to damage.
            ApplyActivation(item.event);
            continue;
        }
        const ReplayResult result = ReplayDamage(item.event, item.waits);
        if (result == ReplayResult::kNoActor && item.waits < kMaxActorWaits) {
            // The actor of the damage is not in the world yet: the guest's
            // own level script activates the objects of the level at its own
            // pace, so the actor comes a frame or two later. The damage
            // waits for it at the head of the queue.
            item.waits++;
            std::lock_guard<std::mutex> lock(mutex_);
            pending_events_.insert(pending_events_.begin(), item);
            break;
        }
    }
}

// The guest: the actor's own tick ran, so the host's transform goes in now.
// The tick of the guest would overwrite it otherwise (LAYOUT.md §6).
// Opt-in probe (BLACK_COOP_PROBE_TARGET=1), every 60 frames: what each living
// soldier perceives and aims at (docs/COOP-RE.md §1). The sensor is at
// controller+0x160: three records of 0x60 bytes (the place of the target in
// the AI's table at [0x002D1988]+0xFAC, 12 bytes a place, actor at +8; the
// score at +0x0C), the current record at +0x280 and the mode at +0x28C (1:
// only the type 2, the protagonist; 2: all but the type 2).
namespace {
void ProbeTargets(uint32_t frame) {
    static const bool enabled = [] { const char* v = std::getenv("BLACK_COOP_PROBE_TARGET"); return v && v[0] == '1'; }();
    static uint32_t last = 0;
    if (!enabled || frame - last < 60) return;
    last = frame;
    const uint32_t manager = R32(layout::coop::kActorManager);
    const uint32_t ai = R32(0x002D1988);
    const uint32_t w = R32(layout::kWorld);
    if (!manager || !ai || !w) return;
    const uint32_t protagonist = w + layout::kWorldPlayer;
    const uint32_t pawn = game::coop::Body::Get().Actor();
    auto name = [&](uint32_t a) -> std::string {
        if (!a) return "none";
        if (a == protagonist) return "protagonist";
        if (a == pawn) return "pawn";
        char b[16]; std::snprintf(b, sizeof b, "%08X", a); return b;
    };
    const uint32_t list = R32(manager + layout::coop::kActorList);
    const uint32_t capacity = std::min<uint32_t>(R32(manager + layout::coop::kActorCapacity), 64);
    for (uint32_t i = 0; i < capacity && list; ++i) {
        const uint32_t a = R32(list + i * 4);
        if (!a || R32(a) != layout::coop::kActorVtable || a == pawn) continue;
        if (R32(a + layout::coop::kActorType) != 1 || R32(a + layout::coop::kActorState) != 0) continue;
        const uint32_t c = R32(a + layout::coop::kActorController);
        if (!c) continue;
        const int32_t current = int32_t(R32(c + 0x280));
        std::string records;
        for (int r = 0; r < 3; ++r) {
            const uint32_t rec = c + 0x160 + r * 0x60;
            const int32_t place = int32_t(R32(rec));
            const uint32_t target = place >= 0 && place < 32 ? R32(ai + 0xFB4 + place * 12) : 0;
            char b[96];
            std::snprintf(b, sizeof b, " r%d=%d:%s:%.2f", r, place, name(target).c_str(), G<float>(rec + 0x0C));
            records += b;
        }
        const int32_t cur_place = current >= 0 && current < 3 ? int32_t(R32(c + 0x160 + current * 0x60)) : -1;
        const uint32_t cur_target = cur_place >= 0 && cur_place < 32 ? R32(ai + 0xFB4 + cur_place * 12) : 0;
        LOGI("coop: probe what=target side=%s soldier=%08X key=%u/%u mode=%u team=%u current=%d target=%s%s", 
             game::coop::World::Get().IsHost() ? "host" : "guest", a, R32(a + 8), R32(a + layout::coop::kActorGeneration),
             R32(c + 0x28C), R32(a + 0x39C), current, name(cur_target).c_str(), records.c_str());
    }
    if (pawn)
        LOGI("coop: probe what=target_pawn side=%s pawn=%08X type=%u team=%u slot=%d protagonist_team=%u",
             game::coop::World::Get().IsHost() ? "host" : "guest", pawn, R32(pawn + layout::coop::kActorType),
             R32(pawn + 0x39C), int32_t(R32(pawn + 0x378)), R32(protagonist + 0x39C));
}
}  // namespace

// Opt-in probe (BLACK_COOP_PROBE_OBJECTS=1): the objects of the world the
// update walks (`sub_001F1080`: the list at world+0x5CB4, the next at +0xB0,
// the type at +0xC4). Once, how many of each type and class; then every 15
// frames, each object that moved or turned (its matrix, +0x70..+0xAC) - a
// door that opens turns.
namespace {
void ProbeObjects(uint32_t frame) {
    static const bool enabled = [] { const char* v = std::getenv("BLACK_COOP_PROBE_OBJECTS"); return v && v[0] == '1'; }();
    static uint32_t last = 0;
    if (!enabled || frame - last < 15) return;
    last = frame;
    const uint32_t w = R32(layout::kWorld);
    if (!w) return;
    struct Seen { uint32_t object; float m[16]; };
    static std::vector<Seen> seen;
    static bool inventoried = false;
    std::vector<std::pair<uint64_t, uint32_t>> kinds;  // type<<32|vtable, count
    uint32_t count = 0;
    for (uint32_t o = R32(w + 0x5CB4); o && count < 4096; o = R32(o + 0xB0), ++count) {
        const uint32_t type = R32(o + 0xC4), vt = R32(o);
        if (!inventoried) {
            const uint64_t k = (uint64_t(type) << 32) | vt;
            auto it = std::find_if(kinds.begin(), kinds.end(), [&](auto& p) { return p.first == k; });
            if (it == kinds.end()) kinds.emplace_back(k, 1); else it->second++;
        }
        float m[16];
        std::memcpy(m, HostPtr(o + 0x70), sizeof m);
        auto it = std::find_if(seen.begin(), seen.end(), [&](const Seen& x) { return x.object == o; });
        if (it == seen.end()) { Seen x{o, {}}; std::memcpy(x.m, m, sizeof m); seen.push_back(x); continue; }
        float d = 0;
        for (int i = 0; i < 16; ++i) d = std::max(d, std::fabs(m[i] - it->m[i]));
        if (d > 0.01f && type != 1 && type != 2) {
            LOGI("coop: probe what=object_moved side=%s object=%08X type=%u vt=%08X key=%08X/%08X pos=%.2f,%.2f,%.2f front=%.2f,%.2f,%.2f delta=%.3f",
                 game::coop::World::Get().IsHost() ? "host" : "guest", o, type, vt, R32(o + 8), R32(o + 0xC), m[12], m[13],
                 m[14], m[8], m[9], m[10], d);
        }
        std::memcpy(it->m, m, sizeof m);
    }
    if (!inventoried && count) {
        // The level script's container ([0x002D45D0], sub_001E7FF0): its
        // arrays of objects, with the counts as shorts at the start.
        const uint32_t sc = R32(0x002D45D0);
        std::string counts;
        for (int k = 0; k < 0x24; ++k) { char b[12]; std::snprintf(b, sizeof b, " %u", G<uint16_t>(sc + k * 2)); counts += b; }
        LOGI("coop: probe what=script_counts side=%s%s", game::coop::World::Get().IsHost() ? "host" : "guest", counts.c_str());
        for (uint32_t off = 0x48; off <= 0xD0; off += 4) {
            const uint32_t arr = R32(sc + off);
            if (!arr || !mem::IsCommitted(arr)) continue;
            std::string vts;
            uint32_t n = 0;
            for (; n < 64; ++n) {
                const uint32_t e = R32(arr + n * 4);
                if (!e || !mem::IsCommitted(e)) break;
                const uint32_t vt = R32(e);
                if (vt < 0x00288000 || vt > 0x002A0000) break;
                if (n < 3) { char b[40]; std::snprintf(b, sizeof b, " %08X(+48=%08X)", vt, R32(vt + 0x48)); vts += b; }
            }
            if (n) LOGI("coop: probe what=script_array side=%s off=%02X n=%u%s", game::coop::World::Get().IsHost() ? "host" : "guest", off, n, vts.c_str());
        }
        inventoried = true;
        for (auto& [k, n] : kinds)
            LOGI("coop: probe what=object_kind side=%s type=%u vt=%08X count=%u",
                 game::coop::World::Get().IsHost() ? "host" : "guest", uint32_t(k >> 32), uint32_t(k), n);
    }
}
}  // namespace

// Opt-in dump (BLACK_COOP_PROBE_WORLD=<frames>): every <frames>, the state of
// each object of the world that is not an actor - where it is, its life and
// stage, and for an object of parts the stage of each part. Both sides dump,
// so the two logs can be compared object by object.
namespace {
// The two sides dump at the same frame of the host: the guest goes by the
// host's frame of the moment it draws (100 ms behind the newest snapshot),
// and the dump's number is that frame over <frames>, so the two dumps of one
// number are of one moment of the host's world.
void DumpWorld(uint32_t frame) {
    static const uint32_t every = [] { const char* v = std::getenv("BLACK_COOP_PROBE_WORLD"); return v ? uint32_t(std::atoi(v)) : 0u; }();
    static uint32_t last = 0;
    if (!every) return;
    if (game::coop::World::Get().IsGuest()) {
        const uint32_t host_frame = game::coop::repl::GuestHostFrame();
        if (!host_frame) return;
        frame = host_frame;
    }
    const uint32_t dump = frame / every;
    if (!dump || dump == last) return;
    last = dump;
    const uint32_t w = R32(layout::kWorld);
    if (!w) return;
    const char* side = game::coop::World::Get().IsHost() ? "host" : "guest";
    uint32_t count = 0;
    for (uint32_t o = R32(w + 0x5CB4); o && count < 4096; o = R32(o + 0xB0), ++count) {
        if (!mem::IsCommitted(o)) break;
        const uint32_t type = R32(o + 0xC4);
        if (type == 1 || type == 2) continue;
        std::string life;
        if (type == 3) {
            char b[48];
            std::snprintf(b, sizeof b, " life=%.2f stage=%d", G<float>(o + 0x1A0), int32_t(R32(o + 0x1A4)));
            life = b;
        } else if (type == 7) {
            char b[24];
            std::snprintf(b, sizeof b, " taken=%u", G<uint8_t>(o + 0x154));
            life = b;
        } else if (type == 4) {
            const uint32_t parts = R32(o + 0x1A0), n = G<uint8_t>(o + 0x1F5);
            life = " parts=";
            for (uint32_t i = 0; parts && i < n && i < 64; ++i) {
                char b[16];
                std::snprintf(b, sizeof b, "%s%d", i ? "," : "", int32_t(R32(parts + i * 0xC + 4)));
                life += b;
            }
        }
        // The NetId at the end of the line.
        const uint32_t netid = game::coop::World::Get().IsHost() ? game::coop::registry::NetIdOf(o)
                                                                 : game::coop::repl::GuestNetIdOf(o);
        LOGI("coop: world dump=%u frame=%u side=%s object=%08X type=%u vt=%08X key=%08X/%08X done=%u pos=%.2f,%.2f,%.2f front=%.2f,%.2f,%.2f%s netid=%u",
             dump, frame, side, o, type, R32(o), R32(o + 8), R32(o + 0xC), G<uint8_t>(o + 0x13E), G<float>(o + 0xA0),
             G<float>(o + 0xA4), G<float>(o + 0xA8), G<float>(o + 0x90), G<float>(o + 0x94), G<float>(o + 0x98), life.c_str(),
             netid);
    }
}
}  // namespace

void World::AfterActorTick(uint32_t actor) {
    g_actor_ticks++;
    ProbeObjects(R32(layout::coop::kFrameCount));
    ProbeTargets(R32(layout::coop::kFrameCount));
    if (IsHost()) {
        X86Context& ctx = CurrentContext();
        const X86Context saved = ctx;
        ProcessGuestHits();
        ctx = saved;
    }
    // The frame the engine is in. The tick of the actor runs once per actor
    // and the frame is the same for all of them.
    const uint32_t frame = R32(layout::coop::kFrameCount);

    // The copy of the live actors, for the thread that draws. The engine's
    // own thread takes it, once per frame: the thread that draws must not
    // read the engine's memory.
    if (frame != last_copy_frame_) {
        last_copy_frame_ = frame;
        TakeActorCopy();
    }

    // The test harness's kill, on the engine's own thread: the damage goes
    // through the engine's routine, so the host publishes it and the guest
    // replays it. It is the host that kills, so it happens before the guest
    // check below.
    // The kill of the test harness: the thread that draws arms it and the
    // thread that runs the engine fires it, so the actor is taken under the
    // lock and the arm is taken with it.
    //
    // The generation is checked here: the arm was made from the copy, and
    // the slot of the actor can be given to another one in the meantime.
    uint32_t target = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (test_kill_actor_ && actor == test_kill_actor_ &&
            R32(actor + layout::coop::kActorGeneration) == test_kill_generation_) {
            target = test_kill_actor_;
            test_kill_actor_ = 0;
        }
    }
    if (target) {
        X86Context& kill_ctx = CurrentContext();
        uint32_t scratch = Scratch();
        float direction[4] = {0.0f, 0.0f, 1.0f, 0.0f};
        std::memcpy(HostPtr(scratch + kScratchHit), direction, 16);
        uint32_t event_ptr = scratch + kScratchEvent;
        float origin[4] = {G<float>(target + layout::coop::kActorPosition),
                           G<float>(target + layout::coop::kActorPosition + 4),
                           G<float>(target + layout::coop::kActorPosition + 8), 0.0f};
        std::memcpy(HostPtr(event_ptr), origin, 16);
        float damage = 1000.0f;
        float radius = 1.0f;
        std::memcpy(HostPtr(event_ptr + layout::coop::kDamageEventDamage), &damage, 4);
        std::memcpy(HostPtr(event_ptr + layout::coop::kDamageEventRadius), &radius, 4);
        W32(event_ptr + layout::coop::kDamageEventType, 1);
        W32(event_ptr + layout::coop::kDamageEventFlag, 0);
        W32(event_ptr + 0x20, 0);
        kill_ctx.ecx = target;
        CallGuest(kill_ctx, layout::coop::kDamageMethod,
                  {target + layout::coop::kActorPosition, scratch + kScratchHit, Bits(damage), event_ptr, Bits(radius),
                   1, 0});
        LOGI("%s", FormatLog("test", {{"what", "kill"},
                                       {"reason", "applied"},
                                       {"actor", std::to_string(target)},
                                       {"key_a", std::to_string(test_kill_key_a_)},
                                       {"key_b", std::to_string(test_kill_key_b_)},
                                       {"generation", std::to_string(test_kill_generation_)}})
                           .c_str());
    }

    if (!IsGuest()) return;

    // The events that arrived outside the guest thread.
    //
    // The tick of the actor runs once per actor, and the events are applied
    // once per frame: a damage that waits for its actor is tried again in
    // the next frame, not in the next actor. The queue keeps the order of
    // the sequence, so an event that waits holds the ones behind it.
    if (frame != last_event_frame_) {
        last_event_frame_ = frame;
        ProcessPendingEvents();
    }

    const X86Context saved = CurrentContext();
    TestGuestBullet();
    CurrentContext() = saved;
}

// Whether the straight line from one place to another is free of the static
// geometry of the level.
//
// The query is the engine's own raycast, the same one the validation of a
// shot uses: the start and the end of the ray go in the scratch, the engine
// fills the fraction of the way where it hit, and the body stops there.
//
// The margin keeps the body off the surface: the ray stops a little before
// the wall, so the body does not end up inside it.
bool World::ResolveMove(const float* from, const float* to, float* resolved) const {
    if (!from || !to || !resolved) return false;
    resolved[0] = to[0];
    resolved[1] = to[1];
    resolved[2] = to[2];

    const float dx = to[0] - from[0];
    const float dy = to[1] - from[1];
    const float dz = to[2] - from[2];
    const float range = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (range < 0.01f) return true;

    const uint32_t scratch = Scratch();
    float start[4] = {from[0], from[1], from[2], 1.0f};
    float end[4] = {to[0], to[1], to[2], 1.0f};
    // the end goes a little past the place asked for, so that the ray does
    // not stop on the surface the body is leaving
    for (int i = 0; i < 3; ++i) end[i] += (end[i] - start[i]) / range * 0.05f;
    std::memcpy(HostPtr(scratch + 0xC0), start, 16);
    std::memcpy(HostPtr(scratch + 0xD0), end, 16);
    std::memset(HostPtr(scratch + 0x80), 0, 0x40);
    auto& ctx = CurrentContext();
    ctx.eax = scratch + 0xC0;
    ctx.ecx = scratch + 0xD0;
    // the mask 3 is the static geometry and the solid objects of the world
    CallGuest(ctx, 0x001DAFF0, {R32(layout::kWorld), 3, 0, 1, scratch + 0x80});
    const float fraction = G<float>(scratch + 0xA0);
    if (!(ctx.eax & 0xFF)) return true;
    if (fraction >= 1.0f) return true;

    // the body stops where the wall is, a little before it
    const float stop = fraction > 0.02f ? fraction - 0.02f : 0.0f;
    for (int i = 0; i < 3; ++i) resolved[i] = start[i] + (end[i] - start[i]) * stop;
    return false;
}

// The pose of the partner.
//
// The partner is a kinematic participant: it is not an actor of the engine,
// it does not collide, the manager of the actors does not know it and the
// script of the level does not see it. The host owns its pose, integrates
// the intent of the guest into it and publishes it; the body of the guest
// follows the pose and nothing else.

// The time of the frame, in seconds.
//
// The world is a timer and its own dt is the time of the frame; the game
// keeps the time it was made for as a fallback, and the game runs at 30
// frames a second. The body of the partner takes its time from the same
// place (src/game/coop_body.cpp).
float FrameSeconds() {
    const uint32_t world = R32(layout::kWorld);
    if (world) {
        const float dt = G<float>(world + layout::kTimerDt);
        if (dt > 0.0f && dt < 1.0f) return dt;
    }
    const float fallback = G<float>(layout::kGameFrameTime);
    return (fallback > 0.0f && fallback < 1.0f) ? fallback : (1.0f / 30.0f);
}

// The partner is gone: the round changed or the input stopped coming.
void World::ResetPartner() {
    std::lock_guard<std::mutex> lock(partner_mutex_);
    partner_ = PartnerPose();
    partner_heading_ = Heading();
    partner_placed_ = false;
    published_partner_ = PartnerPose();
    have_published_partner_ = false;
    last_pose_frame_ = 0xFFFFFFFFu;
    have_published_host_ = false;
    last_host_pose_frame_ = 0xFFFFFFFFu;
}

// The partner is placed where the host's own player is.
//
// The two players of a co-op start the level together, and the world of the
// host is the world the partner lives in, so the partner starts at the feet
// of the host's player. The heading of the world is the front of that
// player and its yaw, so the direction of the partner is a direction of the
// engine and not a guess.
//
// The offsets are the engine's own: the position of the player at
// player+0xA0, the front at player+0xF0, the yaw at player+0x508 and the
// pitch at player+0x50C. The yaw and the pitch are the ones the controller
// of the player takes (generated/game/x86_recomp.46.cpp:15183-15190).
void World::PlacePartner() {
    const uint32_t world = R32(layout::kWorld);
    if (!world) return;
    const uint32_t player = world + layout::kWorldPlayer;
    partner_.position[0] = G<float>(player + 0xA0);
    partner_.position[1] = G<float>(player + 0xA4);
    partner_.position[2] = G<float>(player + 0xA8);
    partner_.yaw = G<float>(player + 0x508);
    partner_.pitch = G<float>(player + 0x50C);
    partner_heading_.forward[0] = G<float>(player + 0xF0);
    partner_heading_.forward[1] = 0.0f;
    partner_heading_.forward[2] = G<float>(player + 0xF8);
    partner_heading_.yaw = partner_.yaw;
    partner_placed_ = true;
}

// The look of the guest turns the pose.
//
// The delta of the mouse is a delta: it is applied once, here, when the
// input arrives, and not again in the frames that follow. The engine
// multiplies the delta by the zoom of the aim and the host does not know
// the zoom of the partner, so the scale of one is used.
void World::ApplyPartnerLook(const net::coop::PlayerInput& input) {
    const Intent intent = IntentOf(input.state);
    std::lock_guard<std::mutex> lock(partner_mutex_);
    if (!partner_placed_) PlacePartner();
    ApplyLook(&partner_, intent.look_x, intent.look_y);
}

// The movement of the partner in one frame, and the pose goes to the guest.
//
// The stick is a state and not a delta: it is applied every frame, while
// the guest holds it. The pose is published in every frame in which it
// changed and at least every kPoseKeepAliveFrames frames, so a pose that
// was lost is replaced and a guest that joins late gets one.
void CountGuestStep(GuestStep result, const float reported[3], const float held[3]);

void World::UpdatePartnerPose(uint32_t frame, float dt) {
    // Actor hooks can run on multiple engine workers. Keep presentation
    // sample history together even if adjacent simulation frames overlap.
    static std::mutex sample_mutex;
    std::lock_guard<std::mutex> sample_lock(sample_mutex);
    // The guest runs the native protagonist controller, including collision,
    // stairs and camera sensitivity. Integrating its stick a second time on
    // the host produces a different trajectory. Accept its native feet for
    // the partner presentation and publish that same pose to both peers.
    net::PlayerSample sample;
    const net::PlayerSample* remote =
        net::NetworkManager::Get().GetPlayerState(1, &sample) && sample.has_state ? &sample : nullptr;
    if (remote) {
        static uint32_t sample_epoch = 0;
        static bool have_sample = false;
        static float previous[3]{};
        static float elapsed = 0.0f;
        static float measured_speed = 0.0f;
        static GuestStepState step;
        const uint32_t epoch = Adapter::Get().Session().GetStartEpoch();
        if (sample_epoch != epoch) {
            sample_epoch = epoch;
            have_sample = false;
            elapsed = measured_speed = 0.0f;
            step = GuestStepState{};
        }
        elapsed += std::max(0.0f, dt);
        // The guest reports zeros until its level is there: the feet of a
        // protagonist are never exactly at the origin, so that is no place
        // yet, and the partner waits for the first real one.
        if (remote->state.pos[0] == 0.0f && remote->state.pos[1] == 0.0f && remote->state.pos[2] == 0.0f) return;
        // The host checks the place the guest reports and holds the last
        // good one when it does not fit (D1, CheckGuestStep).
        const GuestStep checked = CheckGuestStep(&step, remote->state.pos, dt);
        CountGuestStep(checked, remote->state.pos, step.position);
        PartnerPose pose;
        for (int i = 0; i < 3; ++i) pose.position[i] = step.position[i];
        // PlayerState uses radians and positive-up pitch; PlayerPose uses
        // the native controller's degrees and positive-down pitch.
        pose.yaw = WrapYaw(remote->state.yaw / kDegreesToRadians);
        pose.pitch = -remote->state.pitch / kDegreesToRadians;
        pose.flags = remote->state.flags;
        if (have_sample) {
            const float dx = pose.position[0] - previous[0];
            const float dz = pose.position[2] - previous[2];
            const float distance = std::sqrt(dx * dx + dz * dz);
            if (distance > 0.0001f) {
                measured_speed = distance > 6.0f ? 0.0f :
                    std::min(20.0f, distance / std::clamp(elapsed, 1.0f / 120.0f, 0.1f));
                elapsed = 0.0f;
            }
        }
        // Render and engine ticks do not run in lockstep: the sampled
        // moving flag can briefly clear between two native simulation ticks.
        // Derive locomotion from feet, holding through ordinary packet gaps.
        if (elapsed > 0.12f) measured_speed = 0.0f;
        if (measured_speed > 0.08f) pose.flags |= kPoseMoving;
        else pose.flags &= ~kPoseMoving;
        for (int i = 0; i < 3; ++i) previous[i] = pose.position[i];
        have_sample = true;
        pose.speed = measured_speed;
        {
            std::lock_guard<std::mutex> lock(partner_mutex_);
            partner_ = pose;
            partner_placed_ = true;
        }
        PublishPartnerPose(frame, pose);
        return;
    }

    // Until the guest reports its feet there is no partner: the host does
    // not invent a place for it (D1).
}

// The pose that went out, for a capture to see.
//
// The log says whose pose it is: 0 is the host itself and 1 is the guest.
// The guest receives the pose of the host and the body it shows follows it,
// so a capture that shows the two sides agreeing on the pose of the host
// shows that the authority crossed.
void LogPublishedPose(uint32_t frame, uint32_t player_id, const PartnerPose& pose) {
    if (!TraceCoopInput()) return;
    char flags[16];
    std::snprintf(flags, sizeof(flags), "0x%X", pose.flags);
    const std::string position = LogNumber(pose.position[0]) + "," + LogNumber(pose.position[1]) + "," +
                                 LogNumber(pose.position[2]);
    LOGI("%s", game::coop::FormatLog("pose", {{"player", std::to_string(player_id)},
                                              {"frame", std::to_string(frame)},
                                              {"pos", position},
                                              {"yaw", LogNumber(pose.yaw)},
                                              {"pitch", LogNumber(pose.pitch)},
                                              {"speed", LogNumber(pose.speed)},
                                              {"flags", flags}})
                       .c_str());
}

// The pose of the host itself, as the guest sees it.
//
// The host is the authority of its own player: the guest does not say where
// the host is, it follows the pose that the host publishes. The position
// is the feet of the player and the angles are the ones of the controller
// - the degrees, the left positive, the down positive - the same
// convention the pose of the partner uses.
//
// The speed is measured from the position of the player, the same way the
// layer of the network measures it for the state it sends: the speed of the
// engine is at `actor+0x2D8` and the local player is not an actor of the
// manager, so there is nothing to read there.
void World::UpdateHostPose(uint32_t frame, float dt) {
    if (net::NetworkManager::Get().IsDedicated()) return; // Ghost host: never broadcast pose!
    const uint32_t world = R32(layout::kWorld);
    if (!world) return;
    const uint32_t player = world + layout::kWorldPlayer;

    PartnerPose pose;
    pose.position[0] = G<float>(player + 0xA0);
    pose.position[1] = G<float>(player + 0xA4);
    pose.position[2] = G<float>(player + 0xA8);
    pose.yaw = G<float>(player + 0x508);
    pose.pitch = G<float>(player + 0x50C);
    pose.yaw = WrapYaw(pose.yaw);

    {
        std::lock_guard<std::mutex> lock(partner_mutex_);
        const float dx = pose.position[0] - host_last_position_[0];
        const float dz = pose.position[2] - host_last_position_[2];
        const float moved = std::sqrt(dx * dx + dz * dz);
        host_last_position_[0] = pose.position[0];
        host_last_position_[2] = pose.position[2];
        // the first sample has nothing to compare itself with
        pose.speed = (host_have_speed_ && dt > 0.0f) ? moved / dt : 0.0f;
        host_have_speed_ = true;
        // The flags of the local player: aiming, firing, crouching. The
        // body of the partner on the guest shows the player, and a player
        // that is aiming or firing has to look like it.
        pose.flags = game::MultiplayerManager::Get().LocalFlags();
        if (pose.speed > kWalkThreshold) pose.flags |= kPoseMoving;
        host_pose_ = pose;
        // The pose goes out when it changed, and at least every
        // kPoseKeepAliveFrames frames, like the pose of the partner: a host
        // that stands still does not need thirty datagrams a second.
        const bool changed = !have_published_host_ || published_host_.position[0] != pose.position[0] ||
                             published_host_.position[1] != pose.position[1] ||
                             published_host_.position[2] != pose.position[2] || published_host_.yaw != pose.yaw ||
                             published_host_.pitch != pose.pitch || published_host_.speed != pose.speed ||
                             published_host_.flags != pose.flags;
        const bool due = have_published_host_ && frame - last_host_pose_frame_ >= kPoseKeepAliveFrames;
        if (!changed && !due) return;
        published_host_ = pose;
        have_published_host_ = true;
        last_host_pose_frame_ = frame;
    }

    // The pose of the host goes out with the id of the host, so the guest
    // knows whose it is: the body it shows is the body of the host.
    net::coop::PlayerPose outgoing;
    outgoing.state.player_id = 0;
    outgoing.state.host_frame = frame;
    for (int i = 0; i < 3; i++) outgoing.state.position[i] = pose.position[i];
    outgoing.state.yaw = pose.yaw;
    outgoing.state.pitch = pose.pitch;
    outgoing.state.speed = pose.speed;
    outgoing.state.flags = pose.flags;
    Adapter::Get().Session().PublishPlayerPose(outgoing);
    LogPublishedPose(frame, 0, pose);
}

// The pose goes to the guest.
//
// The pose is a state and not an event: the newest one wins, a lost one is
// replaced by the next one, and nothing is kept for later. Publishing it in
// every frame would be 30 datagrams a second for a body that follows the
// newest pose anyway; it is published in the frames in which it changed and
// once every kPoseKeepAliveFrames frames, which is half a second.
void World::PublishPartnerPose(uint32_t frame, const PartnerPose& pose) {
    {
        // The comparison and the update are under the lock: the round may
        // change in another thread, and it resets what was published.
        std::lock_guard<std::mutex> lock(partner_mutex_);
        const bool changed =
            !have_published_partner_ || published_partner_.position[0] != pose.position[0] ||
            published_partner_.position[1] != pose.position[1] ||
            published_partner_.position[2] != pose.position[2] ||
            published_partner_.yaw != pose.yaw || published_partner_.pitch != pose.pitch ||
            published_partner_.speed != pose.speed || published_partner_.flags != pose.flags;
        const bool due = have_published_partner_ && frame - last_pose_frame_ >= kPoseKeepAliveFrames;
        if (!changed && !due) return;
        published_partner_ = pose;
        have_published_partner_ = true;
        last_pose_frame_ = frame;
    }

    // The pose of the partner is not sent: the guest owns its own position
    // and only reads the pose of the host (Body::Partner reads player 0).
    // What the host validated (CheckGuestStep) is the host's body of the
    // partner; the session still carries a pose of player 1, for a guest
    // that will follow the host's correction of its own place.
    LogPublishedPose(frame, 1, pose);
}

// The host: drain guest intent on the engine thread, once per simulation
// frame. The network callback only enqueues data; this is the boundary where
// it becomes safe for a future remote-pawn controller to consume it.
void World::BeforeActorTick(uint32_t actor) {
    (void)actor;
    const net::coop::Phase phase = Adapter::Get().Session().GetPhase();
    if (phase != net::coop::Phase::InMission) {
        {
            std::lock_guard<std::mutex> lock(remote_player_mutex_);
            remote_player_ = {};
        }
        last_remote_input_frame_.store(0xFFFFFFFFu, std::memory_order_release);
        remote_input_last_seen_frame_.store(0, std::memory_order_release);
        have_remote_input_sample_.store(false, std::memory_order_release);
        ResetPartner();
        return;
    }

    const uint32_t frame = R32(layout::coop::kFrameCount);
    if (TraceLocalPlayerState() && ShouldTracePlayerFrame(frame)) {
        LogLocalPlayerState(frame, phase, Adapter::Get().Session().GetStartEpoch(), GetRole());
    }

    if (!IsHost()) {
        {
            std::lock_guard<std::mutex> lock(remote_player_mutex_);
            remote_player_ = {};
        }
        last_remote_input_frame_.store(0xFFFFFFFFu, std::memory_order_release);
        remote_input_last_seen_frame_.store(0, std::memory_order_release);
        have_remote_input_sample_.store(false, std::memory_order_release);
        ResetPartner();
        return;
    }

    // Several actor ticks may reach this hook in parallel. Only one may drain
    // the session mailbox for a given engine frame.
    uint32_t observed_frame = last_remote_input_frame_.load(std::memory_order_acquire);
    for (;;) {
        if (observed_frame == frame) return;
        if (last_remote_input_frame_.compare_exchange_weak(observed_frame, frame, std::memory_order_acq_rel,
                                                           std::memory_order_acquire)) break;
    }
    if (!IsHost() || Adapter::Get().Session().GetPhase() != net::coop::Phase::InMission) {
        std::lock_guard<std::mutex> lock(remote_player_mutex_);
        remote_player_ = {};
        remote_input_last_seen_frame_.store(0, std::memory_order_release);
        have_remote_input_sample_.store(false, std::memory_order_release);
        ResetPartner();
        return;
    }

    const std::vector<net::coop::PlayerInput> inputs = Adapter::Get().Session().TakeRemoteInputs();
    if (!inputs.empty()) {
        const net::coop::PlayerInput input = inputs.back();
        if (!IsHost() || Adapter::Get().Session().GetPhase() != net::coop::Phase::InMission) {
            std::lock_guard<std::mutex> lock(remote_player_mutex_);
            remote_player_ = {};
            remote_input_last_seen_frame_.store(0, std::memory_order_release);
            have_remote_input_sample_.store(false, std::memory_order_release);
            ResetPartner();
            return;
        }
        remote_input_last_seen_frame_.store(frame, std::memory_order_release);
        have_remote_input_sample_.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(remote_player_mutex_);
            remote_player_.has_recent_input = true;
            remote_player_.player_id = 1;  // the transport/session admits one remote guest today
            remote_player_.epoch = input.state.start_epoch;
            remote_player_.host_frame = frame;
            remote_player_.last_input = input;
        }
        Adapter::Get().Session().ConfirmRemoteInput(1, input, frame);
        // The look of the guest is a delta: it is applied once, here, when
        // the input arrives, and not again in the frames that follow.
        ApplyPartnerLook(input);
        if (TraceCoopInput() && input.state.input_seq % 30 == 1) {
            LOGI("coop: input_stage epoch=%u input_seq=%u client_tick=%u frame=%u move=%d,%d look=%d,%d held=0x%X pressed=0x%X",
                 input.state.start_epoch, input.state.input_seq, input.state.client_tick, frame,
                 input.state.move_x, input.state.move_y, input.state.look_x,
                 input.state.look_y, input.state.held_buttons, input.state.pressed_buttons);
        }
    } else if (have_remote_input_sample_.load(std::memory_order_acquire) &&
               frame - remote_input_last_seen_frame_.load(std::memory_order_acquire) > kRemoteInputTimeoutFrames) {
        {
            std::lock_guard<std::mutex> lock(remote_player_mutex_);
            remote_player_ = {};
        }
        remote_input_last_seen_frame_.store(0, std::memory_order_release);
        have_remote_input_sample_.store(false, std::memory_order_release);
        // The input stopped: the partner is gone with it.
        ResetPartner();
        return;
    }

    // The stick of the guest is a state: the movement of the partner is
    // applied every frame, while the guest holds it, and the pose goes to
    // the guest.
    UpdatePartnerPose(frame, FrameSeconds());
    // The pose of the host goes out every frame it changes: the body that
    // the guest shows is the body of the host, and it follows that.
    UpdateHostPose(frame, FrameSeconds());
}

// The test harness: the host picks the living actor that is nearest to the
// player and kills it, through the engine's own damage routine. The damage
// is then published like any other damage, and the guest replays it, so the
// death chain runs on both sides.
bool World::ArmTestKill() {
    if (!IsHost()) return false;
    // The copy the engine's own thread left: the thread that draws does not
    // read the engine's memory.
    const std::vector<ActorCopy> actors = CopyActors();
    uint32_t best = 0;
    uint32_t best_generation = 0xFFFFFFFF;
    uint32_t best_key_a = 0;
    uint32_t best_key_b = 0;
    for (const ActorCopy& entry : actors) {
        // A dead actor is not a target.
        if (entry.state.flags & net::coop::kActorDead) continue;
        // An actor with a life: a prop has a life field full of rubbish.
        const float life = entry.state.health;
        if (!(life > 0.0f) || life > 1000.0f) continue;
        // And an actor the engine gave an identity: the pair at actor+0x08
        // and actor+0x0C is the key it matches objects with, and an actor
        // without one is not a script object.
        if (entry.state.native_a == 0 && entry.state.native_b == 0) continue;
        // The oldest activation: the two copies of the level bring their
        // actors in at their own pace, and the first ones are the ones
        // both have.
        const uint32_t generation = entry.state.generation;
        if (best == 0 || generation < best_generation) {
            best = entry.actor;
            best_generation = generation;
            best_key_a = entry.state.native_a;
            best_key_b = entry.state.native_b;
        }
    }
    // The level spawns its actors while it comes up, so there may be none
    // yet. The caller asks again later.
    if (!best) return false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        test_kill_actor_ = best;
        test_kill_key_a_ = best_key_a;
        test_kill_key_b_ = best_key_b;
        test_kill_generation_ = best_generation;
    }
    LOGI("%s", FormatLog("test", {{"what", "kill"},
                                   {"reason", "armed"},
                                   {"actor", std::to_string(best)},
                                   {"key_a", std::to_string(test_kill_key_a_)},
                                   {"key_b", std::to_string(test_kill_key_b_)},
                                   {"generation", std::to_string(test_kill_generation_)}})
                       .c_str());
    return true;
}

// Opt-in runtime probe: cast an actual native ray from the guest's eye,
// then run the real weapon's native impact dispatcher. This tests collision,
// hit-zone/armour damage, host validation and native death replication. It
// does not simulate input, spend ammunition or prove trigger/muzzle behaviour.
void World::TestGuestBullet() {
    static const bool enabled=[] { const char* v=dev::Env("BLACK_COOP_TEST_GUEST_BULLET");return v&&v[0]=='1'; }();
    if (!enabled || Adapter::Get().Session().GetPhase()!=net::coop::Phase::InMission) return;
    static auto last=std::chrono::steady_clock::now();
    static unsigned fired=0;
    const auto now=std::chrono::steady_clock::now();
    if (now-last<std::chrono::milliseconds(1000) || fired>=20) return;
    last=now;
    const uint32_t w=R32(layout::kWorld); if(!w) return;
    const uint32_t player=w+layout::kWorldPlayer;
    const uint32_t weapon=R32(player+0x29C); if(!weapon) return;
    const uint32_t shot=R32(weapon+0xF4); if(!shot || R32(shot+4)!=weapon) return;
    const uint32_t data=R32(shot+0xC); if(!data) return;
    const float max_range=G<float>(data+0x14);
    const uint32_t scratch=Scratch();
    float start[4]={G<float>(player+0x100),G<float>(player+0x104),G<float>(player+0x108),1};
    std::vector<uint32_t> actors;EnumerateActors(&actors);
    for(uint32_t actor:actors) {
        if(R32(actor+layout::coop::kActorState)!=kActorAlive || !R32(actor+layout::coop::kActorController))continue;
        float end[4]={G<float>(actor+0xA0),G<float>(actor+0xA4)+1.3f,G<float>(actor+0xA8),1};
        float direction[4]={end[0]-start[0],end[1]-start[1],end[2]-start[2],0};
        float range=std::sqrt(direction[0]*direction[0]+direction[1]*direction[1]+direction[2]*direction[2]);
        if(range<0.1f || range>=max_range)continue;
        for(int i=0;i<3;++i) {direction[i]/=range;end[i]+=direction[i]*0.3f;}
        std::memcpy(HostPtr(scratch+0xC0),start,16);std::memcpy(HostPtr(scratch+0xD0),end,16);
        std::memset(HostPtr(scratch+0x80),0,0x40);
        auto& ctx=CurrentContext();ctx.eax=scratch+0xC0;ctx.ecx=scratch+0xD0;
        CallGuest(ctx,0x001DAFF0,{w,7,Body::Get().Actor(),1,scratch+0x80});
        if(!(ctx.eax&0xFF) || R32(scratch+0xA4)!=actor)continue;
        std::memcpy(HostPtr(scratch+kScratchHit),direction,16);
        ctx.eax=shot;ctx.esi=scratch+0x80;
        CallGuest(ctx,0x001D89E0,{scratch+kScratchHit,Bits(max_range-range),0,0,1,0});
        ++fired;
        LOGI("coop: test what=guest_bullet shot=%u target=%08X range=%f",fired,actor,range);
        return;
    }
    LOGI("coop: test what=guest_bullet reason=no_visible_target");
}

void World::SubmitLocalHit(const DamageCall& call, const float origin[3]) {
    if (!IsGuest()) return;
    // The test of the shot already asked for this soldier: the native impact
    // is the same bullet, in the same call or after its flight.
    if (call.native_a == claim_key_a_ && call.native_b == claim_key_b_ &&
        call.generation == claim_generation_ &&
        std::chrono::steady_clock::now() - claim_time_ < std::chrono::milliseconds(500)) {
        return;
    }
    SendHitIntent(call, origin, "native");
}

void World::SendHitIntent(const DamageCall& call, const float origin[3], const char* source) {
    if (!IsGuest() || !call.native_a || (call.type != 1 && call.type != 4)) return;
    net::coop::Event request;
    auto& s = request.state;
    s.event_type = uint8_t(net::coop::EventType::HitIntent);
    s.native_a = call.native_a; s.native_b = call.native_b;
    s.generation = call.generation; s.object_type = uint16_t(call.actor_type);
    s.damage_type = uint8_t(call.type); s.value = call.damage;
    s.radius = call.radius; s.flags = uint16_t(call.flag); s.hit_state = call.hit_state;
    s.extra = call.weapon_id; s.event_id = call.body_part;
    for (int i = 0; i < 3; ++i) {
        s.pos[i] = call.origin[i]; s.dir[i] = call.direction[i];
        s.activation.transform[i] = origin[i];
    }
    const bool queued = Adapter::Get().Session().SubmitCommand(request);
    if (queued) hits_sent_.fetch_add(1, std::memory_order_relaxed);
    LOGI("coop: hit_intent side=guest queued=%u source=%s key=%u/%u/%u damage=%f", queued, source,
         s.native_a, s.native_b, s.generation, s.value);
}

// The guest's test of its own shot against the soldiers it sees: the ray of
// the eye along the look of the protagonist, against a capsule around each
// living soldier of another team (0.45 units of radius, from the feet to
// 1.9 above). The nearest one is asked of the host as a hit on the torso
// (the body part 1, the one the native hits of the protagonist carry). The
// damage is not the guest's to say: the host takes it from its catalogue.
//
// It runs when the shot is fired (`sub_001DBD50`), once per shot. The walls
// are the host's to check, with its own native ray.
bool World::GuestRayHit(uint32_t player, uint32_t definition) {
    if (!IsGuest() || !player || !definition) return false;
    ++guest_shots_;
    const float eye[3] = {G<float>(player + 0x100), G<float>(player + 0x104), G<float>(player + 0x108)};
    float look[3] = {G<float>(player + 0xF0), G<float>(player + 0xF4), G<float>(player + 0xF8)};
    const float length = std::sqrt(look[0] * look[0] + look[1] * look[1] + look[2] * look[2]);
    if (!(length > 0.5f)) return false;
    for (float& v : look) v /= length;
    const float max_range = G<float>(definition + 0x14);
    if (!(max_range > 0.0f)) return false;
    // the index of the weapon in the native catalogue, which the host reads
    const uint32_t manager = R32(0x002D12D0);
    const uint32_t catalogue = manager ? R32(manager) : 0;
    const uint32_t count = catalogue ? G<uint8_t>(catalogue + 1) : 0;
    const uint32_t entries = catalogue ? R32(catalogue + 4) : 0;
    uint32_t weapon_index = count;
    for (uint32_t i = 0; i < count && entries; ++i) {
        if (R32(entries + i * 0x20 + 8) == definition) { weapon_index = i; break; }
    }
    if (weapon_index >= count) {
        LOGI("coop: guest_shot result=no_weapon definition=%08X count=%u", definition, count);
        return false;
    }
    const uint32_t team = R32(player + 0x39C);
    std::vector<uint32_t> actors;
    EnumerateActors(&actors);
    uint32_t best = 0;
    float best_t = max_range;
    float best_point[3] = {0.0f, 0.0f, 0.0f};
    // For the log of a miss: how many soldiers were in front of the shot,
    // and how far the ray passed from the nearest of them.
    uint32_t candidates = 0;
    float nearest = 1.0e9f;
    for (uint32_t actor : actors) {
        if (R32(actor + layout::coop::kActorType) != 1) continue;
        if (R32(actor + layout::coop::kActorState) != kActorAlive || !R32(actor + layout::coop::kActorController)) continue;
        if (R32(actor + 0x39C) == team) continue;
        const float health = G<float>(actor + layout::coop::kActorHealth);
        if (!(health > 0.0f) || health > 1.0e6f) continue;
        const float feet[3] = {G<float>(actor + layout::coop::kActorPosition),
                               G<float>(actor + layout::coop::kActorPosition + 4),
                               G<float>(actor + layout::coop::kActorPosition + 8)};
        // the nearest point of the ray to the axis of the soldier, across
        const float dx = feet[0] - eye[0];
        const float dz = feet[2] - eye[2];
        const float flat = look[0] * look[0] + look[2] * look[2];
        if (flat < 1.0e-6f) continue;
        const float t = (dx * look[0] + dz * look[2]) / flat;
        if (t <= 0.0f || t >= best_t) continue;
        const float point[3] = {eye[0] + look[0] * t, eye[1] + look[1] * t, eye[2] + look[2] * t};
        const float ox = point[0] - feet[0];
        const float oz = point[2] - feet[2];
        ++candidates;
        nearest = std::min(nearest, std::sqrt(ox * ox + oz * oz));
        if (ox * ox + oz * oz > 0.45f * 0.45f) continue;
        if (point[1] < feet[1] || point[1] > feet[1] + 1.9f) continue;
        best = actor;
        best_t = t;
        for (int i = 0; i < 3; ++i) best_point[i] = point[i];
    }
    if (!best) {
        ++guest_shot_misses_;
        LOGI("coop: guest_shot result=miss shots=%u misses=%u candidates=%u nearest=%.2f", guest_shots_,
             guest_shot_misses_, candidates, candidates ? nearest : -1.0f);
        return false;
    }
    DamageCall call;
    call.actor = best;
    call.native_a = R32(best + layout::coop::kActorKeyA);
    call.native_b = R32(best + layout::coop::kActorKeyB);
    call.generation = R32(best + layout::coop::kActorGeneration);
    call.actor_type = R32(best + layout::coop::kActorType);
    call.type = 4;
    call.damage = G<float>(definition + 0x18);
    call.body_part = 1;
    call.weapon_id = weapon_index;
    call.flag = 0;
    for (int i = 0; i < 3; ++i) {
        call.origin[i] = best_point[i];
        call.direction[i] = look[i];
    }
    claim_key_a_ = call.native_a;
    claim_key_b_ = call.native_b;
    claim_generation_ = call.generation;
    claim_time_ = std::chrono::steady_clock::now();
    SendHitIntent(call, eye, "shot");
    return true;
}

bool World::QueueGuestHit(const net::coop::Event& event) {
    if (!IsHost()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (guest_hits_.size() >= 128) return false;
    guest_hits_.push_back(event);
    return true;
}

void World::ProcessGuestHits() {
    std::vector<net::coop::Event> hits;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hits.swap(guest_hits_);
    }
    if (hits.empty()) return;
    // The guest's place, once for the whole batch, without the strings of
    // the list of the players.
    net::PlayerSample guest;
    const bool have_guest = net::NetworkManager::Get().GetPlayerState(1, &guest);
    for (const auto& event : hits) {
        if (event.state.event_type == uint8_t(net::coop::EventType::ObjectHitIntent)) {
            // Applied at the top of the update of the world, not here.
            if (guest_object_hits_.size() < 64) guest_object_hits_.push_back(event);
            continue;
        }
        if (event.state.event_type == uint8_t(net::coop::EventType::TriggerIntent)) {
            if (guest_triggers_.size() < 64) guest_triggers_.push_back(event);
            continue;
        }
        const auto& s = event.state;
        hits_asked_.fetch_add(1, std::memory_order_relaxed);
        auto reject = [&](const char* reason) {
            hits_refused_.fetch_add(1, std::memory_order_relaxed);
            LOGI("coop: hit_intent side=host seq=%u result=rejected reason=%s", s.event_seq, reason);
        };
        if (s.start_epoch != epoch_.load() || (s.damage_type != 1 && s.damage_type != 4) ||
            !std::isfinite(s.value) || s.value <= 0 || s.value > 1000 || !std::isfinite(s.radius) || s.radius < 0 || s.radius > 1) {
            reject("invalid_damage"); continue;
        }
        bool finite = true;
        for (int i = 0; i < 3; ++i)
            finite &= std::isfinite(s.pos[i]) && std::isfinite(s.dir[i]) && std::isfinite(s.activation.transform[i]);
        if (!finite) { reject("invalid_geometry"); continue; }
        uint32_t target = 0;
        std::vector<uint32_t> actors;
        EnumerateActors(&actors);
        for (uint32_t a : actors) {
            // The pawn has a controller of its own (stage 3, A1) and is not
            // a soldier the guest can shoot.
            if (a == Body::Get().Actor()) continue;
            if (R32(a + layout::coop::kActorKeyA) == s.native_a &&
                R32(a + layout::coop::kActorKeyB) == s.native_b &&
                R32(a + layout::coop::kActorGeneration) == s.generation &&
                uint16_t(R32(a + layout::coop::kActorType)) == s.object_type &&
                R32(a + layout::coop::kActorState) == kActorAlive && R32(a + layout::coop::kActorController)) {
                target = a; break;
            }
        }
        if (!target) { reject("no_live_target"); continue; }
        auto distance2 = [](const float* a, const float* b) {
            float sum = 0; for (int i = 0; i < 3; ++i) sum += (a[i]-b[i])*(a[i]-b[i]); return sum;
        };
        const float* origin = s.activation.transform;
        bool near_peer = false;
        if (have_guest && distance2(origin, guest.state.pos) <= 25) near_peer = true;
        if (!near_peer) { reject("origin_not_at_guest"); continue; }
        float pos[3]; for (int i = 0; i < 3; ++i) pos[i] = G<float>(target + layout::coop::kActorPosition + 4*i);
        if (distance2(pos, s.pos) > 16 || distance2(origin, s.pos) > 1000000) {
            reject("target_out_of_range"); continue;
        }
        float dot = 0, length2 = 0;
        const float range = std::sqrt(distance2(origin, s.pos));
        for (int i = 0; i < 3; ++i) { dot += (s.pos[i]-origin[i])*s.dir[i]; length2 += s.dir[i]*s.dir[i]; }
        if (range < 0.01f || length2 < 0.5f || length2 > 1.5f || dot / (range * std::sqrt(length2)) < 0.9f) {
            reject("direction_mismatch"); continue;
        }
        const uint32_t scratch = Scratch();
        float start[4] = {origin[0],origin[1],origin[2],1};
        float end[4] = {s.pos[0],s.pos[1],s.pos[2],1};
        // Exclude the target surface itself; query native static geometry
        // and solid world objects (mask 3), without player/NPC colliders.
        for (int i = 0; i < 3; ++i) end[i] += (end[i]-start[i]) / range * 0.05f;
        // The trace of the actors goes on past the point the guest said: the
        // guest's test puts the point on the axis of the soldier, and the
        // native hit boxes are around it. The first object the ray meets
        // still has to be the target.
        float through[4] = {s.pos[0], s.pos[1], s.pos[2], 1};
        for (int i = 0; i < 3; ++i) through[i] += (s.pos[i]-start[i]) / range * 1.0f;
        std::memcpy(HostPtr(scratch+0xC0),start,16);
        std::memcpy(HostPtr(scratch+0xD0),end,16);
        std::memset(HostPtr(scratch+0x80),0,0x40);
        auto& ctx = CurrentContext();
        ctx.eax = scratch+0xC0; ctx.ecx = scratch+0xD0;
        // The mask is 2: the objects of the world. The bit 1 of the native
        // ray (`sub_001DAFF0`, docs/COOP-RE.md) tests the two players' hulls
        // at `world+0x49D8`, so the host's own protagonist stopped the
        // guest's shot; and the pawn - the guest itself, the eye of the
        // shot is inside it - is the actor the ray ignores. The target is
        // not a wall either: the guest's point is on the soldier's axis, so
        // the ray meets the soldier's own box first.
        CallGuest(ctx, 0x001DAFF0, {R32(layout::kWorld), 2, Body::Get().Actor(), 1, scratch+0x80});
        const float fraction = G<float>(scratch+0xA0);
        const uint32_t blocker = R32(scratch+0xA4), blocker_actor = R32(scratch+0xB0);
        if ((ctx.eax & 0xFF) && fraction * (range+0.05f) < range-0.25f &&
            blocker != target && blocker_actor != target) {
            LOGI("coop: hit_block seq=%u target=%08X out24=%08X out30=%08X fraction=%f range=%f",
                 s.event_seq, target, blocker, blocker_actor, fraction, range);
            reject("blocked_by_world"); continue;
        }
        if (s.damage_type == 4) {
            std::memcpy(HostPtr(scratch+0xD0),through,16);
            ctx.eax=scratch+0xC0; ctx.ecx=scratch+0xD0;
            CallGuest(ctx,0x001DAFF0,{R32(layout::kWorld),7,Body::Get().Actor(),1,scratch+0x80});
            const uint32_t hit_object=R32(scratch+0xA4);
            const uint32_t hit_actor=R32(scratch+0xB0);
            LOGI("coop: hit_trace seq=%u target=%08X out24=%08X out30=%08X fraction=%f",
                 s.event_seq,target,hit_object,hit_actor,G<float>(scratch+0xA0));
            // The native impact dispatcher (1D89E0 -> 1E74B0) uses
            // out+24 as the component receiver. out+30 is auxiliary hit data.
            // The guest sees the soldiers a little late (the world goes at
            // 10 Hz), so a shot that was good on the guest's screen can pass
            // a moving soldier on the host. In favour of the one who shot:
            // when the ray of the guest passes within a unit of the axis of
            // the target where the HOST has it, the host traces again from
            // the guest's eye to the target's chest, and the native ray -
            // the world and the hit box - still decides.
            //
            // The guest sees the soldier late (the snapshots), and a soldier
            // that moves is a unit or two from where the guest shot it, so
            // the second try does not ask the guest's ray to pass near the
            // host's soldier: it asks the guest's POINT to be within 2.5
            // units of it (measured: most refusals were rays that met
            // nothing, `fraction=2`), and traces from the guest's eye to the
            // soldier where the host has it - the chest, then the waist.
            // The native ray and the hit box still decide, and give the
            // point and the part the impact needs. The mask leaves out the
            // players' hulls (bit 1, docs/COOP-RE.md).
            bool lagged = false;
            if (!(ctx.eax&0xFF) || hit_object != target) {
                const float dx = s.pos[0]-pos[0], dz = s.pos[2]-pos[2];
                if (dx*dx + dz*dz <= 2.5f*2.5f) {
                    for (const float height : {1.25f, 0.9f}) {
                        const float aim[3] = {pos[0], pos[1] + height, pos[2]};
                        float to[3];
                        for (int i = 0; i < 3; ++i) to[i] = aim[i]-origin[i];
                        const float span = std::sqrt(to[0]*to[0]+to[1]*to[1]+to[2]*to[2]);
                        if (!(span > 0.01f)) break;
                        float again[4] = {aim[0],aim[1],aim[2],1};
                        for (int i = 0; i < 3; ++i) again[i] += to[i] / span * 1.0f;
                        std::memcpy(HostPtr(scratch+0xC0),start,16);
                        std::memcpy(HostPtr(scratch+0xD0),again,16);
                        std::memset(HostPtr(scratch+0x80),0,0x40);
                        ctx.eax=scratch+0xC0; ctx.ecx=scratch+0xD0;
                        CallGuest(ctx,0x001DAFF0,{R32(layout::kWorld),6,Body::Get().Actor(),1,scratch+0x80});
                        lagged = (ctx.eax&0xFF) && R32(scratch+0xA4) == target;
                        if (lagged) break;
                    }
                }
                if (!lagged) { reject("host_trace_missed"); continue; }
            }
            // Look up this player's weapon in the host's native catalogue.
            // Shot+C points at this definition for player-owned projectiles
            // (1C2760); the host computes falloff instead of trusting damage.
            const uint32_t manager=R32(0x002D12D0);
            const uint32_t catalogue=manager?R32(manager):0;
            const uint32_t count=catalogue?G<uint8_t>(catalogue+1):0;
            const uint32_t entries=catalogue?R32(catalogue+4):0;
            if (!entries || s.extra>=count) { reject("invalid_weapon"); continue; }
            const uint32_t definition=R32(entries+s.extra*0x20+8);
            if (!definition) { reject("missing_weapon_definition"); continue; }
            const float maximum_range=G<float>(definition+0x14);
            const float base_damage=G<float>(definition+0x18);
            const float minimum=G<float>(definition+0x1C);
            if (!std::isfinite(maximum_range) || !std::isfinite(base_damage) || !std::isfinite(minimum) ||
                maximum_range<=0 || base_damage<=0 || minimum<0 || minimum>1 || range>maximum_range) {
                reject("invalid_weapon_data"); continue;
            }
            const float damage=base_damage*(minimum+(1-minimum)*std::clamp(1-range/maximum_range,0.0f,1.0f));
            float direction[4]={s.dir[0],s.dir[1],s.dir[2],0};
            std::memcpy(HostPtr(scratch+kScratchHit),direction,16);
            const float before=G<float>(target+layout::coop::kActorHealth);
            ctx.ecx=target;
            CallGuest(ctx,0x001E74B0,{scratch+0x80,scratch+kScratchHit,Bits(damage),
                      G<uint8_t>(scratch+0xAC),s.extra,R32(layout::kWorld)+layout::kWorldPlayer,s.flags});
            hits_applied_.fetch_add(1, std::memory_order_relaxed);
            LOGI("coop: hit_intent side=host seq=%u result=applied before=%f after=%f state=%u native=bullet lagged=%d",
                 s.event_seq,before,G<float>(target+layout::coop::kActorHealth),R32(target+layout::coop::kActorState),lagged?1:0);
            continue;
        }
        uint32_t impact = scratch+kScratchEvent;
        float point[4] = {s.pos[0],s.pos[1],s.pos[2],1};
        float direction[4] = {s.dir[0],s.dir[1],s.dir[2],0};
        std::memset(HostPtr(impact),0,layout::coop::kDamageEventSize);
        std::memcpy(HostPtr(impact),point,16);
        G<float>(impact+0x10)=s.value; W32(impact+0x18,1); W32(impact+0x1C,s.flags);
        std::memcpy(HostPtr(scratch+kScratchHit),direction,16);
        const uint32_t controller = R32(target+layout::coop::kActorController);
        const uint32_t saved_mode=R32(controller+0x90), saved_part=R32(controller+0xCA8);
        W32(controller+0x90,s.hit_state&0xFF); W32(controller+0xCA8,(s.hit_state>>8)&0xFF);
        const float before=G<float>(target+layout::coop::kActorHealth);
        ctx.ecx=target;
        CallGuest(ctx,layout::coop::kDamageMethod,
                  {target+layout::coop::kActorPosition,scratch+kScratchHit,Bits(s.value),impact,0,1,s.flags});
        if (R32(target+layout::coop::kActorState)==kActorAlive && R32(target+layout::coop::kActorController)==controller) {
            W32(controller+0x90,saved_mode); W32(controller+0xCA8,saved_part);
        }
        hits_applied_.fetch_add(1, std::memory_order_relaxed);
        LOGI("coop: hit_intent side=host seq=%u result=applied before=%f after=%f state=%u", s.event_seq,
             before,G<float>(target+layout::coop::kActorHealth),R32(target+layout::coop::kActorState));
    }
}

void World::PublishDamage(const DamageCall& call) {
    if (!IsHost() || !call.actor) return;
    // The life of the pawn: the partner of the guest is a body in the world
    // of the host, and the shots of the AI of the campaign reach it. The
    // life is the mod's, not the health of the actor: the health stays
    // pinned so the engine does not kill the body and the routine of the
    // death does not touch the flags of the mission.
    if (call.actor == game::coop::Body::Get().Actor()) {
        game::coop::Body::Get().ApplyDamage(call.damage);
    } else if (call.health_after <= 0.0f && call.health_before > 0.0f) {
        // The world v2: the registry lets the dead soldier linger dead.
        registry::NoteDeath(call.actor);
    }
    net::coop::Event event;
    event.state.start_epoch = epoch_.load(std::memory_order_acquire);
    event.state.event_type = static_cast<uint8_t>(net::coop::EventType::ActorDamaged);
    event.state.damage_type = static_cast<uint8_t>(call.type);
    event.state.native_a = call.native_a;
    event.state.native_b = call.native_b;
    event.state.generation = call.generation;
    event.state.object_type = static_cast<uint16_t>(call.actor_type);
    event.state.value = call.damage;
    event.state.radius = call.radius;
    for (int i = 0; i < 3; i++) {
        event.state.pos[i] = call.origin[i];
        event.state.dir[i] = call.direction[i];
    }
    event.state.flags = static_cast<uint16_t>(call.flag);
    event.state.hit_state = call.hit_state;
    event.state.activation.transform[0] = call.health_before;
    event.state.activation.transform[1] = call.health_after;
    // The host's frame of the damage: the guest takes the life of the v2
    // records only from the ones of this frame on (docs/COOP-REPLICACAO-V2.md, 4).
    event.state.extra = R32(layout::coop::kFrameCount);
    counters_.events++;
    LOGI("%s", FormatLog("event", {{"kind", "damage"},
                                   {"actor", std::to_string(call.actor)},
                                   {"damage", LogNumber(call.damage)},
                                   {"radius", LogNumber(call.radius)},
                                   {"type", std::to_string(call.type)}})
                       .c_str());
    // The publisher is called with a copy of it and with the lock let go:
    // it goes to the session and to the network, and the lock of the world
    // layer is never held while another lock is taken.
    EventPublisher publisher;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        publisher = publisher_;
    }
    if (publisher) {
        publisher(event);
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    outgoing_events_.push_back(event);
}

// An event of the world that the mission publishes.
//
// The count of the events is the same on the two sides: the host counts
// the event here, and the guest counts it when it applies it.
void World::PublishWorldEvent(const net::coop::Event& event) {
    if (!IsHost()) return;
    counters_.events++;
    // The publisher is called with the lock let go: it goes to the session
    // and to the network, and the lock of the world layer is never held
    // while another lock is taken.
    EventPublisher publisher;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        publisher = publisher_;
    }
    if (publisher) {
        publisher(event);
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    outgoing_events_.push_back(event);
}

std::vector<net::coop::Event> World::TakePendingEvents() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<net::coop::Event> events;
    events.swap(outgoing_events_);
    return events;
}

// What the host did with the places the guest reported. The refusals are
// the evidence that the check is not too tight: a normal walk refuses none.
namespace {
std::atomic<uint32_t> g_step_accepted{0};
std::atomic<uint32_t> g_step_refused{0};
std::atomic<uint32_t> g_step_resynced{0};
}  // namespace

void CountGuestStep(GuestStep result, const float reported[3], const float held[3]) {
    switch (result) {
        case GuestStep::Accepted: g_step_accepted.fetch_add(1, std::memory_order_relaxed); return;
        case GuestStep::Resynced: g_step_resynced.fetch_add(1, std::memory_order_relaxed); break;
        case GuestStep::Refused: g_step_refused.fetch_add(1, std::memory_order_relaxed); break;
    }
    // the first few of each, so a run says what was refused
    static std::atomic<uint32_t> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) >= 16) return;
    LOGI("%s", FormatLog("guest_step", {{"result", result == GuestStep::Resynced ? "resynced" : "refused"},
                                         {"reported", LogNumber(reported[0]) + "," + LogNumber(reported[1]) + "," +
                                                          LogNumber(reported[2])},
                                         {"held", LogNumber(held[0]) + "," + LogNumber(held[1]) + "," +
                                                      LogNumber(held[2])}})
                   .c_str());
}

void World::LogSummary() {
    // The guest's shots, always: the per-shot lines are not enough for a
    // played session's report.
    if (IsHost())
        LOGI("coop: guest_shots side=host asked=%u applied=%u refused=%u", hits_asked_.load(), hits_applied_.load(),
             hits_refused_.load());
    else
        LOGI("coop: guest_shots side=guest fired=%u misses=%u sent=%u", guest_shots_, guest_shot_misses_,
             hits_sent_.load());
    LOGI("%s", FormatLog("guest_steps", {{"accepted", std::to_string(g_step_accepted.load())},
                                          {"refused", std::to_string(g_step_refused.load())},
                                          {"resynced", std::to_string(g_step_resynced.load())}})
                   .c_str());
    repl::LogSummary();
    combat::LogSummary();
    LOGI("%s", FormatLog("summary", {{"epoch", std::to_string(epoch_.load(std::memory_order_acquire))},
                                      {"snapshots", std::to_string(repl::SnapshotCount())},
                                      {"events", std::to_string(counters_.events)},
                                      {"unpaired", std::to_string(counters_.unpaired)},
                                      {"divergent", std::to_string(counters_.divergent)}})
                       .c_str());
}

}  // namespace coop
}  // namespace game

// The engine's own damage routine, 0x001DF830.
//
// The host publishes the damage it applies; the guest does not publish and
// does not apply its own: the only damage that counts on the guest is the one
// the host replicated. The replay of a host event is let through, so the
// engine runs its death chain on the guest as it does on the host.
namespace {
void CaptureDamageCall(X86Context& ctx, game::coop::DamageCall* call) {
    call->actor = ctx.ecx;
    // The identity, before the call. The death clears the pair at actor+0x08
    // and actor+0x0C, so an event published after the call would carry an
    // identity of zero and the guest would find nothing.
    call->native_a = R32(ctx.ecx + layout::coop::kActorKeyA);
    call->native_b = R32(ctx.ecx + layout::coop::kActorKeyB);
    call->generation = R32(ctx.ecx + layout::coop::kActorGeneration);
    call->actor_type = R32(ctx.ecx + layout::coop::kActorType);
    uint32_t direction = R32(ctx.esp + 8);
    uint32_t event = R32(ctx.esp + 16);
    call->damage = AsFloat(R32(ctx.esp + 12));
    call->radius = AsFloat(R32(ctx.esp + 20));
    call->type = R32(ctx.esp + 24);
    call->flag = R32(ctx.esp + 28);
    if (direction) {
        for (int i = 0; i < 3; i++) call->direction[i] = G<float>(direction + i * 4);
    }
    if (event) {
        // the damage event the routine was given: its first vector is where
        // the hit landed
        for (int i = 0; i < 3; i++) {
            call->origin[i] = G<float>(event + layout::coop::kDamageEventOrigin + i * 4);
        }
    }
    // The controller's hit state. The routine reads the body part and skips
    // the damage for some of them, so the guest has to have the same one.
    const uint32_t controller = R32(call->actor + layout::coop::kActorController);
    if (controller) {
        const uint32_t mode = R32(controller + 0x90);
        const uint32_t part = R32(controller + 0xCA8);
        call->hit_state = (mode & 0xFF) | ((part & 0xFF) << 8);
    }
}
}  // namespace

namespace game::coop { uint32_t g_native_death_actor = 0; }
X86_EXTERN_FUNC(__imp__sub_001DF830);
X86_FUNC(black_sub_001DF830) {
    // A remote player's body dying the soldiers' death (mp_puppet.cpp
    // Body::NativeDeath): the cosmetic corpse is local, nothing is published.
    if (ctx.ecx && ctx.ecx == game::coop::g_native_death_actor) {
        __imp__sub_001DF830(ctx, base);
        return;
    }
    if (ctx.ecx && (game::coop::BodyManager::OwnsActor(ctx.ecx) || game::tdm::native_session::OwnsActor(ctx.ecx))) {
        ctx.esp += 32;
        return;
    }
    game::coop::World& world = game::coop::World::Get();
    if (world.IsGuest()) {
        // the guest's own damage is cut: only the damage the host replicated
        // counts. The replay of a host event is let through.
        if (g_replay_depth > 0) {
            __imp__sub_001DF830(ctx, base);
            return;
        }
        if (g_local_bullet) {
            game::coop::DamageCall call;
            CaptureDamageCall(ctx, &call);
            world.SubmitLocalHit(call, g_bullet_origin);
        }
        // the routine's "ret 0x1C": the caller pops the seven arguments
        ctx.esp += 32;
        return;
    }
    if (world.IsHost() && ctx.ecx && ctx.ecx == game::coop::Body::Get().Actor()) {
        // A generic damage of the pawn (stage 3, B): the routine is a
        // soldier's (its life, its corpse, the mission's statistics) and
        // never runs on the pawn. The damage is the guest's: it goes as a
        // PartnerHurt of kind 3, through its protagonist's own method.
        game::coop::DamageCall call;
        CaptureDamageCall(ctx, &call);
        game::coop::combat::Hurt hurt;
        hurt.kind = game::coop::combat::HurtKind::kGeneric;
        hurt.damage = call.damage;
        hurt.radius = call.radius;
        hurt.type = call.type;
        hurt.flags = call.flag;
        for (int i = 0; i < 3; ++i) {
            hurt.pos[i] = call.origin[i];
            hurt.dir[i] = call.direction[i];
        }
        game::coop::Body::Get().ApplyDamage(call.damage);
        game::coop::combat::SendHurt(hurt);
        ctx.esp += 32;  // the routine's "ret 0x1C"
        return;
    }
    if (world.IsHost() && g_silent_damage) {
        __imp__sub_001DF830(ctx, base);
        return;
    }
    if (world.IsHost()) {
        game::coop::DamageCall call;
        CaptureDamageCall(ctx, &call);
        const float before = G<float>(call.actor + layout::coop::kActorHealth);
        const uint32_t controller = R32(call.actor + layout::coop::kActorController);
        const uint32_t mode = controller ? R32(controller + 0x90) : 0;
        const uint32_t part = controller ? R32(controller + 0xCA8) : 0;
        __imp__sub_001DF830(ctx, base);
        const float after = G<float>(call.actor + layout::coop::kActorHealth);
        if (net::coop::Verbose())
            LOGI("%s", game::coop::FormatLog("damage", {{"side", "host"},
                                            {"actor", std::to_string(call.actor)},
                                            {"before", game::coop::LogNumber(before)},
                                            {"after", game::coop::LogNumber(after)},
                                            {"mode", std::to_string(mode)},
                                            {"part", std::to_string(part)}})
                                       .c_str());
        call.health_before = before;
        call.health_after = after;
        if (before != after) world.PublishDamage(call);
        return;
    }
    __imp__sub_001DF830(ctx, base);
}

// The engine's own actor tick, 0x001F08D0. The guest writes the host's
// transform right after the tick of the actor, because the tick would
// overwrite it (LAYOUT.md §6).
X86_EXTERN_FUNC(__imp__sub_001F08D0);
X86_FUNC(sub_001F08D0) {
    uint32_t actor = ctx.ecx;
    game::coop::World::Get().BeforeActorTick(actor);
    // The pawn's permanent controller (stage 3, A1-A2) is for the AI of the
    // other actors: the pawn's own native tick runs without it, and returns
    // at 0x1F09A8 -> 0x1F0DCB the way it always did (no brain, no model, no
    // delivery of the radial record, which Body::DeliverPawnRadial hands to
    // the guest).
    const uint32_t pawn = game::coop::Body::Get().AiPawn();
    if (pawn && actor == pawn && game::coop::World::Get().IsHost()) {
        const uint32_t controller = R32(actor + layout::coop::kActorController);
        W32(actor + layout::coop::kActorController, 0);
        __imp__sub_001F08D0(ctx, base);
        W32(actor + layout::coop::kActorController, controller);
        game::coop::combat::NotePawnTick();
    } else {
        __imp__sub_001F08D0(ctx, base);
    }
    game::coop::World::Get().AfterActorTick(actor);
}

// The engine's own activation, 0x001DA4F0.
//
// The host publishes the activation: the guest's level script does not
// activate the same objects at the same time, so the guest has to be told.
// The guest's own script activation is left alone - the engine's own actor
// wins over the copy the host made, and the copy is dropped.
X86_EXTERN_FUNC(__imp__sub_001DA4F0);
X86_FUNC(sub_001DA4F0) {
    game::coop::World& world = game::coop::World::Get();
    // The arguments, before the call: the routine pops them, so they are
    // gone after it.
    const uint32_t actor = R32(ctx.esp + 4);
    const uint32_t key_a = R32(ctx.esp + 0x10);
    const uint32_t key_b = R32(ctx.esp + 0x14);
    if (world.IsGuest()) {
        __imp__sub_001DA4F0(ctx, base);
        world.AfterGuestActivation(actor, key_a, key_b);
        return;
    }
    if (world.IsHost()) {
        game::coop::ActivationCall call;
        call.actor = actor;
        call.descriptor = R32(ctx.esp + 8);
        call.third = ctx.eax;
        call.key_a = key_a;
        call.key_b = key_b;
        call.arg6 = R32(ctx.esp + 0x18);
        call.arg7 = R32(ctx.esp + 0x1C);
        call.arg8 = R32(ctx.esp + 0x20);
        call.arg9 = R32(ctx.esp + 0x24);
        const uint32_t transform = R32(ctx.esp + 0xC);
        for (int i = 0; i < 4; i++) {
            call.transform[i] = transform ? G<float>(transform + i * 4) : 0.0f;
        }
        __imp__sub_001DA4F0(ctx, base);
        world.PublishActivation(call);
        return;
    }
    __imp__sub_001DA4F0(ctx, base);
}

// The native shot of a weapon, 0x001DBD50(shot): the ray of each pellet from
// the muzzle, and the impact - now, or, when it is far, queued for the flight
// of the bullet (`sub_001BAA40`) and traced again later (`sub_001E1630`).
// The impact dispatcher (`sub_001D89E0`) is only reached when the guest's
// native ray met something, and the guest's soldiers are put where the host
// says while their colliders are not (26 of 28 shots at a soldier it looked
// at hit nothing): a shot with the sky behind the soldier, or a queued
// impact traced again past a collider that moved, never asked the host. So
// the guest tests its own shot here, when it is fired, against the soldiers
// it sees, and the host checks it with its own native ray, where the
// colliders are right (docs/COOP-PLANO.md, D6).
X86_EXTERN_FUNC(__imp__sub_001DBD50);
X86_FUNC(black_sub_001DBD50) {
    auto& world = game::coop::World::Get();
    if (game::coop::pvp::Enabled()) {
        const uint32_t shot = R32(ctx.esp + 4);
        const uint32_t w = R32(layout::kWorld);
        const uint32_t player = w ? w + layout::kWorldPlayer : 0;
        const uint32_t weapon = shot ? R32(shot + 4) : 0;
        if (player && weapon && R32(weapon + 0xF0) == player) {
            const X86Context saved = ctx;
            game::coop::pvp::LocalShot(player, R32(shot + 0x0C));
            ctx = saved;
        }
    } else if (world.IsGuest()) {
        const uint32_t shot = R32(ctx.esp + 4);
        const uint32_t w = R32(layout::kWorld);
        const uint32_t player = w ? w + layout::kWorldPlayer : 0;
        const uint32_t weapon = shot ? R32(shot + 4) : 0;
        if (player && weapon && R32(weapon + 0xF0) == player) world.GuestRayHit(player, R32(shot + 0x0C));
    } else if (world.IsHost()) {
        // A soldier's shot: the guest's copy of the soldier, which does not
        // tick, plays it from the count in its ActorRec (coop_actors).
        const uint32_t shot = R32(ctx.esp + 4);
        const uint32_t weapon = shot ? R32(shot + 4) : 0;
        const uint32_t owner = weapon ? R32(weapon + 0xF0) : 0;
        const uint32_t w = R32(layout::kWorld);
        if (owner && w && owner != w + layout::kWorldPlayer && owner != game::coop::Body::Get().Actor() &&
            R32(owner) == layout::coop::kActorVtable) {
            game::coop::repl::NoteActorShot(owner);
            game::coop::combat::NoteSoldierShot(owner);
        }
    }
    __imp__sub_001DBD50(ctx, base);
}

// Native bullet impact dispatcher: eax is the shot, shot+4 the weapon,
// weapon+F0 its owner. Scope damage capture to the guest's own bullets;
// guest NPC fire must never become a guest damage request.
X86_EXTERN_FUNC(__imp__sub_001D89E0);
X86_FUNC(sub_001D89E0) {
    const bool saved = g_local_bullet;
    float saved_origin[3]; std::memcpy(saved_origin, g_bullet_origin, sizeof(saved_origin));
    const uint32_t world = R32(layout::kWorld);
    const uint32_t player = world ? world + layout::kWorldPlayer : 0;
    const uint32_t weapon = ctx.eax ? R32(ctx.eax+4) : 0;
    g_local_bullet = player && weapon && R32(weapon+0xF0)==player;
    if (g_local_bullet)
        for (int i=0;i<3;++i) g_bullet_origin[i]=G<float>(player+0x100+4*i);
    // Opt-in probe (BLACK_COOP_PROBE_IMPACT=1): the objects of the world a
    // bullet hits that are not actors - the doors and the destructibles take
    // the impact through their own vtable+0x20, as the actors do through
    // sub_001E74B0.
    if (ctx.esi) game::coop::World::Get().NoteHitObject(R32(ctx.esi + 0x24));
    if (ctx.esi && weapon && game::coop::World::Get().IsHost()) {
        const X86Context before = ctx;
        game::coop::combat::ResolvePawnBullet(ctx.eax, ctx.esi);
        ctx = before;
    }
    static const bool probe_impact = [] { const char* v = std::getenv("BLACK_COOP_PROBE_IMPACT"); return v && v[0] == '1'; }();
    if (probe_impact && ctx.esi) {
        // The surface of the hit (hit+0x28) and the two materials the
        // impact treats apart ([0x2D1990]+0x86830: +0x3A, +0x40).
        const uint32_t fx = R32(0x002D1990);
        const uint32_t materials = fx ? R32(fx + 0x86830) : 0;
        static uint32_t surface_logs = 0;
        if (surface_logs++ < 400)
            LOGI("coop: probe what=surface side=%s object=%08X type=%u material=%u special=%u/%u at=%.2f,%.2f,%.2f",
                 game::coop::World::Get().IsHost() ? "host" : "guest", R32(ctx.esi + 0x24),
                 R32(ctx.esi + 0x24) ? R32(R32(ctx.esi + 0x24) + layout::coop::kActorType) : 0, G<uint8_t>(ctx.esi + 0x28),
                 materials ? G<uint16_t>(materials + 0x3A) : 0xFFFF, materials ? G<uint16_t>(materials + 0x40) : 0xFFFF,
                 G<float>(ctx.esi), G<float>(ctx.esi + 4), G<float>(ctx.esi + 8));
    }
    if (probe_impact && ctx.esi) {
        const uint32_t object = R32(ctx.esi + 0x24);
        const uint32_t type = object ? R32(object + layout::coop::kActorType) : 0;
        if (object && type != 1 && type != 2) {
            const uint32_t vtable = R32(object);
            static std::vector<uint32_t> seen;
            static uint32_t logged = 0;
            const bool fresh = std::find(seen.begin(), seen.end(), object) == seen.end();
            if (fresh) seen.push_back(object);
            if (fresh || logged < 40) {
                ++logged;
                LOGI("coop: probe what=impact side=%s object=%08X vtable=%08X hit=%08X type=%u w4=%08X w8=%08X wC=%08X w10=%08X shooter_player=%d fresh=%d",
                     game::coop::World::Get().IsHost() ? "host" : "guest", object, vtable, vtable ? R32(vtable + 0x20) : 0, type,
                     R32(object + 4), R32(object + 8), R32(object + 0xC), R32(object + 0x10), g_local_bullet ? 1 : 0, fresh ? 1 : 0);
            }
        }
    }
    __imp__sub_001D89E0(ctx,base);
    g_local_bullet = saved;
    std::memcpy(g_bullet_origin,saved_origin,sizeof(saved_origin));
}

// Actor vtable+20 handles bullet hits directly: it does not call DF830.
// Keep the host's native armour, reaction, corpse and mission-stat path.
X86_EXTERN_FUNC(__imp__sub_001E74B0);
X86_FUNC(black_sub_001E74B0) {
    if (ctx.ecx && (game::coop::BodyManager::OwnsActor(ctx.ecx) || game::tdm::native_session::OwnsActor(ctx.ecx))) {
        ctx.esp += 32;
        return;
    }
    auto& world=game::coop::World::Get();
    if (world.GetRole()==game::coop::Role::kOffline) { __imp__sub_001E74B0(ctx,base); return; }
    const uint32_t actor=ctx.ecx;
    game::coop::DamageCall call;
    call.actor=actor;
    call.native_a=R32(actor+layout::coop::kActorKeyA);
    call.native_b=R32(actor+layout::coop::kActorKeyB);
    call.generation=R32(actor+layout::coop::kActorGeneration);
    call.actor_type=R32(actor+layout::coop::kActorType);
    call.damage=AsFloat(R32(ctx.esp+12)); call.type=4;
    call.body_part=R32(ctx.esp+16); call.weapon_id=R32(ctx.esp+20);
    call.flag=R32(ctx.esp+28);
    const uint32_t hit=R32(ctx.esp+4), direction=R32(ctx.esp+8), shooter=R32(ctx.esp+24);
    for(int i=0;i<3;++i) {
        if(hit) call.origin[i]=G<float>(hit+4*i);
        if(direction) call.direction[i]=G<float>(direction+4*i);
    }
    const uint32_t controller=R32(actor+layout::coop::kActorController);
    if(controller) call.hit_state=(R32(controller+0x90)&0xFF)|((R32(controller+0xCA8)&0xFF)<<8);
    if(world.IsGuest()) {
        const uint32_t w=R32(layout::kWorld);
        if(w && shooter==w+layout::kWorldPlayer) {
            float origin[3];for(int i=0;i<3;++i)origin[i]=G<float>(shooter+0x100+4*i);
            world.SubmitLocalHit(call,origin);
        }
        ctx.esp+=32; return;
    }
    // A soldier's bullet in the body of the partner. The body has no
    // controller outside its own animation (`Body::Animate`), and the native
    // routine reads the hit state at controller+0x90: a null read that
    // killed the host in combat. The pawn has no life of its own (D3), so
    // the hit is only counted, as the generic damage routine does with it.
    if(actor && actor==game::coop::Body::Get().Actor()) {
        game::coop::Body::Get().ApplyDamage(call.damage);
        // The guest's life is its protagonist's (stage 3, B): the bullet goes
        // to the guest as a PartnerHurt of kind 1.
        game::coop::combat::Hurt hurt;
        hurt.kind=game::coop::combat::HurtKind::kBullet;
        hurt.damage=call.damage;
        hurt.part=call.body_part; hurt.weapon=call.weapon_id; hurt.flags=call.flag;
        for(int i=0;i<3;++i) { hurt.pos[i]=call.origin[i]; hurt.dir[i]=call.direction[i]; }
        if(shooter && mem::IsCommitted(shooter)) {
            hurt.shooter_a=R32(shooter+layout::coop::kActorKeyA);
            hurt.shooter_b=R32(shooter+layout::coop::kActorKeyB);
            hurt.shooter_generation=R32(shooter+layout::coop::kActorGeneration);
            hurt.shooter_type=uint16_t(R32(shooter+layout::coop::kActorType));
            for(int i=0;i<3;++i) hurt.shooter_pos[i]=G<float>(shooter+layout::coop::kActorPosition+4*i);
        }
        game::coop::combat::SendHurt(hurt);
        ctx.esp+=32; return;
    }
    call.health_before=G<float>(actor+layout::coop::kActorHealth);
    __imp__sub_001E74B0(ctx,base);
    call.health_after=G<float>(actor+layout::coop::kActorHealth);
    if(call.health_before!=call.health_after) {
        // The guest replays the effective loss through the generic native
        // damage/death routine, after the host applied armour and hit zones.
        call.damage=call.health_before-call.health_after;
        call.type=1;call.flag=0;
        // Generic damage must not reapply the controller's armour skip.
        call.hit_state=0;
        world.PublishDamage(call);
        LOGI("coop: damage side=host native=bullet before=%f after=%f key=%u/%u/%u",
             call.health_before,call.health_after,call.native_a,call.native_b,call.generation);
    }
}

// Optional read-only probe of the engine's complete script-spawn path. It is
// disabled unless explicitly requested and logs postconditions only; never
// use this trace as permission to allocate a second actor before capacity,
// physics and teardown have been verified.
X86_EXTERN_FUNC(__imp__sub_001DF440);
X86_FUNC(black_sub_001DF440) {
    if (!TraceNativeActorSpawns()) {
        __imp__sub_001DF440(ctx, base);
        return;
    }

    const uint32_t raw_eax = ctx.eax;
    const uint32_t raw_stack4 = R32(ctx.esp + 4);
    const uint32_t raw_stack8 = R32(ctx.esp + 8);
    const uint32_t manager_before = R32(layout::coop::kActorManager);
    const uint32_t live_before = manager_before ? R32(manager_before + layout::coop::kActorCount) : 0;
    __imp__sub_001DF440(ctx, base);
    LogNativeActorSpawn(ctx.eax, raw_eax, raw_stack4, raw_stack8, manager_before, live_before);
}

// Pair the spawn probe with an opt-in observation of the native actor release.
// It records list membership/counts around the original call without reading
// actor fields or changing pool state.
X86_EXTERN_FUNC(__imp__sub_001DA1A0);
X86_FUNC(black_sub_001DA1A0) {
    if (!TraceNativeActorSpawns()) {
        __imp__sub_001DA1A0(ctx, base);
        return;
    }

    // sub_001DA1A0 is called with manager pushed after actor, so at entry
    // [esp+4] is the manager and [esp+8] is the actor. Its body loads EBP
    // from [entry_esp+8] and operates on that actor.
    const uint32_t manager = R32(ctx.esp + 4);
    const uint32_t actor = R32(ctx.esp + 8);
    const uint32_t current_manager = R32(layout::coop::kActorManager);
    const bool was_live = manager == current_manager && IsActorInLiveList(manager, actor);
    // who released it, and which object of the level it was
    const uint32_t caller = R32(ctx.esp);
    const uint32_t key_a = actor ? R32(actor + layout::coop::kActorKeyA) : 0;
    const uint32_t generation = actor ? R32(actor + layout::coop::kActorGeneration) : 0;
    const float height = actor ? G<float>(actor + 0xA4) : 0.0f;
    const uint32_t live_before = manager == current_manager && manager
                                     ? R32(manager + layout::coop::kActorCount)
                                     : 0;
    __imp__sub_001DA1A0(ctx, base);
    const uint32_t live_after = manager == current_manager && manager
                                    ? R32(manager + layout::coop::kActorCount)
                                    : 0;
    const bool still_live = manager == current_manager && IsActorInLiveList(manager, actor);
    LOGI("coop: release-trace actor=0x%08X manager=0x%08X current_manager=0x%08X "
         "was_live=%u still_live=%u live=%u->%u caller=%08X key_a=%u generation=%u y=%.2f",
         actor, manager, current_manager, was_live ? 1u : 0u, still_live ? 1u : 0u,
         live_before, live_after, caller, key_a, generation, height);
}

// The level script's own requests of a soldier (docs/COOP-PLANO.md, D7).
// The three are the only callers of the spawner dispatcher `sub_001B2BC0`,
// which goes through `sub_001AF880` (a controller of the AI, the record of
// the spawn) and `sub_001DF440` (the slot, the activation, the collider), and
// then sets up the soldier for its spawner (route, group, weapon):
//  - sub_001B3030(ESI = a spawn point), plain `ret`: the actor goes in
//    point+0x24 and AL says whether one came;
//  - sub_001B3130(group), `ret 4`: up to four actors, in group+0x74, each
//    taking the key of its place in the group;
//  - sub_001EB150(list, template), `ret 8`: the point of the list with that
//    template; EAX is the actor.
// Measured: every soldier of Veblensk is born through one of them (24 calls
// for 24 activations), and the objects are at the same address with the
// same contents in both processes.
//
// The host publishes each request that gave soldiers. The guest holds back
// its own script's requests - the engine's own "no room" answer, which the
// script already copes with - and makes the host's, on the same object.
namespace {
using net::coop::ScriptSpawnKind;
using net::coop::ScriptSpawnState;

void ReadSpawnActor(uint32_t actor, uint32_t slot, ScriptSpawnState* spawn) {
    if (!actor || spawn->count >= 4) return;
    // The host's NetId of the soldier (0 until the round's scan is done).
    spawn->netid[spawn->count] = game::coop::World::Get().IsHost() ? game::coop::registry::RegisterActor(actor) : 0;
    auto& out = spawn->actors[spawn->count++];
    out.native_a = R32(actor + layout::coop::kActorKeyA);
    out.native_b = R32(actor + layout::coop::kActorKeyB);
    out.generation = R32(actor + layout::coop::kActorGeneration);
    out.slot = slot;
}

void SpawnFingerprint(ScriptSpawnKind kind, uint32_t object, uint32_t out[2]) {
    out[0] = out[1] = 0;
    if (!object) return;
    switch (kind) {
    case ScriptSpawnKind::kPoint: out[0] = R32(object + 0x18); out[1] = R32(object + 0x1C); break;
    case ScriptSpawnKind::kGroup: out[0] = R32(object + 0x50); out[1] = G<uint8_t>(object + 0x54); break;
    case ScriptSpawnKind::kTemplate: out[0] = R32(object + 100); break;
    }
}

const char* SpawnKindName(uint8_t kind) {
    switch (ScriptSpawnKind(kind)) {
    case ScriptSpawnKind::kPoint: return "point";
    case ScriptSpawnKind::kGroup: return "group";
    case ScriptSpawnKind::kTemplate: return "template";
    }
    return "?";
}
}  // namespace

namespace game {
namespace coop {

void World::PublishScriptSpawn(ScriptSpawnState spawn) {
    if (!IsHost() || !spawn.count) return;
    net::coop::Event event;
    event.state.start_epoch = epoch_.load(std::memory_order_acquire);
    event.state.event_type = static_cast<uint8_t>(net::coop::EventType::ScriptSpawn);
    event.state.native_a = spawn.actors[0].native_a;
    event.state.native_b = spawn.actors[0].native_b;
    event.state.generation = spawn.actors[0].generation;
    std::memcpy(event.state.text, &spawn, sizeof(spawn));
    for (uint32_t i = 0; i < spawn.count; ++i) {
        LOGI("coop: spawn side=host fn=%s obj=%08X fp=%08X/%08X key=%u/%u/%u slot=%u", SpawnKindName(spawn.kind),
             spawn.object, spawn.fingerprint[0], spawn.fingerprint[1], spawn.actors[i].native_a,
             spawn.actors[i].native_b, spawn.actors[i].generation, spawn.actors[i].slot);
    }
    PublishWorldEvent(event);
}

bool World::HoldGuestSpawn(const char* fn, uint32_t object) {
    if (!IsGuest() || spawn_replay_ || actors::Spawning()) return false;
    // The first few, and then one in a hundred: the script asks every tick
    // its spawner is waiting.
    if (held_spawns_++ % 100 < 3 || held_spawns_ <= 8)
        LOGI("coop: spawn side=guest result=held fn=%s obj=%08X held=%u", fn, object, held_spawns_);
    return true;
}

uint32_t World::R32Frame() { return R32(layout::coop::kFrameCount); }

ReplayResult World::ReplaySpawn(const net::coop::Event& event, uint32_t waits) {
    if (pvp::Enabled()) return ReplayResult::kSkipped;
    ScriptSpawnState spawn;
    std::memcpy(&spawn, event.state.text, sizeof(spawn));
    const ScriptSpawnKind kind = ScriptSpawnKind(spawn.kind);
    const uint32_t object = spawn.object;
    auto refuse = [&](const char* reason) {
        counters_.divergent++;
        LOGI("coop: spawn side=guest result=refused reason=%s fn=%s obj=%08X key=%u/%u/%u", reason,
             SpawnKindName(spawn.kind), object, event.state.native_a, event.state.native_b, event.state.generation);
        return ReplayResult::kSkipped;
    };
    if (!object || !spawn.count || spawn.count > 4 || !mem::IsCommitted(object)) return refuse("object");
    uint32_t fingerprint[2];
    SpawnFingerprint(kind, object, fingerprint);
    if (fingerprint[0] != spawn.fingerprint[0]) return refuse("fingerprint");
    if (fingerprint[1] != spawn.fingerprint[1]) {
        // The group's wave is the host's to say: the guest's script did not
        // advance it the same way, because its requests were held back.
        if (kind != ScriptSpawnKind::kGroup) return refuse("fingerprint");
        LOGI("coop: spawn side=guest what=wave obj=%08X guest=%u host=%u", object, fingerprint[1], spawn.fingerprint[1]);
        G<uint8_t>(object + 0x54) = uint8_t(spawn.fingerprint[1]);
    }

    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    uint32_t before[4] = {};
    if (kind == ScriptSpawnKind::kGroup)
        for (int i = 0; i < 4; ++i) before[i] = R32(object + 0x74 + i * 4);
    uint32_t result = 0;
    spawn_replay_ = true;
    switch (kind) {
    case ScriptSpawnKind::kPoint: ctx.esi = object; result = CallGuest(ctx, 0x001B3030, {}); break;
    case ScriptSpawnKind::kGroup: CallGuest(ctx, 0x001B3130, {object}); break;
    case ScriptSpawnKind::kTemplate: result = CallGuest(ctx, 0x001EB150, {object, spawn.arg}); break;
    default: break;
    }
    spawn_replay_ = false;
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
        // No room in the pool of actors yet (a death of the guest's world
        // frees it a frame later): the request waits at the head.
        if (waits == 0 || waits % 60 == 0)
            LOGI("coop: spawn side=guest result=waiting fn=%s obj=%08X waits=%u", SpawnKindName(spawn.kind), object, waits);
        return ReplayResult::kNoActor;
    }
    // Each actor takes the host's generation. The activation already took it
    // from the host's word (AfterGuestActivation); this is the same number,
    // and it covers the key the group writes after the activation.
    uint32_t matched = 0;
    for (uint32_t b = 0; b < count; ++b) {
        const uint32_t a = R32(born[b] + layout::coop::kActorKeyA), k = R32(born[b] + layout::coop::kActorKeyB);
        bool found = false;
        for (uint32_t h = 0; h < spawn.count; ++h) {
            if (spawn.actors[h].native_a != a || spawn.actors[h].native_b != k) continue;
            W32(born[b] + layout::coop::kActorGeneration, spawn.actors[h].generation);
            found = true;
            matched++;
            LOGI("coop: spawn side=guest result=born fn=%s obj=%08X actor=%08X key=%u/%u/%u", SpawnKindName(spawn.kind),
                 object, born[b], a, k, spawn.actors[h].generation);
            break;
        }
        if (!found) {
            counters_.divergent++;
            LOGI("coop: spawn side=guest result=other fn=%s obj=%08X actor=%08X key=%u/%u", SpawnKindName(spawn.kind),
                 object, born[b], a, k);
        }
    }
    if (count != spawn.count) {
        LOGI("coop: spawn side=guest result=count fn=%s obj=%08X host=%u guest=%u", SpawnKindName(spawn.kind), object,
             spawn.count, count);
    }
    return matched ? ReplayResult::kApplied : ReplayResult::kSkipped;
}

void World::ProcessPendingSpawns() {
    if (!IsGuest()) return;
    if (born_frame_ == R32Frame()) return;
    while (true) {
        PendingEvent item;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (pending_events_.empty()) return;
            item = pending_events_.front();
            const uint8_t type = item.event.state.event_type;
            // The damage is the actor tick's (ProcessPendingEvents): this
            // takes the head only while it is a birth.
            if (type != uint8_t(net::coop::EventType::ScriptSpawn) &&
                type != uint8_t(net::coop::EventType::Destruction) &&
                type != uint8_t(net::coop::EventType::ScriptSignal) &&
                type != uint8_t(net::coop::EventType::ActorActivated))
                return;
            if (type == uint8_t(net::coop::EventType::Destruction) &&
                !object_replay_frames_.CanApply(item.event.state.generation, R32Frame()))
                return;  // let the native object tick finish the previous host frame
            pending_events_.erase(pending_events_.begin());
        }
        if (item.event.state.event_type == uint8_t(net::coop::EventType::ActorActivated)) {
            ApplyActivation(item.event);
            continue;
        }
        if (item.event.state.event_type == uint8_t(net::coop::EventType::Destruction)) {
            ReplayObjectDamage(item.event);
            object_replay_frames_.Applied(item.event.state.generation, R32Frame());
            continue;
        }
        if (item.event.state.event_type == uint8_t(net::coop::EventType::ScriptSignal)) {
            ReplaySignal(item.event);
            continue;
        }
        const ReplayResult result = ReplaySpawn(item.event, item.waits);
        if (result == ReplayResult::kNoActor && item.waits < kMaxActorWaits) {
            item.waits++;
            std::lock_guard<std::mutex> lock(mutex_);
            pending_events_.insert(pending_events_.begin(), item);
            return;
        }
        if (result == ReplayResult::kNoActor) {
            counters_.divergent++;
            LOGI("coop: spawn side=guest result=dropped key=%u/%u/%u", item.event.state.native_a,
                 item.event.state.native_b, item.event.state.generation);
        }
        if (result == ReplayResult::kApplied) {
            // A birth ends the frame: the soldier has its first tick before
            // anything else of the queue happens.
            born_frame_ = R32Frame();
            return;
        }
    }
}

}  // namespace coop
}  // namespace game

// The hooks: the host publishes, the guest holds its own and lets the replay
// through.
X86_EXTERN_FUNC(__imp__sub_001B3030);
X86_FUNC(sub_001B3030) {
    auto& world = game::coop::World::Get();
    const uint32_t point = ctx.esi;
    if (game::tdm::native_session::BlockCampaignSpawn() || game::coop::pvp::BlockCampaignSpawn("point", point) || world.HoldGuestSpawn("point", point)) {
        ctx.eax &= 0xFFFFFF00u;  // AL = 0: nothing was born
        ctx.esp += 4;
        return;
    }
    ScriptSpawnState spawn{};
    spawn.kind = uint8_t(ScriptSpawnKind::kPoint);
    spawn.object = point;
    SpawnFingerprint(ScriptSpawnKind::kPoint, point, spawn.fingerprint);
    __imp__sub_001B3030(ctx, base);
    if (world.IsHost() && (ctx.eax & 0xFF) && point) {
        ReadSpawnActor(R32(point + 0x24), 0, &spawn);
        world.PublishScriptSpawn(spawn);
    }
}

X86_EXTERN_FUNC(__imp__sub_001B3130);
X86_FUNC(sub_001B3130) {
    auto& world = game::coop::World::Get();
    const uint32_t group = R32(ctx.esp + 4);
    if (game::tdm::native_session::BlockCampaignSpawn() || game::coop::pvp::BlockCampaignSpawn("group", group) || world.HoldGuestSpawn("group", group)) {
        ctx.esp += 8;  // the return and the argument: `ret 4`
        return;
    }
    ScriptSpawnState spawn{};
    spawn.kind = uint8_t(ScriptSpawnKind::kGroup);
    spawn.object = group;
    SpawnFingerprint(ScriptSpawnKind::kGroup, group, spawn.fingerprint);
    uint32_t before[4] = {};
    for (int i = 0; i < 4 && group; ++i) before[i] = R32(group + 0x74 + i * 4);
    __imp__sub_001B3130(ctx, base);
    if (!world.IsHost() || !group) return;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t now = R32(group + 0x74 + i * 4);
        if (now && now != before[i]) ReadSpawnActor(now, i, &spawn);
    }
    world.PublishScriptSpawn(spawn);
}

X86_EXTERN_FUNC(__imp__sub_001EB150);
X86_FUNC(sub_001EB150) {
    auto& world = game::coop::World::Get();
    const uint32_t list = R32(ctx.esp + 4), templ = R32(ctx.esp + 8);
    if (game::tdm::native_session::BlockCampaignSpawn() || game::coop::pvp::BlockCampaignSpawn("template", list) || world.HoldGuestSpawn("template", list)) {
        ctx.eax = 0;
        ctx.esp += 12;  // the return and the two arguments: `ret 8`
        return;
    }
    ScriptSpawnState spawn{};
    spawn.kind = uint8_t(ScriptSpawnKind::kTemplate);
    spawn.object = list;
    spawn.arg = templ;
    SpawnFingerprint(ScriptSpawnKind::kTemplate, list, spawn.fingerprint);
    __imp__sub_001EB150(ctx, base);
    if (world.IsHost() && ctx.eax) {
        ReadSpawnActor(ctx.eax, 0, &spawn);
        world.PublishScriptSpawn(spawn);
    }
}

// The update of the world: the engine's spawners run inside it. The guest
// makes the host's requests at the top of it, before any list is walked.
// Opt-in probe (BLACK_COOP_PROBE_POOL=1): where the world's pieces come from
// and where its objects go. sub_001E4690 takes an object of the pool of
// pieces (world+0x5AFC/0x5B04); sub_001E90B0 throws debris at a point. Each
// world update, an object with a key that left the list is logged.
namespace {
const char* PoolSide() { return game::coop::World::Get().IsHost() ? "host" : "guest"; }
bool ProbePool() {
    static const bool enabled = [] { const char* v = std::getenv("BLACK_COOP_PROBE_POOL"); return v && v[0] == '1'; }();
    return enabled;
}
std::string CodeWords(uint32_t esp) {
    std::string out;
    uint32_t n = 0;
    for (uint32_t i = 0; i < 96 && n < 8; ++i) {
        const uint32_t v = R32(esp + i * 4);
        if (v < 0x00011000 || v > 0x00260000) continue;
        char b[12];
        std::snprintf(b, sizeof b, " %08X", v);
        out += b;
        ++n;
    }
    return out;
}
void TrackKeyedObjects() {
    if (!ProbePool()) return;
    const uint32_t w = R32(layout::kWorld);
    if (!w) return;
    static std::vector<std::pair<uint32_t, uint64_t>> last;
    std::vector<std::pair<uint32_t, uint64_t>> now;
    uint32_t count = 0;
    for (uint32_t o = R32(w + 0x5CB4); o && count < 4096; o = R32(o + 0xB0), ++count) {
        if (!mem::IsCommitted(o)) return;
        const uint32_t type = R32(o + 0xC4);
        if (type == 1 || type == 2) continue;
        now.emplace_back(o, (uint64_t(R32(o + 8)) << 32) | R32(o + 0xC));
    }
    for (const auto& [o, key] : last)
        if (std::find(now.begin(), now.end(), std::make_pair(o, key)) == now.end())
            LOGI("coop: probe what=object_left side=%s object=%08X key=%08X/%08X frame=%u", PoolSide(), o,
                 uint32_t(key >> 32), uint32_t(key), R32(layout::coop::kFrameCount));
    for (const auto& [o, key] : now)
        if (!last.empty() && std::find(last.begin(), last.end(), std::make_pair(o, key)) == last.end())
            LOGI("coop: probe what=object_joined side=%s object=%08X type=%u key=%08X/%08X frame=%u", PoolSide(), o,
                 R32(o + 0xC4), uint32_t(key >> 32), uint32_t(key), R32(layout::coop::kFrameCount));
    last.swap(now);
}
}  // namespace

X86_EXTERN_FUNC(__imp__sub_001E4690);
X86_FUNC(sub_001E4690) {
    if (!ProbePool()) { __imp__sub_001E4690(ctx, base); return; }
    const uint32_t esp = ctx.esp, pool = ctx.eax;
    const std::string chain = CodeWords(esp);
    __imp__sub_001E4690(ctx, base);
    LOGI("coop: probe what=pool_take side=%s pool=%08X piece=%08X frame=%u chain=%s", PoolSide(), pool, ctx.eax,
         R32(layout::coop::kFrameCount), chain.c_str());
}

X86_EXTERN_FUNC(__imp__sub_001E90B0);
X86_FUNC(sub_001E90B0) {
    if (ProbePool()) {
        const uint32_t at = R32(ctx.esp + 4), what = R32(ctx.esp + 16);
        LOGI("coop: probe what=debris side=%s at=%.2f,%.2f,%.2f what=%08X/%08X frame=%u chain=%s", PoolSide(),
             at ? G<float>(at) : 0.0f, at ? G<float>(at + 4) : 0.0f, at ? G<float>(at + 8) : 0.0f,
             what ? R32(what) : 0, what ? R32(what + 4) : 0, R32(layout::coop::kFrameCount), CodeWords(ctx.esp).c_str());
    }
    __imp__sub_001E90B0(ctx, base);
}

X86_EXTERN_FUNC(__imp__sub_001F1080);
X86_FUNC(black_sub_001F1080) {
    if (game::tdm::native_session::Enabled()) {
        __imp__sub_001F1080(ctx, base);
        const X86Context saved = ctx;
        game::tdm::native_session::ObserveWorld();
        ctx = saved;
        return;
    }
    if (game::coop::Adapter::Get().IsEnabled() &&
        (game::coop::Adapter::Get().IsReloading() || !game::coop::Adapter::Get().LevelLoaded())) {
        __imp__sub_001F1080(ctx, base);
        return;
    }
    game::coop::jump::Frame(G<float>(layout::kGameFrameTime));
    // The host's PartnerHurt, on the guest's protagonist (stage 3, B).
    game::coop::combat::GuestFrame();
    game::coop::combat::HostFrame();
    game::coop::World::Get().EngineFrame();
    TrackKeyedObjects();
    game::coop::World::Get().ProcessPendingSpawns();
    game::coop::World::Get().ProcessGuestObjectHits();
    game::coop::World::Get().TestBreak();
    // The dump comes before the frozen scope: inside it the objects of the
    // guest point at the copies of their vtables.
    game::coop::DumpWorld(R32(layout::coop::kFrameCount));
    // The items: the guest's requests on the host; on the client the host's
    // grants, before the taken bits of the world v2 (spec 5).
    game::coop::pickups::Frame();
    // The world v2 on the guest: what came, bound, at the time it draws -
    // the objects' poses, the destructibles, the items.
    game::coop::repl::GuestFrame();
    // The client's actors: the host's spawns and the host's state.
    game::coop::actors::Frame();
    // On the guest the simulation of the world is off (docs/COOP-CLIENTE.md).
    game::coop::client::WorldUpdate update;
    // Opt-in probe (BLACK_COOP_PROBE_DRIFT=1, the guest): an actor the update
    // of the world moved after the world v2 put it where the host has it.
    static const bool drift_probe = [] { const char* v = std::getenv("BLACK_COOP_PROBE_DRIFT"); return v && v[0] == '1'; }();
    std::vector<std::pair<uint32_t, std::array<float, 3>>> before_update;
    if (drift_probe && game::coop::World::Get().IsGuest()) {
        std::vector<uint32_t> list;
        game::coop::World::Get().EnumerateActors(&list);
        for (uint32_t a : list)
            before_update.push_back({a, {G<float>(a + 0xA0), G<float>(a + 0xA4), G<float>(a + 0xA8)}});
    }
    __imp__sub_001F1080(ctx, base);
    if (drift_probe && !before_update.empty()) {
        static uint32_t frames = 0, moved = 0, logged = 0;
        ++frames;
        for (const auto& [a, p] : before_update) {
            const float dx = G<float>(a + 0xA0) - p[0], dz = G<float>(a + 0xA8) - p[2];
            if (dx * dx + dz * dz > 1.0e-6f) {
                ++moved;
                if (logged++ < 40)
                    LOGI("coop: probe what=drift actor=%08X before=%.3f,%.3f after=%.3f,%.3f frame=%u", a, p[0], p[2],
                         G<float>(a + 0xA0), G<float>(a + 0xA8), R32(layout::coop::kFrameCount));
            }
        }
        if (frames % 300 == 0) LOGI("coop: probe what=drift_summary frames=%u moved=%u", frames, moved);
    }
    // The world v2 on the host: the registry and the writer.
    const X86Context after = ctx;
    game::coop::pvp::Frame();
    game::coop::repl::HostFrame();
    game::coop::pvp::AuditFrame();
    ctx = after;
}

// The landing of an actor, 0x001DF630 (ESI = the actor): a ray down, and a
// soldier that lands faster than the limit takes a life of zero and dies
// (`sub_00205B20`, which nothing else calls). The speed comes from how far
// the actor moved since the last frame (`sub_001DFD90`). On the guest the
// snapshot of the host puts the soldier where the host has it, and the jump
// is a fall: measured, the soldiers the guest had from the host died in the
// first seconds with no damage of the host. On the guest the death of a
// soldier is the host's: the fall is let through only in the replay of a
// damage, and the life the landing took is given back.
namespace {
thread_local uint32_t g_landing_actor = 0;
thread_local float g_landing_health = 0.0f;
}  // namespace

X86_EXTERN_FUNC(__imp__sub_001DF630);
X86_FUNC(sub_001DF630) {
    if (!game::coop::World::Get().IsGuest()) {
        __imp__sub_001DF630(ctx, base);
        return;
    }
    const uint32_t saved_actor = g_landing_actor;
    const float saved_health = g_landing_health;
    g_landing_actor = ctx.esi;
    g_landing_health = ctx.esi ? G<float>(ctx.esi + layout::coop::kActorHealth) : 0.0f;
    __imp__sub_001DF630(ctx, base);
    g_landing_actor = saved_actor;
    g_landing_health = saved_health;
}

X86_EXTERN_FUNC(__imp__sub_00205B20);
X86_FUNC(sub_00205B20) {
    if (game::coop::World::Get().IsGuest() && g_replay_depth == 0 && g_landing_actor) {
        G<float>(g_landing_actor + layout::coop::kActorHealth) = g_landing_health;
        static uint32_t held = 0;
        if (held++ < 8 || held % 50 == 0)
            LOGI("coop: fall side=guest result=held actor=%08X key=%u/%u/%u health=%.1f held=%u", g_landing_actor,
                 R32(g_landing_actor + layout::coop::kActorKeyA), R32(g_landing_actor + layout::coop::kActorKeyB),
                 R32(g_landing_actor + layout::coop::kActorGeneration), g_landing_health, held);
        ctx.esp += 8;  // the return and the speed: `ret 4`
        return;
    }
    __imp__sub_00205B20(ctx, base);
}

// The damage of an object of the level (docs/COOP-PLANO.md, D8).
// The bullet reaches it through the impact dispatcher and the object's own
// vtable+0x20 (sub_001E8F20 for the type 3, sub_001E5710 for the type 4); the
// explosions come through other callers. All of them end here:
//  - sub_001E8C50(damage), ESI = an object of one life (type 3), `ret 4`:
//    the life at +0x1A0, the stage at +0x1A4;
//  - sub_001E5070(part, damage, flag), EAX = an object of parts (type 4),
//    `ret 0xC`: the parts at +0x1A0, 12 bytes each - the life and the stage.
// The breaks are the thresholds of the life, so the same damage gives the
// same break. The objects are at the same address with the same key in both
// processes (measured). The host publishes each damage that changed a life;
// the guest holds its own back (its own bullet's becomes a request) and makes
// the host's calls again. BLACK_COOP_PROBE_IMPACT=1 logs every call.
namespace {
const char* SideName() {
    auto& world = game::coop::World::Get();
    return world.IsHost() ? "host" : world.IsGuest() ? "guest" : "offline";
}
bool ProbeObjects() {
    static const bool enabled = [] { const char* v = std::getenv("BLACK_COOP_PROBE_IMPACT"); return v && v[0] == '1'; }();
    return enabled && game::coop::World::Get().GetRole() != game::coop::Role::kOffline;
}
// The life of an object of one life, or of one part of an object of parts.
uint32_t ObjectLifeAddress(uint8_t kind, uint32_t object, uint32_t part) {
    if (!object) return 0;
    if (kind == 3) return object + 0x1A0;
    const uint32_t parts = R32(object + 0x1A0);
    return parts ? parts + part * 0xC : 0;
}
// Which object an event is about. An object of the level has its key and
// sits at the same address on both sides. An object the level makes while it
// loads (the cars) has no key (0/0) and usually the same address, but not
// always (measured: in a played session one address held another thing on
// the guest, with no table of stages, and reading through it took the guest
// down): it is the same object when it has the same class and is where the
// other side has it.
void StampObject(uint32_t object, net::coop::EventState* s) {
    s->native_a = R32(object + 8);
    s->native_b = R32(object + 0xC);
    // The class through the frozen update of the client (coop_client).
    s->activation.arg6 = game::coop::client::OriginalVtable(object);
    for (int i = 0; i < 3; ++i) s->activation.transform[i] = G<float>(object + 0xA0 + i * 4);
}
bool SameObject(uint32_t object, uint8_t kind, const net::coop::EventState& s) {
    if (!object || !mem::IsCommitted(object) || R32(object + layout::coop::kActorType) != kind) return false;
    if (R32(object + 8) != s.native_a || R32(object + 0xC) != s.native_b) return false;
    if (s.native_a || s.native_b) return true;
    if (R32(object) != s.activation.arg6) return false;
    float d2 = 0.0f;
    for (int i = 0; i < 3; ++i) {
        const float d = G<float>(object + 0xA0 + i * 4) - s.activation.transform[i];
        d2 += d * d;
    }
    return d2 <= 4.0f;
}

// Heap objects (notably cars) have no script key, and their address can
// differ between processes. Resolve against the live world list instead of
// dereferencing the host's allocation. An ambiguous match is never used.
uint32_t ResolveObject(uint8_t kind, const net::coop::EventState& s) {
    if (SameObject(s.extra, kind, s)) return s.extra;
    const uint32_t world = R32(layout::kWorld);
    if (!world) return 0;
    uint32_t match = 0;
    uint32_t count = 0;
    for (uint32_t object = R32(world + 0x5CB4); object && count < 4096; ++count) {
        if (!mem::IsCommitted(object)) return 0;
        if (SameObject(object, kind, s)) {
            if (match) return 0;
            match = object;
        }
        const uint32_t next = R32(object + 0xB0);
        if (next == object) return 0;
        object = next;
    }
    return count < 4096 ? match : 0;
}

// The stage of the object, or of the part: -1 is none (the last one broke).
int32_t ObjectStage(uint8_t kind, uint32_t object, uint32_t part) {
    if (!object) return -1;
    if (kind == 3) return int32_t(R32(object + 0x1A4));
    const uint32_t life = ObjectLifeAddress(kind, object, part);
    return life ? int32_t(R32(life + 4)) : -1;
}

int32_t ResolveObjectPart(uint8_t kind, uint32_t object, const net::coop::EventState& s, bool host_hit = false) {
    if (kind == 3) return 0;
    const uint32_t count = G<uint8_t>(object + 0x1F5);
    if (s.activation.arg8 != 1) return s.event_id < count ? int32_t(s.event_id) : -1;
    const int32_t stage = int32_t(s.activation.arg7);
    if (stage < 0) return -1;
    if (s.event_id < count && ObjectStage(kind, object, s.event_id) == stage) return int32_t(s.event_id);
    int32_t match = -1;
    bool ambiguous = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (ObjectStage(kind, object, i) != stage) continue;
        if (match >= 0) { ambiguous = true; break; }  // never guess between two pieces
        match = int32_t(i);
    }
    if (match >= 0 && !ambiguous) return match;
    // A guest's bullet on the host: the guest saw an older stage of that part
    // when it fired. The host's own state decides the damage, so the hit
    // lands on the part at that index as it is here (ObjectCanTakeDamage still
    // refuses a part already gone). Refusing it dropped most guest hits on
    // cars and lamps (part_identity). A replayed host event never guesses.
    if (host_hit && s.event_id < count && ObjectStage(kind, object, s.event_id) >= 0) return int32_t(s.event_id);
    return -1;
}
// What the impacts of the engine check before they damage (sub_001E8F20,
// sub_001E5710, sub_001E5070): the object is not done (+0x13E), it has a
// stage, and the part is in range and not taken (+0x1A8, 6 bytes a part).
bool ObjectCanTakeDamage(uint8_t kind, uint32_t object, uint32_t part) {
    if (!object || G<uint8_t>(object + 0x13E)) return false;
    if (ObjectStage(kind, object, part) < 0) return false;
    // The table of the stages: an object that has none (measured: one did,
    // in a played session) is not one the impact damages, and reading
    // through its null took the guest down.
    const uint32_t stages = R32(object + 0x118);
    if (!stages || !mem::IsCommitted(stages) || !R32(stages + 0x48)) return false;
    if (kind == 4) {
        if (part >= G<uint8_t>(object + 0x1F5)) return false;
        const uint32_t taken = R32(object + 0x1A8);
        if (!taken || G<uint8_t>(taken + part * 6)) return false;
    }
    return true;
}
}  // namespace

// The impact of a bullet on an object of one life (vtable+0x20 of the class
// 0028ECA8; ECX = the object, seven words on the stack, the strength at
// [esp+0xC]: the damage is the strength times 0.04). On the client, the
// guest's own bullet on an object whose life is gone does not reach the
// damage routine, but it is the hit that lets the object go: it becomes a
// request too.
namespace {
constexpr uint32_t kShatterImpact = 0x001E8D80;  // thiscall, 7 arguments, `ret 0x1C`
struct ObjectImpact {
    uint32_t object = 0;
    float point[3] = {0.0f, 0.0f, 0.0f};
    float dir[3] = {0.0f, 0.0f, 0.0f};
    uint32_t kind = 0;
};
thread_local ObjectImpact g_object_impact;
}  // namespace

X86_EXTERN_FUNC(__imp__sub_001E8F20);
X86_FUNC(sub_001E8F20) {
    auto& world = game::coop::World::Get();
    const uint32_t object = ctx.ecx;
    const ObjectImpact saved_impact = g_object_impact;
    const uint32_t hit = R32(ctx.esp + 4);
    if (object && hit) {
        g_object_impact.object = object;
        for (int i = 0; i < 3; ++i) {
            g_object_impact.point[i] = G<float>(hit + i * 4);
            g_object_impact.dir[i] = -G<float>(hit + 0x10 + i * 4);
        }
        g_object_impact.kind = 1;
    }
    if (world.IsGuest() && g_local_bullet && game::coop::client::Enabled() && object &&
        !(G<float>(object + 0x1A0) > 0.0f)) {
        const X86Context saved = ctx;
        world.AskObjectImpact(object, AsFloat(R32(ctx.esp + 0xC)) * G<float>(0x00289B14));
        ctx = saved;
    }
    __imp__sub_001E8F20(ctx, base);
    g_object_impact = saved_impact;
}

// The area damage of a breakable (vtable 0x28ECA8 +0x2C, sub_001E8D80: the
// glass, the boards, the doors - a blast, where a bullet is +0x20,
// sub_001E8F20): after the damage it shatters the object (sub_001D3F80, with
// the origin and the direction of the blast), plays the break
// (sub_0014CEF0) and lets it go with a push. The host's
// Destruction carries the point and the direction (PublishObjectDamage), and
// the guest replays the whole impact, not only its damage
// (ReplayObjectDamage).
namespace {
bool ShattersOnImpact(uint32_t object) {
    if (!object) return false;
    const uint32_t vtable = game::coop::World::Get().IsGuest() ? game::coop::client::OriginalVtable(object) : R32(object);
    return vtable && R32(vtable + 0x2C) == kShatterImpact;
}
}  // namespace

X86_EXTERN_FUNC(__imp__sub_001E8D80);
X86_FUNC(sub_001E8D80) {
    const ObjectImpact saved_impact = g_object_impact;
    const uint32_t dir = R32(ctx.esp + 8), point = R32(ctx.esp + 0x10);
    g_object_impact.object = ctx.ecx;
    for (int i = 0; i < 3; ++i) {
        g_object_impact.point[i] = point ? G<float>(point + i * 4) : 0.0f;
        g_object_impact.dir[i] = dir ? G<float>(dir + i * 4) : 0.0f;
    }
    g_object_impact.kind = R32(ctx.esp + 0x1C);
    __imp__sub_001E8D80(ctx, base);
    g_object_impact = saved_impact;
}

X86_EXTERN_FUNC(__imp__sub_001E8C50);
X86_FUNC(sub_001E8C50) {
    auto& world = game::coop::World::Get();
    const uint32_t object = ctx.esi, caller = R32(ctx.esp);
    const float damage = AsFloat(R32(ctx.esp + 4));
    if (world.HoldGuestObjectDamage(3, object, 0, damage, 0, g_local_bullet)) {
        ctx.esp += 8;  // the return and the damage: `ret 4`
        return;
    }
    const float before = G<float>(object + 0x1A0);
    const uint32_t stage = R32(object + 0x1A4);
    __imp__sub_001E8C50(ctx, base);
    const float after = G<float>(object + 0x1A0);
    if (ProbeObjects())
        LOGI("coop: probe what=object_damage side=%s kind=3 object=%08X key=%08X/%08X damage=%.2f life=%.2f->%.2f stage=%d->%d pending=%u caller=%08X",
             SideName(), object, R32(object + 8), R32(object + 0xC), damage, before, after, int(stage),
             int(R32(object + 0x1A4)), G<uint8_t>(object + 0x1BF), caller);
    if (after != before || R32(object + 0x1A4) != stage)
        world.PublishObjectDamage(3, object, 0, damage, 0, before, int32_t(stage));
}

X86_EXTERN_FUNC(__imp__sub_001E5070);
X86_FUNC(sub_001E5070) {
    auto& world = game::coop::World::Get();
    const uint32_t object = ctx.eax, caller = R32(ctx.esp);
    const uint32_t part = R32(ctx.esp + 4);
    const float damage = AsFloat(R32(ctx.esp + 8));
    const uint32_t flag = R32(ctx.esp + 12) & 0xFF;
    if (world.HoldGuestObjectDamage(4, object, part, damage, flag, g_local_bullet)) {
        ctx.esp += 16;  // the return and the three arguments: `ret 0xC`
        return;
    }
    const uint32_t entry = ObjectLifeAddress(4, object, part);
    const float before = entry ? G<float>(entry) : 0.0f;
    const int32_t stage = entry ? int32_t(R32(entry + 4)) : -1;
    __imp__sub_001E5070(ctx, base);
    const float after = entry ? G<float>(entry) : 0.0f;
    if (ProbeObjects())
        LOGI("coop: probe what=object_damage side=%s kind=4 object=%08X key=%08X/%08X part=%u damage=%.2f life=%.2f->%.2f stage=%d->%d flag=%u caller=%08X",
             SideName(), object, R32(object + 8), R32(object + 0xC), part, damage, before, after, stage,
             entry ? int32_t(R32(entry + 4)) : -1, flag, caller);
    // A stage can replace a one-HP part with another one-HP part and
    // activate other pieces (e.g. a car's windows). Life alone would hide
    // that transition and later damage would target a still-broken part.
    if (entry && (after != before || int32_t(R32(entry + 4)) != stage))
        world.PublishObjectDamage(4, object, part, damage, flag, before, stage);
}

namespace game {
namespace coop {

void World::PublishObjectDamage(uint8_t kind, uint32_t object, uint32_t part, float damage, uint32_t flag, float before,
                                int32_t stage_before) {
    if (!IsHost()) return;
    net::coop::Event event;
    auto& s = event.state;
    s.start_epoch = epoch_.load(std::memory_order_acquire);
    s.event_type = uint8_t(net::coop::EventType::Destruction);
    StampObject(object, &s);
    s.extra = object;
    s.object_type = kind;
    s.event_id = part;
    s.value = damage;
    s.hit_state = flag;
    s.radius = before;
    // No actor generation in an object event: this is the host frame whose
    // deferred native work must run before a later frame's damage.
    s.generation = R32Frame();
    s.activation.arg7 = uint32_t(stage_before);
    s.activation.arg8 = 1;  // the event includes a stage identity
    const uint32_t life = ObjectLifeAddress(kind, object, part);
    // The state after the call (the world v2, S5): a guest already there -
    // the state of the replication got there first - takes the event as done.
    s.activation.descriptor_offset = 1;  // the post-state is in third and arg9
    s.activation.third = Bits(life ? G<float>(life) : 0.0f);
    s.activation.arg9 = uint32_t(ObjectStage(kind, object, part));
    // Inside the impact of a shattering object: where and how it was hit.
    if (kind == 3 && g_object_impact.object == object) {
        s.activation.arg6 = 1;  // the impact is in pos, dir and flags
        for (int i = 0; i < 3; ++i) {
            s.pos[i] = g_object_impact.point[i];
            s.dir[i] = g_object_impact.dir[i];
        }
        s.flags = uint16_t(g_object_impact.kind);
    }
    if (net::coop::Verbose())
        LOGI("coop: object side=host kind=%u object=%08X key=%08X/%08X part=%u damage=%.2f life=%.2f->%.2f", kind,
             object, s.native_a, s.native_b, part, damage, before, life ? G<float>(life) : 0.0f);
    PublishWorldEvent(event);
}

bool World::HoldGuestObjectDamage(uint8_t kind, uint32_t object, uint32_t part, float damage, uint32_t flag,
                                  bool local_bullet) {
    if (!IsGuest() || object_replay_) return false;
    const uint32_t life = ObjectLifeAddress(kind, object, part);
    if (local_bullet && object && life && G<float>(life) > 0.0f) {
        // The guest's own bullet: the host is asked, and the break comes back.
        net::coop::Event request;
        auto& s = request.state;
        s.event_type = uint8_t(net::coop::EventType::ObjectHitIntent);
        StampObject(object, &s);
        s.activation.arg7 = uint32_t(ObjectStage(kind, object, part));
        s.activation.arg8 = 1;
        s.extra = object;
        s.object_type = kind;
        s.event_id = part;
        s.value = damage;
        s.hit_state = flag;
        const uint32_t w = R32(layout::kWorld);
        if (g_object_impact.object == object) {
            s.flags = 1;  // carries exact impact point and direction in s.pos / s.dir
            for (int i = 0; i < 3; ++i) {
                s.pos[i] = g_object_impact.point[i];
                s.dir[i] = g_object_impact.dir[i];
            }
        } else {
            for (int i = 0; i < 3 && w; ++i) {
                s.pos[i] = G<float>(w + layout::kWorldPlayer + 0x100 + 4 * i);
                s.dir[i] = G<float>(w + layout::kWorldPlayer + 0xF0 + 4 * i);
            }
        }
        const bool queued = Adapter::Get().Session().SubmitCommand(request);
        LOGI("coop: object side=guest result=asked queued=%u kind=%u object=%08X key=%08X/%08X part=%u damage=%.2f", queued,
             kind, object, s.native_a, s.native_b, part, damage);
        return true;
    }
    if (held_object_damage_++ < 8 || held_object_damage_ % 50 == 0)
        LOGI("coop: object side=guest result=held kind=%u object=%08X part=%u damage=%.2f held=%u", kind, object, part,
             damage, held_object_damage_);
    return true;
}

void World::AskObjectImpact(uint32_t object, float damage) {
    if (!IsGuest() || !std::isfinite(damage) || damage <= 0.0f) return;
    net::coop::Event request;
    auto& s = request.state;
    s.event_type = uint8_t(net::coop::EventType::ObjectHitIntent);
    StampObject(object, &s);
    s.activation.arg7 = uint32_t(ObjectStage(3, object, 0));
    s.activation.arg8 = 1;
    s.activation.arg9 = 1;  // impact only: the life is already gone
    s.extra = object;
    s.object_type = 3;
    s.value = damage;
    const uint32_t w = R32(layout::kWorld);
    if (g_object_impact.object == object) {
        s.flags = 1;
        for (int i = 0; i < 3; ++i) {
            s.pos[i] = g_object_impact.point[i];
            s.dir[i] = g_object_impact.dir[i];
        }
    } else {
        for (int i = 0; i < 3 && w; ++i) {
            s.pos[i] = G<float>(w + layout::kWorldPlayer + 0x100 + 4 * i);
            s.dir[i] = G<float>(w + layout::kWorldPlayer + 0xF0 + 4 * i);
        }
    }
    const bool queued = Adapter::Get().Session().SubmitCommand(request);
    LOGI("coop: object side=guest result=asked_impact queued=%u object=%08X key=%08X/%08X damage=%.2f", queued, object,
         s.native_a, s.native_b, damage);
}

void World::ShatterBreakable(uint32_t object, const float point[3], const float dir[3], float damage) {
    if (!object || !ShattersOnImpact(object) || !ObjectCanTakeDamage(3, object, 0)) return;
    const uint32_t life = ObjectLifeAddress(3, object, 0);
    if (!life || !(G<float>(life) > 0.0f)) return;

    float pt[4] = {point[0], point[1], point[2], 1.0f};
    float dr[4] = {dir[0], dir[1], dir[2], 0.0f};
    std::memcpy(HostPtr(Scratch() + kScratchPosition), pt, 16);
    std::memcpy(HostPtr(Scratch() + kScratchDirection), dr, 16);

    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    const bool saved_replay = object_replay_;
    if (IsGuest()) object_replay_ = true;
    ctx.ecx = object;
    CallGuest(ctx, kShatterImpact, {Scratch() + kScratchPosition, Scratch() + kScratchDirection, Bits(damage),
                                    Scratch() + kScratchPosition, 0, 0, 1});
    if (IsGuest()) {
        object_replay_ = saved_replay;
        repl::TickOnce(object, 30);
    }
    ctx = saved;
}

void World::ApplyGuestObjectHit(const net::coop::Event& event) {
    const auto& s = event.state;
    auto reject = [&](const char* reason) {
        LOGI("coop: object side=host result=rejected reason=%s object=%08X part=%u", reason, s.extra, s.event_id);
    };
    const uint8_t kind = uint8_t(s.object_type);
    if (s.start_epoch != epoch_.load() || (kind != 3 && kind != 4) || !std::isfinite(s.value) || s.value <= 0 ||
        s.value > 1000) { reject("invalid"); return; }
    const uint32_t object = ResolveObject(kind, s);
    if (!object) { reject("no_object"); return; }
    const int32_t resolved_part = ResolveObjectPart(kind, object, s, true);
    if (resolved_part < 0) { reject("part_identity"); return; }
    const uint32_t part = uint32_t(resolved_part);
    const uint32_t life = ObjectLifeAddress(kind, object, part);
    const bool impact_only = kind == 3 && s.activation.arg9 == 1;
    if (!life || (!impact_only && !(G<float>(life) > 0.0f))) { reject("broken"); return; }
    // What the native impact asks before it damages: a stage, and a part
    // that is not taken. A bullet of the host never reaches the routine
    // without them; a request did, and the routine never returned.
    if (!ObjectCanTakeDamage(kind, object, part)) { reject("stage"); return; }
    // Validate that the request came from a connected guest or landed on the object.
    bool near = false;
    if (s.flags == 1) {
        float d2 = 0.0f;
        for (int i = 0; i < 3; ++i) {
            const float diff = G<float>(object + 0xA0 + i * 4) - s.pos[i];
            d2 += diff * diff;
        }
        near = d2 <= 400.0f;
    } else {
        // the guest who sent it (the session stamps damage_type with the
        // sender), not any guest who happens to stand there
        const uint8_t pid = s.damage_type;
        net::PlayerSample guest;
        if (pid > 0 && pid < net::kMaxPlayers && net::NetworkManager::Get().GetPlayerState(pid, &guest) &&
            guest.has_state) {
            float d2 = 0.0f;
            for (int i = 0; i < 3; ++i) {
                const float diff = guest.state.pos[i] - s.pos[i];
                d2 += diff * diff;
            }
            near = d2 <= 36.0f;
        }
    }
    if (!near) { reject("origin_not_at_guest"); return; }
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    if (kind == 3) {
        const float before = G<float>(object + 0x1A0);
        if (ShattersOnImpact(object)) {
            float impact_pt[3] = {G<float>(object + 0xA0), G<float>(object + 0xA4), G<float>(object + 0xA8)};
            float impact_dir[3] = {s.dir[0], s.dir[1], s.dir[2]};
            if (s.flags == 1) {
                for (int i = 0; i < 3; ++i) impact_pt[i] = s.pos[i];
            } else {
                float len = 0.0f;
                for (int i = 0; i < 3; ++i) {
                    impact_dir[i] = impact_pt[i] - s.pos[i];
                    len += impact_dir[i] * impact_dir[i];
                }
                len = std::sqrt(len);
                if (len > 0.001f) {
                    for (int i = 0; i < 3; ++i) impact_dir[i] /= len;
                } else {
                    impact_dir[2] = 1.0f;
                }
            }
            g_object_impact.object = object;
            for (int i = 0; i < 3; ++i) {
                g_object_impact.point[i] = impact_pt[i];
                g_object_impact.dir[i] = impact_dir[i];
            }
            g_object_impact.kind = 1;
            float point[4] = {impact_pt[0], impact_pt[1], impact_pt[2], 1.0f};
            float dir[4] = {impact_dir[0], impact_dir[1], impact_dir[2], 0.0f};
            std::memcpy(HostPtr(Scratch() + kScratchPosition), point, 16);
            std::memcpy(HostPtr(Scratch() + kScratchDirection), dir, 16);
            ctx.ecx = object;
            CallGuest(ctx, kShatterImpact, {Scratch() + kScratchPosition, Scratch() + kScratchDirection, Bits(s.value),
                                            Scratch() + kScratchPosition, 0, 0, 1});
            g_object_impact = {};
        } else if (!impact_only) {
            ctx.esi = object;
            CallGuest(ctx, 0x001E8C50, {Bits(s.value)});
        }
        // What the impact does after the damage (sub_001E8F20): an object
        // whose life before the hit was already under the stage's limit goes
        // to the physics (sub_001DDF50) and takes the push of the shot
        // (sub_000DCF80) - the door the shotgun throws open. The shot comes
        // from the guest's eye towards the object.
        const int32_t stage = int32_t(R32(object + 0x1A4));
        const uint32_t stages = R32(object + 0x118);
        const uint32_t record = (stage >= 0 && stages && R32(stages + 0x48)) ? R32(stages + 0x48) + stage * 0xD0 : 0;
        if (record && before <= (1.0f - G<float>(record + 0x30)) * G<float>(record + 0x28) &&
            !G<uint8_t>(object + 0x13A)) {
            ctx.esi = object;
            const bool let_go = CallGuest(ctx, 0x001DDF50, {}) & 0xFF;
            const uint32_t body = R32(object + 0xB4);
            const float scale = G<float>(0x00289B14);
            if (let_go && body && scale != 0.0f) {
                float dir[4] = {0, 0, 0, 0}, point[4] = {0, 0, 0, 1};
                float len = 0;
                for (int i = 0; i < 3; ++i) {
                    point[i] = G<float>(object + 0xA0 + i * 4);
                    dir[i] = point[i] - s.pos[i];
                    len += dir[i] * dir[i];
                }
                len = std::sqrt(len);
                for (int i = 0; i < 3 && len > 0; ++i) dir[i] /= len;
                std::memcpy(HostPtr(Scratch() + kScratchDirection), dir, 16);
                std::memcpy(HostPtr(Scratch() + kScratchPosition), point, 16);
                ctx.eax = body;
                ctx.ecx = Scratch() + kScratchDirection;
                ctx.xmm[0].f[0] = s.value / scale;
                CallGuest(ctx, 0x000DCF80, {Scratch() + kScratchPosition});
                LOGI("coop: object side=host result=thrown object=%08X push=%.2f", object, s.value / scale);
            }
        }
    } else {
        ctx.eax = object;
        CallGuest(ctx, 0x001E5070, {part, Bits(s.value), s.hit_state & 0xFF});
    }
    ctx = saved;
    LOGI("coop: object side=host result=applied object=%08X part=%u life=%.2f stage=%d", object, s.event_id,
         G<float>(life), ObjectStage(kind, object, part));
}

// Opt-in watchdog (BLACK_COOP_WATCHDOG=1): every five seconds the updates of
// the world, the ticks of the actors, the frame and the mode of the game; and
// where the engine's thread is when the update of the world stops. It is how
// the pausing hints were found (the mode 3, `9c=3`: see sub_0012A900).
namespace {
std::atomic<X86Context*> g_engine_ctx{nullptr};
void StartWatchdog() {
    static const bool enabled = [] { const char* v = std::getenv("BLACK_COOP_WATCHDOG"); return v && v[0] == '1'; }();
    static std::atomic<bool> started{false};
    if (!enabled || started.exchange(true)) return;
    g_engine_ctx = &CurrentContext();
    std::thread([] {
        uint32_t last = 0, still = 0, told = 0;
        while (true) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            static uint32_t beat = 0;
            if (++beat % 5 == 0) {
                const uint32_t game = R32(0x002D45F0);
                // What sub_001F1080 reads before it does anything: the pauses
                // of the game, the state of the world and the special modes.
                const uint32_t w = R32(layout::kWorld);
                LOGI("coop: watchdog beat world=%u ticks=%u frame=%u mode=%08X fail=%u c8=%u 90=%u c9=%u 9c=%u w5ae0=%u w5ae8=%u",
                     g_world_updates.load(), g_actor_ticks.load(), R32(layout::coop::kFrameCount),
                     game ? R32(game + 0x21070) : 0, game ? R32(game + 0x210C0) : 0,
                     game ? G<uint8_t>(game + 0x210C8) : 0, game ? R32(game + 0x21090) : 0,
                     game ? G<uint8_t>(game + 0x210C9) : 0, game ? R32(game + 0x2109C) : 0,
                     w ? R32(w + 0x5AE0) : 0, w ? R32(w + 0x5AE8) : 0);

            }
            const uint32_t frame = g_world_updates.load();
            if (frame != last) { last = frame; still = 0; continue; }
            if (++still < 4 || told >= 3) continue;
            ++told;
            X86Context* c = g_engine_ctx.load();
            if (!c) continue;
            LOGE("coop: watchdog frame=%u still=%us last_icall=%08X esp=%08X", frame, still, c->last_icall, c->esp);
            kernel::LogGuestStack(*c, 200);
            logx::Flush();
        }
    }).detach();
}
}  // namespace

bool World::KillLocalProtagonist() {
    const uint32_t w = R32(layout::kWorld);
    if (!w) return false;
    const uint32_t player = w + layout::kWorldPlayer;
    if (R32(player + layout::coop::kActorState) != kActorAlive) return false;
    const uint32_t scratch = Scratch();
    const uint32_t impact = scratch + kScratchEvent;
    float point[4] = {G<float>(player + layout::coop::kActorPosition), G<float>(player + layout::coop::kActorPosition + 4),
                      G<float>(player + layout::coop::kActorPosition + 8), 1.0f};
    const float direction[4] = {0.0f, -1.0f, 0.0f, 0.0f};
    // The protagonist's damage is scaled down (measured: 1300 left 160 of
    // 1200), so the blow is far above any life.
    const float damage = std::max(G<float>(player + layout::coop::kActorHealth), 1.0f) * 100.0f + 100000.0f;
    std::memset(HostPtr(impact), 0, layout::coop::kDamageEventSize);
    std::memcpy(HostPtr(impact), point, 16);
    G<float>(impact + 0x10) = damage;
    W32(impact + 0x18, 1);
    std::memcpy(HostPtr(scratch + kScratchHit), direction, 16);
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    // The protagonist's own generic damage (vtable+0x2C, sub_001ED2B0; the
    // soldiers' is sub_001DF830, whose death makes a soldier's corpse and
    // fell on the protagonist), with the arguments of the soldiers' one.
    g_silent_damage = true;
    g_replay_depth++;  // the guest's own damage is cut outside a replay
    ctx.ecx = player;
    CallGuest(ctx, R32(R32(player) + 0x2C),
              {player + layout::coop::kActorPosition, scratch + kScratchHit, Bits(damage), impact, 0, 1, 0});
    g_replay_depth--;
    g_silent_damage = false;
    ctx = saved;
    LOGI("coop: mission side=%s what=local_death health=%.1f state=%u", IsHost() ? "host" : "guest",
         G<float>(player + layout::coop::kActorHealth), R32(player + layout::coop::kActorState));
    return true;
}

uint32_t World::CallProtagonist(uint32_t vtable_offset, std::initializer_list<uint32_t> args) {
    const uint32_t w = R32(layout::kWorld);
    if (!w) return 0;
    const uint32_t player = w + layout::kWorldPlayer;
    const uint32_t vtable = R32(player);
    const uint32_t method = vtable ? R32(vtable + vtable_offset) : 0;
    if (!method) return 0;
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    g_replay_depth++;  // the guest's own damage is cut outside a replay
    ctx.ecx = player;
    const uint32_t result = CallGuest(ctx, method, args);
    g_replay_depth--;
    ctx = saved;
    return result;
}

void World::ProcessGuestObjectHits() {
    StartWatchdog();
    g_world_updates++;
    if (!IsHost()) return;
    std::vector<net::coop::Event> hits;
    hits.swap(guest_object_hits_);
    for (const auto& event : hits) ApplyGuestObjectHit(event);
    std::vector<net::coop::Event> triggers;
    triggers.swap(guest_triggers_);
    for (const auto& event : triggers) ApplyGuestTrigger(event);
}

// The updates of the world an object of the guest ticks natively after a
// damage that broke something: the engine finishes a break over a few ticks.
constexpr uint32_t kBreakTicks = 30;

ReplayResult World::ReplayObjectDamage(const net::coop::Event& event, bool reconcile) {
    const auto& s = event.state;
    const uint8_t kind = uint8_t(s.object_type);
    const uint32_t object = (kind == 3 || kind == 4) ? ResolveObject(kind, s) : 0;
    auto refuse = [&](const char* reason) {
        // The replication's own replay that finds the object not ready is
        // tried again (or given up as stuck): it is not a divergence.
        if (!reconcile) counters_.divergent++;
        LOGI("coop: object side=guest result=refused reason=%s%s object=%08X key=%08X/%08X part=%u", reason,
             reconcile ? " source=reconcile" : "", s.extra, s.native_a, s.native_b, s.event_id);
        return ReplayResult::kSkipped;
    };
    // The host's state after this damage (descriptor_offset 1): the guest
    // that is there already - the world v2 made it good - skips the replay.
    auto already = [&](const char* how) {
        ++already_reconciled_;
        LOGI("coop: object side=guest result=already_reconciled how=%s kind=%u object=%08X part=%u host_frame=%u "
             "reconciled=%u",
             how, kind, s.extra, s.event_id, s.generation, already_reconciled_);
        return ReplayResult::kSkipped;
    };
    const bool has_post = !reconcile && s.activation.descriptor_offset == 1;
    const float post_life = AsFloat(s.activation.third);
    const int32_t post_stage = int32_t(s.activation.arg9);
    auto at_post = [&](uint32_t part) {
        const uint32_t life = ObjectLifeAddress(kind, object, part);
        return life && !repl::DestructBehind(post_life, post_stage, G<float>(life), ObjectStage(kind, object, part));
    };
    if ((kind != 3 && kind != 4) || !SameObject(object, kind, s)) return refuse("object");
    const bool reconciled =
        std::find(reconciled_objects_.begin(), reconciled_objects_.end(), object) != reconciled_objects_.end();
    // Removing a piece compacts the native part array. The host can do this
    // inside its world tick before the next damage, while a received batch
    // is replayed before the guest's tick. Locate the same stage, never a
    // different piece that happens to occupy the old index.
    const int32_t resolved_part = ResolveObjectPart(kind, object, s);
    if (resolved_part < 0) {
        if (has_post && (reconciled || G<uint8_t>(object + 0x13E))) return already("no_part");
        return refuse("part_identity");
    }
    const uint32_t part = uint32_t(resolved_part);
    const uint32_t life = ObjectLifeAddress(kind, object, part);
    if (!life) return refuse("life");
    if (has_post && at_post(part)) return already("state");
    if (!ObjectCanTakeDamage(kind, object, part)) {
        if (has_post && reconciled) return already("stage");
        return refuse("stage");
    }
    // The life the host had before: the thresholds are crossed the same way.
    const float had = G<float>(life);
    G<float>(life) = s.radius;
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    object_replay_ = true;
    bool shattered = false;
    if (kind == 3 && s.activation.arg6 == 1 && ShattersOnImpact(object)) {
        // The whole impact, as the host's ran it: the damage, the shatter,
        // the sound and the push.
        float point[4] = {s.pos[0], s.pos[1], s.pos[2], 1.0f}, dir[4] = {s.dir[0], s.dir[1], s.dir[2], 0.0f};
        std::memcpy(HostPtr(Scratch() + kScratchPosition), point, 16);
        std::memcpy(HostPtr(Scratch() + kScratchDirection), dir, 16);
        ctx.ecx = object;
        CallGuest(ctx, kShatterImpact, {Scratch() + kScratchPosition, Scratch() + kScratchDirection, Bits(s.value),
                                        Scratch() + kScratchPosition, 0, 0, s.flags});
        shattered = true;
    } else if (kind == 3) {
        ctx.esi = object;
        CallGuest(ctx, 0x001E8C50, {Bits(s.value)});
    } else {
        ctx.eax = object;
        CallGuest(ctx, 0x001E5070, {part, Bits(s.value), s.hit_state & 0xFF});
    }
    if (shattered) ++shattered_;
    object_replay_ = false;
    ctx = saved;
    // The pending flag of the part (+0x1A8) is the native tick's to clear,
    // and on the client the objects do not tick: this one does, once.
    // The objects of the guest do not tick; this one does for a second
    // (kBreakTicks), as the host's did after the same damage.
    repl::TickOnce(object, kind == 4 ? kBreakTicks : (ObjectStage(kind, object, part) != int32_t(s.activation.arg7) ||
                                                      !(G<float>(life) > 0.0f)
                                                          ? kBreakTicks
                                                          : 1));
    if (reconcile && std::find(reconciled_objects_.begin(), reconciled_objects_.end(), object) == reconciled_objects_.end() &&
        reconciled_objects_.size() < 256)
        reconciled_objects_.push_back(object);
    LOGI("coop: object side=guest result=applied%s kind=%u object=%08X part=%u life=%.2f(%.2f)->%.2f local=%08X host_frame=%u local_part=%u stage=%d impact=%u",
         reconcile ? " reason=reconcile" : "", kind, s.extra, s.event_id, s.radius, had, G<float>(life), object,
         s.generation, part, ObjectStage(kind, object, part), shattered ? 1u : 0u);
    return ReplayResult::kApplied;
}

bool World::DestructionPending(uint32_t object) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& pending : pending_events_)
        if (pending.event.state.event_type == uint8_t(net::coop::EventType::Destruction) &&
            pending.event.state.extra == object)
            return true;
    return false;
}

ReplayResult World::ReconcileObject(const net::coop::Event& event) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // One replay of an object a guest frame: the native work of the last
        // one (the tick this frame gives it) comes first.
        if (!object_replay_frames_.CanApply(event.state.generation, R32Frame())) return ReplayResult::kNoActor;
        object_replay_frames_.Applied(event.state.generation, R32Frame());
    }
    return ReplayObjectDamage(event, true);
}

void World::NoteHitObject(uint32_t object) {
    if (!object || hit_objects_.size() >= 64) return;
    const uint32_t type = R32(object + layout::coop::kActorType);
    if (type != 3 && type != 4) return;
    if (std::find(hit_objects_.begin(), hit_objects_.end(), object) == hit_objects_.end()) hit_objects_.push_back(object);
}

void World::TestBreak() {
    // Reproduce the played-session failure: several bullets, then a blast
    // on the next host frame, often received by the guest in one batch.
    // Opt-in fixture only; the two hex words identify a multipart object.
    static const std::pair<uint32_t, uint32_t> chain_key = [] {
        uint32_t a = 0, b = 0;
        const char* value = dev::Env("BLACK_COOP_TEST_BREAK_CHAIN");
        if (value && std::sscanf(value, "%x,%x", &a, &b) != 2) a = b = 0;
        return std::make_pair(a, b);
    }();
    // BLACK_COOP_TEST_BREAK_CHAIN_FRAME=n holds the chain back until the frame n
    // (a warp of the test has to put a player near the object first).
    static const uint32_t chain_frame = [] {
        const char* value = dev::Env("BLACK_COOP_TEST_BREAK_CHAIN_FRAME");
        return value ? static_cast<uint32_t>(std::atoi(value)) : 0u;
    }();
    if (IsHost() && (chain_key.first || chain_key.second) && R32Frame() >= chain_frame &&
        Adapter::Get().Session().GetPhase() == net::coop::Phase::InMission) {
        static uint32_t tested_epoch = 0, step = 0, shot_frame = 0;
        if (tested_epoch != epoch_.load()) { tested_epoch = epoch_.load(); step = 0; }
        net::coop::EventState identity{};
        identity.native_a = chain_key.first;
        identity.native_b = chain_key.second;
        const uint32_t object = ResolveObject(4, identity);
        if (step < 2 && object && G<uint8_t>(object + 0x1F5) > 10) {
            X86Context& ctx = CurrentContext();
            const X86Context saved = ctx;
            if (!step) {
                const uint32_t parts[] = {7, 0, 0, 0, 0, 10};
                for (uint32_t part : parts) {
                    if (!ObjectCanTakeDamage(4, object, part)) continue;
                    ctx.eax = object;
                    CallGuest(ctx, 0x001E5070, {part, Bits(1.52f), 0});
                }
                shot_frame = R32Frame();
                step = 1;
                LOGI("coop: test what=break_chain phase=shot object=%08X frame=%u pos=%.2f,%.2f,%.2f", object,
                     shot_frame, G<float>(object + 0xA0), G<float>(object + 0xA4), G<float>(object + 0xA8));
            } else if (R32Frame() != shot_frame) {
                for (uint32_t part = 0; part < G<uint8_t>(object + 0x1F5); ++part) {
                    const uint32_t life = ObjectLifeAddress(4, object, part);
                    if (!life || !(G<float>(life) > 0) || !ObjectCanTakeDamage(4, object, part)) continue;
                    ctx.eax = object;
                    CallGuest(ctx, 0x001E5070, {part, Bits(8400.0f), 1});
                }
                step = 2;
                LOGI("coop: test what=break_chain phase=blast object=%08X frame=%u", object, R32Frame());
            }
            ctx = saved;
        }
    }
    // BLACK_COOP_TEST_BREAK_OBJECT=keyA,keyB: at the frame 600 the host gives
    // that object of one life the shot of a shotgun (seven pellets of 1.52,
    // the measured shot that opens the first door of Veblensk, 669C4800/
    // 90CD810C), through the engine's own routine.
    static const std::pair<uint32_t, uint32_t> door_key = [] {
        uint32_t a = 0, b = 0;
        const char* value = dev::Env("BLACK_COOP_TEST_BREAK_OBJECT");
        if (value && std::sscanf(value, "%x,%x", &a, &b) != 2) a = b = 0;
        return std::make_pair(a, b);
    }();
    if (IsHost() && (door_key.first || door_key.second) && R32Frame() >= 600 &&
        Adapter::Get().Session().GetPhase() == net::coop::Phase::InMission) {
        static uint32_t done_epoch = 0;
        if (done_epoch != epoch_.load()) {
            net::coop::EventState identity{};
            identity.native_a = door_key.first;
            identity.native_b = door_key.second;
            const uint32_t object = ResolveObject(3, identity);
            if (object && ObjectCanTakeDamage(3, object, 0)) {
                done_epoch = epoch_.load();
                X86Context& ctx = CurrentContext();
                const X86Context saved = ctx;
                for (int pellet = 0; pellet < 7; ++pellet) {
                    if (!ObjectCanTakeDamage(3, object, 0)) break;
                    ctx.esi = object;
                    CallGuest(ctx, 0x001E8C50, {Bits(1.52f)});
                }
                // What the impact does after the damage (sub_001E8F20): the
                // object goes to the physics (sub_001DDF50) and takes the push
                // of the shot (sub_000DCF80: EAX = the body, ECX = the
                // direction, [esp+4] = the point, XMM0 = how hard).
                // Only an object with a collider goes to the physics: the
                // let-go of one without (a pane of glass) read through null.
                const uint32_t body = R32(object + 0xB4);
                const uint32_t w = R32(layout::kWorld);
                if (body) {
                    ctx.esi = object;
                    CallGuest(ctx, 0x001DDF50, {});
                }
                if (body && w) {
                    float dir[4] = {0, 0, 0, 0}, point[4] = {0, 0, 0, 1};
                    float len = 0;
                    for (int i = 0; i < 3; ++i) {
                        point[i] = G<float>(object + 0xA0 + i * 4);
                        dir[i] = point[i] - G<float>(w + layout::kWorldPlayer + 0x100 + i * 4);
                        len += dir[i] * dir[i];
                    }
                    len = std::sqrt(len);
                    for (int i = 0; i < 3 && len > 0; ++i) dir[i] /= len;
                    std::memcpy(HostPtr(Scratch() + kScratchDirection), dir, 16);
                    std::memcpy(HostPtr(Scratch() + kScratchPosition), point, 16);
                    ctx.eax = body;
                    ctx.ecx = Scratch() + kScratchDirection;
                    ctx.xmm[0].f[0] = 400.0f;
                    CallGuest(ctx, 0x000DCF80, {Scratch() + kScratchPosition});
                }
                ctx = saved;
                LOGI("coop: test what=break_object object=%08X life=%.2f stage=%d vtable=%08X pos=%.2f,%.2f,%.2f", object,
                     G<float>(object + 0x1A0), int32_t(R32(object + 0x1A4)), R32(object), G<float>(object + 0xA0),
                     G<float>(object + 0xA4), G<float>(object + 0xA8));
            }
        }
    }
    // BLACK_COOP_TEST_BLAST_OBJECT=keyA,keyB: at the frame 600 the host gives
    // that object of one life the area damage of a blast two units away,
    // through its own vtable+0x2C (sub_001E8D80 for the glass: the shatter,
    // the sound and the push).
    static const std::pair<uint32_t, uint32_t> blast_key = [] {
        uint32_t a = 0, b = 0;
        const char* value = dev::Env("BLACK_COOP_TEST_BLAST_OBJECT");
        if (value && std::sscanf(value, "%x,%x", &a, &b) != 2) a = b = 0;
        return std::make_pair(a, b);
    }();
    if (IsHost() && (blast_key.first || blast_key.second) && R32Frame() >= 600 &&
        Adapter::Get().Session().GetPhase() == net::coop::Phase::InMission) {
        static uint32_t blasted_epoch = 0;
        if (blasted_epoch != epoch_.load()) {
            net::coop::EventState identity{};
            identity.native_a = blast_key.first;
            identity.native_b = blast_key.second;
            const uint32_t object = ResolveObject(3, identity);
            if (object && ObjectCanTakeDamage(3, object, 0)) {
                blasted_epoch = epoch_.load();
                float point[4] = {G<float>(object + 0xA0), G<float>(object + 0xA4), G<float>(object + 0xA8), 1.0f};
                float origin[4] = {point[0] + 2.0f, point[1], point[2], 1.0f};
                const float dir[4] = {-1.0f, 0.0f, 0.0f, 0.0f};
                const uint32_t event = Scratch() + kScratchEvent;
                std::memset(HostPtr(event), 0, layout::coop::kDamageEventSize);
                std::memcpy(HostPtr(event), origin, 16);
                G<float>(event + layout::coop::kDamageEventDamage) = 50.0f;
                std::memcpy(HostPtr(Scratch() + kScratchPosition), point, 16);
                std::memcpy(HostPtr(Scratch() + kScratchHit), dir, 16);
                X86Context& ctx = CurrentContext();
                const X86Context saved = ctx;
                ctx.ecx = object;
                CallGuest(ctx, R32(R32(object) + 0x2C),
                          {Scratch() + kScratchPosition, Scratch() + kScratchHit, Bits(50.0f), event, Bits(4.0f), 2, 2});
                ctx = saved;
                LOGI("coop: test what=blast_object object=%08X life=%.2f stage=%d", object, G<float>(object + 0x1A0),
                     int32_t(R32(object + 0x1A4)));
            }
        }
    }
    static const int side = [] {
        const char* v = dev::Env("BLACK_COOP_TEST_BREAK");
        if (!v) return 0;
        return std::strcmp(v, "host") == 0 ? 1 : std::strcmp(v, "guest") == 0 ? 2 : 0;
    }();
    if (!side || (side == 1 && !IsHost()) || (side == 2 && !IsGuest())) return;
    if (Adapter::Get().Session().GetPhase() != net::coop::Phase::InMission) return;
    static auto last = std::chrono::steady_clock::now();
    static unsigned broken = 0;
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(4) || broken >= 12) return;
    // The first part with life of an object the bullets met.
    for (uint32_t object : hit_objects_) {
        const uint8_t kind = uint8_t(R32(object + layout::coop::kActorType));
        const uint32_t parts = kind == 4 ? G<uint8_t>(object + 0x1F5) : 1;
        for (uint32_t part = 0; part < parts; ++part) {
            const uint32_t life = ObjectLifeAddress(kind, object, part);
            if (!life || !(G<float>(life) > 0.0f) || !ObjectCanTakeDamage(kind, object, part)) continue;
            last = now;
            ++broken;
            const float damage = G<float>(life) + 1.0f;
            LOGI("coop: test what=break side=%s kind=%u object=%08X key=%08X/%08X part=%u life=%.2f", SideName(), kind,
                 object, R32(object + 8), R32(object + 0xC), part, G<float>(life));
            // The guest's call goes the way its own bullet's does.
            const bool saved = g_local_bullet;
            g_local_bullet = true;
            X86Context& ctx = CurrentContext();
            const X86Context keep = ctx;
            if (kind == 3) {
                ctx.esi = object;
                CallGuest(ctx, 0x001E8C50, {Bits(damage)});
            } else {
                ctx.eax = object;
                CallGuest(ctx, 0x001E5070, {part, Bits(damage), 0});
            }
            ctx = keep;
            g_local_bullet = saved;
            return;
        }
    }
}

}  // namespace coop
}  // namespace game

// The hints of the level (`sub_0012B3C0`, "HINT_INGAME_%d": the id in EAX goes
// to camera+0x22A4). Five of them - the ids at 0x28AA80: 12, 13, 23, 87, 24 -
// pause the game until the player closes them: the state machine of the
// hints (`sub_001314E0`) asks `sub_0012A900` (ECX = the id, plain `ret`, AL)
// and puts the game in the mode 3 (`[0x2D45F0]+0x21098`), where the update of
// the world (`sub_001F1080`) only runs the cameras. In the co-op that froze the
// whole shared world on one side: the host's soldiers stood still for both
// players, and the guest's requests waited, while the guest went on playing
// (measured: the host stopped ticking its actors, mode 3, in about one combat
// run in four). In the co-op every hint shows the way the others do, without
// the pause.
X86_EXTERN_FUNC(__imp__sub_0012A900);
X86_FUNC(sub_0012A900) {
    if (game::coop::World::Get().GetRole() != game::coop::Role::kOffline) {
        ctx.eax = 0x0028AA94u & 0xFFFFFF00u;  // AL = 0: it does not pause
        ctx.esp += 4;
        return;
    }
    __imp__sub_0012A900(ctx, base);
}

X86_EXTERN_FUNC(__imp__sub_0012B3C0);
X86_FUNC(sub_0012B3C0) {
    if (game::coop::pvp::Enabled()) {
        ctx.esp += 12; // ret 8: camera and hint presentation parameters
        return;
    }
    if (game::coop::World::Get().GetRole() != game::coop::Role::kOffline) {
        const int32_t id = int32_t(ctx.eax);
        bool pausing = false;
        for (uint32_t a = 0x0028AA80u; a < 0x0028AA94u; a += 4) pausing |= int32_t(R32(a)) == id;
        LOGI("coop: hint side=%s id=%d pausing=%d", game::coop::World::Get().IsHost() ? "host" : "guest", id,
             pausing ? 1 : 0);
    }
    __imp__sub_0012B3C0(ctx, base);
}

// The signals of the level script (docs/COOP-PLANO.md, D9).
//
// `sub_001B48A0` (ECX = the emitter, [esp+4] = the activator, `ret 4`) sends
// a signal to each target of the emitter (+0x10, the count at +0x14) through
// the target's vtable+8. The script of a level is a graph of these: an area
// trigger (0x28EF88, its test `sub_001C9370` against the local protagonist)
// signals a spawner, a door, an objective, a timer. Each process ran its own
// graph, fired by its own player (measured: the four triggers of the start
// fired only on the side whose player stood there). The objects of the
// script are at the same address in both processes. The host publishes the
// signals of the objects of the script (the top-level ones: the ones a
// signal sends inside it happen again in the replay); the guest holds its
// own back, asks the host for its own area triggers, and sends the host's
// again. The signals of actors, of the protagonist and of the objects that
// break stay local: their causes already cross (the deaths, the damage).
// BLACK_COOP_PROBE_SIGNALS=1 logs each one.
namespace {
thread_local int g_signal_depth = 0;
constexpr uint32_t kAreaTrigger = 0x0028EF88;
bool ScriptEmitter(uint32_t emitter) {
    if (!emitter || !mem::IsCommitted(emitter)) return false;
    switch (R32(emitter)) {
    case 0x0028C1E8:  // an actor
    case 0x0028CFE0:  // the protagonist
    case 0x0028ECA8:  // an object of one life
    case 0x0028ED98:  // an object of parts
    case 0x0028C640:  // a piece of debris
        return false;
    default:
        return true;
    }
}
}  // namespace

namespace game {
namespace coop {

void World::PublishScriptSignal(uint32_t emitter, uint32_t activator) {
    if (!IsHost()) return;
    net::coop::Event event;
    auto& s = event.state;
    s.start_epoch = epoch_.load(std::memory_order_acquire);
    s.event_type = uint8_t(net::coop::EventType::ScriptSignal);
    s.extra = emitter;
    s.native_a = R32(emitter + 8);
    s.native_b = R32(emitter + 0xC);
    s.event_id = R32(emitter);
    const uint32_t w = R32(layout::kWorld);
    const uint32_t protagonist = w ? w + layout::kWorldPlayer : 0;
    if (!activator) s.object_type = 0;
    else if (activator == protagonist || activator == Body::Get().Actor()) s.object_type = 1;
    else {
        s.object_type = 2;
        s.activation.arg6 = R32(activator + 8);
        s.activation.arg7 = R32(activator + 0xC);
    }
    const auto now = std::chrono::steady_clock::now();
    auto it = std::find_if(recent_signals_.begin(), recent_signals_.end(), [&](auto& p) { return p.first == emitter; });
    if (it != recent_signals_.end()) it->second = now;
    else if (recent_signals_.size() < 128) recent_signals_.emplace_back(emitter, now);
    // A client does not run the signals of the script (S7): only a guest
    // that simulates is told. The recent ones above still guard the guest's
    // triggers.
    if (!client::GuestSimulates()) return;
    if (net::coop::Verbose())
        LOGI("coop: signal side=host emitter=%08X vt=%08X key=%08X/%08X activator=%u targets=%u", emitter,
             s.event_id, s.native_a, s.native_b, s.object_type, G<uint8_t>(emitter + 0x14));
    PublishWorldEvent(event);
}

bool World::HoldGuestSignal(uint32_t emitter, uint32_t activator) {
    if (!IsGuest() || signal_replay_ > 0) return false;
    const uint32_t w = R32(layout::kWorld);
    // A signal whose activator is the guest's own player is the player's
    // doing - an area, a button, a pickup, whatever the class - and the
    // host's world has no such player: the host is asked. The signals of the
    // world (no activator, or an actor) the host makes on its own.
    if (w && activator == w + layout::kWorldPlayer) {
        net::coop::Event request;
        auto& s = request.state;
        s.event_type = uint8_t(net::coop::EventType::TriggerIntent);
        s.extra = emitter;
        s.native_a = R32(emitter + 8);
        s.native_b = R32(emitter + 0xC);
        s.event_id = R32(emitter);
        const bool queued = Adapter::Get().Session().SubmitCommand(request);
        LOGI("coop: signal side=guest result=asked queued=%u emitter=%08X key=%08X/%08X", queued, emitter, s.native_a,
             s.native_b);
        return true;
    }
    if (held_signals_++ < 16 || held_signals_ % 50 == 0)
        LOGI("coop: signal side=guest result=held emitter=%08X vt=%08X held=%u", emitter, R32(emitter), held_signals_);
    return true;
}

void World::ApplyGuestTrigger(const net::coop::Event& event) {
    const auto& s = event.state;
    const uint32_t trigger = s.extra;
    auto reject = [&](const char* reason) {
        LOGI("coop: signal side=host result=rejected reason=%s trigger=%08X", reason, trigger);
    };
    if (s.start_epoch != epoch_.load()) { reject("epoch"); return; }
    if (!ScriptEmitter(trigger) || R32(trigger) != s.event_id || R32(trigger + 8) != s.native_a ||
        R32(trigger + 0xC) != s.native_b) { reject("no_trigger"); return; }
    const uint32_t w = R32(layout::kWorld);
    if (!w) { reject("world"); return; }
    if (R32(trigger) != kAreaTrigger) {
        // Any other class: its signal, once. The host's own player may have
        // done the same a moment ago.
        const auto now = std::chrono::steady_clock::now();
        for (const auto& [emitter, when] : recent_signals_)
            if (emitter == trigger && now - when < std::chrono::seconds(2)) { reject("recent"); return; }
        X86Context& ctx = CurrentContext();
        const X86Context saved = ctx;
        ctx.ecx = trigger;
        CallGuest(ctx, 0x001B48A0, {w + layout::kWorldPlayer});
        ctx = saved;
        LOGI("coop: signal side=host result=applied emitter=%08X vt=%08X key=%08X/%08X", trigger, s.event_id, s.native_a,
             s.native_b);
        return;
    }
    // An area trigger that already fired here is done: the guest's word
    // does not fire it twice.
    if (!G<uint8_t>(trigger + 0x11C)) { reject("done"); return; }
    const uint32_t mode = R32(trigger + 0x120);
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    // the trigger's own fire (vtable+4, `sub_001BF670`), with this side's
    // protagonist as the activator, the way the engine's test calls it
    ctx.ecx = trigger;
    CallGuest(ctx, R32(R32(trigger) + 4), {w + layout::kWorldPlayer});
    ctx = saved;
    // What the engine's loop does with a trigger that fired once: it is off.
    // The enter and leave triggers (1, 2) and the zone (4) stay on.
    if (mode != 1 && mode != 2 && mode != 4) G<uint8_t>(trigger + 0x11C) = 0;
    LOGI("coop: signal side=host result=applied trigger=%08X key=%08X/%08X mode=%u", trigger, s.native_a, s.native_b, mode);
}

ReplayResult World::ReplaySignal(const net::coop::Event& event) {
    const auto& s = event.state;
    const uint32_t emitter = s.extra;
    auto refuse = [&](const char* reason) {
        counters_.divergent++;
        LOGI("coop: signal side=guest result=refused reason=%s emitter=%08X key=%08X/%08X", reason, emitter, s.native_a,
             s.native_b);
        return ReplayResult::kSkipped;
    };
    if (!emitter || !mem::IsCommitted(emitter) || R32(emitter) != s.event_id) return refuse("emitter");
    if (R32(emitter + 8) != s.native_a || R32(emitter + 0xC) != s.native_b) return refuse("key");
    const uint32_t w = R32(layout::kWorld);
    uint32_t activator = 0;
    if (s.object_type == 1 && w) activator = w + layout::kWorldPlayer;
    if (s.object_type == 2) {
        activator = FindLiveActor(s.activation.arg6, s.activation.arg7);
        if (!activator && w) activator = w + layout::kWorldPlayer;
    }
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    signal_replay_++;
    ctx.ecx = emitter;
    CallGuest(ctx, 0x001B48A0, {activator});
    signal_replay_--;
    ctx = saved;
    LOGI("coop: signal side=guest result=applied emitter=%08X vt=%08X key=%08X/%08X", emitter, s.event_id, s.native_a,
         s.native_b);
    return ReplayResult::kApplied;
}

}  // namespace coop
}  // namespace game

X86_EXTERN_FUNC(__imp__sub_001B48A0);
X86_FUNC(sub_001B48A0) {
    auto& world = game::coop::World::Get();
    const uint32_t emitter = ctx.ecx;
    const uint32_t activator = R32(ctx.esp + 4);
    static const bool probe = [] { const char* v = std::getenv("BLACK_COOP_PROBE_SIGNALS"); return v && v[0] == '1'; }();
    if (probe && world.GetRole() != game::coop::Role::kOffline)
        LOGI("coop: probe what=signal side=%s emitter=%08X vt=%08X key=%08X/%08X activator=%08X caller=%08X targets=%u depth=%d",
             world.IsHost() ? "host" : "guest", emitter, emitter ? R32(emitter) : 0, emitter ? R32(emitter + 8) : 0,
             emitter ? R32(emitter + 0xC) : 0, activator, R32(ctx.esp), emitter ? G<uint8_t>(emitter + 0x14) : 0,
             g_signal_depth);
    if (ScriptEmitter(emitter)) {
        if (world.HoldGuestSignal(emitter, activator)) {
            ctx.esp += 8;  // the return and the activator: `ret 4`
            return;
        }
        if (g_signal_depth == 0) world.PublishScriptSignal(emitter, activator);
    }
    g_signal_depth++;
    __imp__sub_001B48A0(ctx, base);
    g_signal_depth--;
}

// Intercept sub_001DD000 (Spawn Hand Grenade)
// Register EDI = Projectile Manager
// Stack: [esp+4] = transform_ptr, [esp+8] = velocity_ptr, [esp+12] = thrower, [esp+16] = flag
static uint8_t s_grenade_thrower_slots[32] = {};

X86_EXTERN_FUNC(__imp__sub_001DD000);
X86_FUNC(black_sub_001DD000) {
    if (!game::coop::pvp::Enabled()) {
        __imp__sub_001DD000(ctx, base);
        return;
    }
    const uint32_t transform_ptr = R32(ctx.esp + 4);
    const uint32_t velocity_ptr = R32(ctx.esp + 8);
    const uint32_t thrower = R32(ctx.esp + 12);
    const uint8_t local_id = net::NetworkManager::Get().GetLocalPlayerId();
    // If it's a locally thrown grenade, notify PvP replication
    if (transform_ptr && velocity_ptr && mem::IsCommitted(transform_ptr + 60) && mem::IsCommitted(velocity_ptr + 12)) {
        float tform[16]{};
        float vel[4]{};
        std::memcpy(tform, HostPtr(transform_ptr), 64);
        std::memcpy(vel, HostPtr(velocity_ptr), 16);
        game::mp::match::OnLocalGrenadeThrown(tform, vel, thrower);
    }
    __imp__sub_001DD000(ctx, base);
    const uint32_t manager = R32(0x002D1998);
    if (manager && ctx.eax >= manager && ctx.eax < manager + 0x2400) {
        const uint32_t slot = (ctx.eax - manager) / 0x120;
        if (slot < 32) {
            const uint32_t explicit_thrower = game::mp::match::GetLastGrenadeThrower();
            s_grenade_thrower_slots[slot] = (explicit_thrower < net::kMaxPlayers) ? static_cast<uint8_t>(explicit_thrower) : local_id;
        }
    }
}

// Intercept sub_001E3680 (Hand Grenade Explosion)
// Stack: [esp+4] = grenade_object
X86_EXTERN_FUNC(__imp__sub_001E3680);
X86_FUNC(sub_001E3680) {
    if (game::coop::pvp::Enabled()) {
        const uint32_t grenade = R32(ctx.esp + 4);
        if (grenade && mem::IsCommitted(grenade + 0x118)) {
            const float pos[3] = { G<float>(grenade + 0xA0), G<float>(grenade + 0xA4), G<float>(grenade + 0xA8) };
            uint32_t thrower_id = 0;
            const uint32_t manager = R32(0x002D1998);
            if (manager && grenade >= manager && grenade < manager + 0x2400) {
                const uint32_t slot = (grenade - manager) / 0x120;
                if (slot < 32) {
                    thrower_id = s_grenade_thrower_slots[slot];
                }
            }
            // the throw's own record first: the slot above was never the grenade's
            if (const uint32_t taken = game::mp::match::TakeGrenadeThrower(); taken < net::kMaxPlayers) thrower_id = taken;
            // Native grenade radius is 6.0f, max damage is 364.0f (sub_001E3747)
            game::mp::match::ResolveRadialExplosion(pos, 6.0f, 150.0f, thrower_id);
        }
    }
    __imp__sub_001E3680(ctx, base);
}

