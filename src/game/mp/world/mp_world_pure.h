#pragma once
// The pure part of the co-op world layer.
//
// The world layer reads and writes the game's memory, so it can only be
// exercised with the game running. The decisions it makes - which actor is
// which, which actor of a snapshot pairs with which actor of the guest, how
// many actors have no pair, whether an event still arrives in order - are
// pure, and they live here so that a standalone test can reach them without
// the game and without its assets.
//
// The protocol these decisions serve is in .agents/teamwork/coop/PROTOCOL.md;
// the engine offsets they are about are in game/layout.h.

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "net/coop_protocol.h"

namespace game {
namespace coop {

// Destruction schedules native work for the object's next tick. Network
// batches must not collapse damage from two host frames into one guest
// frame, or the second call sees a part still marked as pending (+0x1A8).
class ObjectReplayFrames {
public:
    bool CanApply(uint32_t host_frame, uint32_t guest_frame) const {
        return !has_frame_ || host_frame == host_frame_ || guest_frame != guest_frame_;
    }
    void Applied(uint32_t host_frame, uint32_t guest_frame) {
        has_frame_ = true;
        host_frame_ = host_frame;
        guest_frame_ = guest_frame;
    }
    void Reset() { has_frame_ = false; }

private:
    bool has_frame_ = false;
    uint32_t host_frame_ = 0;
    uint32_t guest_frame_ = 0;
};

// The identity of an actor: the engine's own object pair, the generation and
// the type. Every part of it is a property of the engine, so two processes
// that run the same level script agree on it on their own.
//
// The pair at actor+0x08 / actor+0x0C is the key the engine matches objects
// with, the generation at actor+0x374 is the manager's activation counter,
// and the type at actor+0xC4 tells two actors of the same script object apart.
// The group id at actor+0x39C is not part of it: it is 1 for every scripted
// actor.
struct ActorIdentity {
    uint32_t native_a = 0;    // actor+0x08
    uint32_t native_b = 0;    // actor+0x0C
    uint32_t generation = 0;  // actor+0x374
    uint16_t type = 0;        // actor+0xC4
    // Where the actor is, so a second chance can be made when the
    // generations do not line up.
    float pos[3] = {0.0f, 0.0f, 0.0f};

    bool operator==(const ActorIdentity& other) const {
        return native_a == other.native_a && native_b == other.native_b && generation == other.generation &&
               type == other.type;
    }
    bool operator!=(const ActorIdentity& other) const { return !(*this == other); }
};

// The identity of an actor of a snapshot.
inline ActorIdentity IdentityOf(const net::coop::ActorState& state) {
    ActorIdentity identity;
    identity.native_a = state.native_a;
    identity.native_b = state.native_b;
    identity.generation = state.generation;
    identity.type = state.type;
    identity.pos[0] = state.pos[0];
    identity.pos[1] = state.pos[1];
    identity.pos[2] = state.pos[2];
    return identity;
}

// How far apart two actors of the same script object may be and still be
// taken for the same actor. The two copies of the level are a hundred
// milliseconds apart, so a few metres is the order of the difference.
constexpr float kPairDistance = 16.0f;  // the square of four metres

// The distance between two positions.
inline float Distance(const float* a, const float* b) {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

// The index of the actor of the snapshot with this identity, or -1.
inline int FindSnapshotActor(const net::coop::Snapshot& snapshot, const ActorIdentity& identity) {
    uint32_t count = snapshot.header.actor_count;
    if (count > net::coop::kMaxSnapshotActors) count = net::coop::kMaxSnapshotActors;
    for (uint32_t i = 0; i < count; i++) {
        if (IdentityOf(snapshot.actors[i]) == identity) return static_cast<int>(i);
    }
    return -1;
}

// Pairs the guest's actors with the actors of a snapshot, by identity.
//
// The result has one entry per guest actor: the index of the snapshot actor
// it matches, or -1 when it matches nothing. The number of those -1 is the
// "actors without a pair" the protocol asks to be visible: a silent mismatch
// is the failure that killed the previous attempt.
//
// The snapshot actors the guest does not have are counted apart: they are
// the host's actors the guest has not activated yet, and they are not the
// same thing as a guest actor without a pair.
struct Pairing {
    std::vector<int> guest_to_snapshot;  // one entry per guest actor
    uint32_t paired = 0;
    uint32_t unpaired = 0;      // the guest actors that matched nothing
    uint32_t missing = 0;       // the snapshot actors the guest does not have
    uint32_t by_position = 0;   // the ones that matched by position, not by generation
};

inline Pairing PairActors(const std::vector<ActorIdentity>& guests, const net::coop::Snapshot& snapshot) {
    Pairing pairing;
    pairing.guest_to_snapshot.reserve(guests.size());
    pairing.guest_to_snapshot.assign(guests.size(), -1);

    // The first chance is the whole identity, generation included.
    uint32_t count = snapshot.header.actor_count;
    if (count > net::coop::kMaxSnapshotActors) count = net::coop::kMaxSnapshotActors;
    std::vector<bool> taken(count, false);
    for (size_t i = 0; i < guests.size(); i++) {
        const int index = FindSnapshotActor(snapshot, guests[i]);
        if (index < 0 || taken[static_cast<size_t>(index)]) continue;
        pairing.guest_to_snapshot[i] = index;
        taken[static_cast<size_t>(index)] = true;
        pairing.paired++;
    }

    // The second chance is the script object alone, matched by where the
    // actor is.
    //
    // The generation is the manager's activation counter, and the two
    // processes do not activate the same objects in the same order: the
    // level script reacts to where the player is, and the two players are
    // in different places. The counter is then permuted between them and
    // the whole identity does not line up, even though it is the same
    // actor. The pair at actor+0x08 / actor+0x0C is the engine's own key
    // for the script object, and it does line up; the position tells the
    // two activations of the same object apart.
    for (size_t i = 0; i < guests.size(); i++) {
        if (pairing.guest_to_snapshot[i] >= 0) continue;
        int best = -1;
        float best_distance = 0.0f;
        for (uint32_t j = 0; j < count; j++) {
            if (taken[j]) continue;
            const net::coop::ActorState& candidate = snapshot.actors[j];
            if (candidate.native_a != guests[i].native_a) continue;
            if (candidate.native_b != guests[i].native_b) continue;
            if (candidate.type != guests[i].type) continue;
            const float distance = Distance(guests[i].pos, candidate.pos);
            if (distance > kPairDistance) continue;
            if (best < 0 || distance < best_distance) {
                best = static_cast<int>(j);
                best_distance = distance;
            }
        }
        if (best >= 0) {
            pairing.guest_to_snapshot[i] = best;
            taken[static_cast<size_t>(best)] = true;
            pairing.paired++;
            pairing.by_position++;
        }
    }

    for (size_t i = 0; i < guests.size(); i++) {
        if (pairing.guest_to_snapshot[i] < 0) pairing.unpaired++;
    }
    pairing.missing = count - pairing.paired;
    return pairing;
}

// The order the events have to arrive in.
//
// The session guards the order too, but the world layer keeps its own: the
// engine's damage routine is not safe to run twice for the same hit, and a
// packet that comes back is a packet that arrives again.
enum class EventOrderResult {
    kAccepted,    // the event is the next one
    kStaleEpoch,  // it belongs to a round that is over
    kOutOfOrder,  // it was already applied, or one arrives before another
};

class EventOrder {
public:
    // A new round: the sequence starts again.
    void Reset(uint32_t epoch) {
        epoch_ = epoch;
        last_seq_ = 0;
        has_seq_ = false;
    }

    EventOrderResult Accept(uint32_t epoch, uint32_t seq) {
        if (epoch < epoch_) return EventOrderResult::kStaleEpoch;
        if (epoch > epoch_) Reset(epoch);
        if (has_seq_ && seq <= last_seq_) return EventOrderResult::kOutOfOrder;
        last_seq_ = seq;
        has_seq_ = true;
        return EventOrderResult::kAccepted;
    }

    uint32_t epoch() const { return epoch_; }
    uint32_t last_seq() const { return last_seq_; }
    bool has_seq() const { return has_seq_; }

private:
    uint32_t epoch_ = 0;
    uint32_t last_seq_ = 0;
    bool has_seq_ = false;
};

// What the world layer counted during the round.
//
// Two threads count: the thread that runs the engine counts the events it
// publishes and the damages it replays, and the thread that draws counts
// the snapshots and the pairings. The counters are atomic, so a count is
// never lost between them and neither of them ever reads a torn one.
struct WorldCounters {
    std::atomic<uint32_t> snapshots{0};  // the snapshots the host published
    std::atomic<uint32_t> events{0};     // the events the host published
    std::atomic<uint32_t> unpaired{0};   // the guest actors that matched nothing
    std::atomic<uint32_t> divergent{0};  // the events that arrived out of order or stale
    std::atomic<uint32_t> skipped{0};    // the damages that were not applied
    std::atomic<uint32_t> applied{0};    // the damages that were replayed
    std::atomic<uint32_t> adopted{0};    // the activations the guest took the host's generation of

    // A new round: the counters start again.
    void Reset() {
        snapshots = 0;
        events = 0;
        unpaired = 0;
        divergent = 0;
        skipped = 0;
        applied = 0;
        adopted = 0;
    }
};

// The activation of an actor.
//
// The descriptor of an activation is a unit of the level: a place in the
// manager's table of units. The two processes load the same level, so the
// table is in the same place in the two, and the place of the descriptor is
// what travels - not the address, which is only true inside one process.
//
// The numbers here are the mirror of the ones in game/layout.h; the world
// layer checks that they are the same when it is built.
constexpr uint32_t kUnitTableOffset = 0x7A20;
constexpr uint32_t kUnitStride = 0x40;
constexpr uint32_t kManagerSize = 0x8540;

// Is this offset a place in the manager's table of units?
inline bool IsUnitDescriptor(int32_t offset) {
    if (offset < 0) return false;
    const uint32_t place = static_cast<uint32_t>(offset);
    if (place < kUnitTableOffset) return false;
    if (place >= kManagerSize) return false;
    return (place - kUnitTableOffset) % kUnitStride == 0;
}

// What the guest does with an activation the host sent.
enum class ActivationAction {
    kAdopt,   // the guest has the actor and takes the host's generation
    kWait,    // the guest's own level script will activate the object
    kReject,  // the descriptor is not a place the guest can have
};

// The guest's own activations of one object of the level, and the ones the
// host published.
//
// The host activates the same object of the level more than once - the level
// script brings it back - so the generations of the host are a queue, in the
// order the host made them. The guest's own level script activates the
// object too, and each of its actors takes the generation of the host that
// goes with it.
struct ActivationLedger {
    std::vector<uint32_t> generations;  // the host's, in order
    uint32_t own = 0;  // the activations of the guest's own script with no
                       // generation of the host to go with them
};

// The decision the guest makes with an activation.
//
// The guest is never a source: it activates what the host named, and only
// that. When the guest's own script was ahead of the host - it activated the
// object before the host's word came - the guest's actor takes the host's
// generation, so the two sides agree on which actor is which. Otherwise the
// generation waits for the actor the guest's script will make.
inline ActivationAction DecideActivation(const net::coop::EventState& state, const ActivationLedger& ledger,
                                         bool has_the_actor) {
    if (!IsUnitDescriptor(state.activation.descriptor_offset)) return ActivationAction::kReject;
    if (has_the_actor && ledger.generations.empty() && ledger.own > 0) return ActivationAction::kAdopt;
    return ActivationAction::kWait;
}

// The guest's own script activated an object of the level: it takes the
// generation of the host that goes with it, if there is one.
//
// It returns true when a generation of the host was taken. When there is
// none, the actor keeps the generation of the guest's own counter, and the
// host's word for it will be adopted when it comes.
inline bool TakeGeneration(ActivationLedger* ledger, uint32_t* generation) {
    if (!ledger) return false;
    if (ledger->generations.empty()) {
        ledger->own++;
        return false;
    }
    *generation = ledger->generations.front();
    ledger->generations.erase(ledger->generations.begin());
    return true;
}

// The partner of the host: the pose the host owns.
//
// The partner is a kinematic participant. It is not an actor of the engine,
// it does not collide, the manager of the actors does not know it and the
// script of the level does not see it. The host integrates the intent of
// the guest into this pose and publishes it; the body of the guest follows
// that pose and nothing else.

// The calibration of the intent of the guest.
//
// Every number here says where it comes from. A number that nobody can
// trace is a number that nobody can fix.

// The pad at a full push. The engine's axis pipeline clamps the axes of the
// pad to the 16 bit range (generated/game/x86_recomp.13.cpp:894C5-894DA) and
// the wire maps -32767..32767 to -1..1 (src/net/coop_protocol.h:30-35).
constexpr float kAxisFull = 32767.0f;

// The wire units a mouse count. The look comes in fixed point
// (src/game/multiplayer.cpp:28).
constexpr float kLookWireScale = 64.0f;

// The degrees a mouse count is worth at the sensitivity 1.
//
// This one is the recompilation's own, not a constant of the engine: the
// engine of the Xbox had no mouse, and the recompilation added one
// (src/game/mouse.cpp:32). The sensitivity and the inversion are already in
// the counts that the guest sends, so the host applies only this and never
// the sensitivity a second time (src/net/coop_protocol.h:30-35).
//
// The engine multiplies the delta of the mouse by the zoom of the aim
// (generated/game/x86_recomp.46.cpp:14703-14716) and the host does not know
// the zoom of the partner, so the pose uses the scale of one: the look of a
// partner that is aiming turns a little faster than the engine would turn
// it.
constexpr float kLookDegreesPerCount = 0.05f;

// The pitch of the controller is clamped by the engine to these degrees:
// 0x002888C8 is 70.0 and 0x00295E38 is -70.0
// (generated/game/x86_recomp.46.cpp:14981, :14999 and :15002; the caller
// checks the same pair at generated/game/x86_recomp.52.cpp:9939 and :9947).
constexpr float kPitchLimit = 70.0f;

// The yaw of the controller is wrapped by the engine into these degrees:
// 0x00295C9C is 180.0, 0x00295E34 is -180.0 and 0x00295DF0 is 360.0
// (generated/game/x86_recomp.46.cpp:15011-15045).
constexpr float kYawLimit = 180.0f;
constexpr float kYawPeriod = 360.0f;

// The speed of the partner at a full stick, in units a second.
//
// PROVISIONAL. This is not a constant of the engine that was measured: the
// code that turns the pad into the protagonist's velocity was not found in
// the recompiled image, so the number is what the project measured about
// the characters of the game instead. The animation probe measured a
// character walking at 0.208 units a frame
// (.agents/teamwork/coop/anim/STATE_TABLE.md) and the game runs at 30
// frames a second (src/game/coop_world.cpp:65-67), so a character walks at
// 6.24 units a second. The fastest a character was measured to go is 0.65
// units a frame, 19.5 units a second, which is the bound the body of the
// partner already uses (src/game/coop_body.cpp:157-161).
//
// The number has the order of magnitude of the walk, which is what the
// speed of the pose is for: the anim set reads it to choose the clip of the
// walk. It has to be replaced when the movement of the engine is found.
constexpr float kFullSpeed = 6.24f;

// The speed above which a character walks. The engine reads the speed of the
// actor and compares it with 0.001 to decide that it walks
// (0x00295CE4, .agents/teamwork/coop/LAYOUT.md).
constexpr float kWalkThreshold = 0.001f;

// The degrees to radians.
constexpr float kDegreesToRadians = 0.017453292519943295f;

// Below this the stick is at rest.
constexpr float kEpsilon = 1e-6f;

// The intent of the guest, as the host drained it.
struct Intent {
    // The axes of the pad, -1..1. The path of the keyboard of the
    // recompilation defines the right and the front as positive
    // (src/common/mouse_keyboard.cpp:561-562); the polarity of a physical
    // pad is not confirmed by the polling code, so the host follows the
    // keyboard.
    float move_x = 0.0f;
    float move_y = 0.0f;
    // The delta of the mouse since the last sample, in counts. The
    // sensitivity and the inversion of the sender are already in it, so the
    // host does not apply them again. It is a delta, not a state: it is
    // applied once, when the input arrives.
    float look_x = 0.0f;
    float look_y = 0.0f;
    // The buttons the guest holds.
    uint16_t held_buttons = 0;
};

// The intent of the guest, as it is on the wire.
//
// The axes of the pad are the raw values of the control, -32767..32767, and
// the look comes in fixed point, 64 wire units a count
// (src/net/coop_protocol.h:30-35, src/game/multiplayer.cpp:28).
inline Intent IntentOf(const net::coop::PlayerInputState& input) {
    Intent intent;
    intent.move_x = static_cast<float>(input.move_x) / kAxisFull;
    intent.move_y = static_cast<float>(input.move_y) / kAxisFull;
    intent.look_x = static_cast<float>(input.look_x) / kLookWireScale;
    intent.look_y = static_cast<float>(input.look_y) / kLookWireScale;
    intent.held_buttons = input.held_buttons;
    return intent;
}

// The reference of the heading of the world: the front of a character that
// has the yaw of the reference.
//
// The world layer takes it from the engine's own player, so the direction
// of the partner is the direction the engine would give to that player.
struct Heading {
    float forward[3] = {0.0f, 0.0f, 1.0f};
    float yaw = 0.0f;
};

// The pose of the partner, as the host owns it.
struct PartnerPose {
    // The feet of the partner, in the world of the host.
    float position[3] = {0.0f, 0.0f, 0.0f};
    // The heading of the partner, in the convention of the engine: the yaw
    // is in degrees and the left is positive, the pitch is in degrees and
    // the down is positive (src/game/mouse.cpp:30-32).
    float yaw = 0.0f;
    float pitch = 0.0f;
    // The speed of the partner, in units a second, for the clip of the walk.
    float speed = 0.0f;
    // The flags: the same bits as net::PlayerStateData::flags
    // (src/net/network.h:69).
    uint32_t flags = 0;
};

// The flags of the pose: the same bits as net::PlayerStateData::flags.
constexpr uint32_t kPoseFiring = 1u << 0;
constexpr uint32_t kPoseAiming = 1u << 1;
constexpr uint32_t kPoseCrouching = 1u << 2;
constexpr uint32_t kPoseMoving = 1u << 4;

// The yaw of the engine stays between these two degrees.
inline float WrapYaw(float yaw) {
    while (yaw > kYawLimit) yaw -= kYawPeriod;
    while (yaw < -kYawLimit) yaw += kYawPeriod;
    return yaw;
}

// The front of a character with a heading.
//
// The yaw of the engine is a heading with the left positive: the mouse
// lowers it when the mouse goes to the right (src/game/mouse.cpp:91), so a
// bigger yaw is a look to the left. In a world with the up in +Y the left
// of a front is the up crossed with the front, so turning to the left is a
// positive rotation about the up. The front of a heading is therefore the
// reference front turned by the difference of the headings.
inline void HeadingForward(const Heading& heading, float yaw, float out[3]) {
    const float delta = (yaw - heading.yaw) * kDegreesToRadians;
    const float c = std::cos(delta);
    const float s = std::sin(delta);
    // the rotation about +Y: it takes +Z to +X, which is the left of a front
    // at +Z.
    out[0] = heading.forward[0] * c + heading.forward[2] * s;
    out[1] = 0.0f;
    out[2] = -heading.forward[0] * s + heading.forward[2] * c;
}

// The look of the guest turns the pose.
//
// The delta of the mouse is a delta: it is applied once, when the input
// arrives, and not again in the frames that follow. The yaw grows to the
// left and the pitch grows to the down, the way the engine's own mouse
// does (src/game/mouse.cpp:91-92), and the pitch is clamped to the range
// the engine clamps it to.
inline void ApplyLook(PartnerPose* pose, float look_x, float look_y) {
    pose->yaw -= look_x * kLookDegreesPerCount;
    pose->pitch += look_y * kLookDegreesPerCount;
    if (pose->pitch > kPitchLimit) pose->pitch = kPitchLimit;
    if (pose->pitch < -kPitchLimit) pose->pitch = -kPitchLimit;
    pose->yaw = WrapYaw(pose->yaw);
}

// The movement of the partner in one frame.
//
// The stick is a state, not a delta: it is applied every frame, while the
// guest holds it. The vector of the stick is normalized, so a diagonal is
// not faster than the straight line, and its length is capped at one, so a
// stick at the end gives the same speed in any direction. The movement is
// relative to the heading of the partner: the stick is in the frame of the
// character, the right of the character and the front of the character.
inline void ApplyMove(PartnerPose* pose, const Heading& heading, float move_x, float move_y, float dt) {
    pose->speed = 0.0f;
    if (dt <= 0.0f) return;
    const float length = std::sqrt(move_x * move_x + move_y * move_y);
    if (length <= kEpsilon) return;
    // the direction is always the unit vector of the stick, so a stick at
    // half moves at half the speed and not at a quarter of it.
    const float direction = 1.0f / length;
    const float magnitude = length > 1.0f ? 1.0f : length;
    const float right = move_x * direction;
    const float front = move_y * direction;
    float forward[3];
    HeadingForward(heading, pose->yaw, forward);
    // the right of a character is its front turned to the right
    const float right_x = -forward[2];
    const float right_z = forward[0];
    pose->speed = magnitude * kFullSpeed;
    const float step = pose->speed * dt;
    pose->position[0] += (right_x * right + forward[0] * front) * step;
    pose->position[2] += (right_z * right + forward[2] * front) * step;
}

// The host's check of the place the guest reports (docs/COOP-PLANO.md, D1).
//
// The guest owns its movement: its own protagonist walks with the native
// collision of its own copy of the level, and it reports its feet. The host
// does not correct it - there is no rubber band - it only refuses a report
// that no protagonist could have walked to, and holds the last good place
// instead. The refusals are counted, and a run of them is the guest being
// put somewhere else by the game (a checkpoint, a scripted move): after
// kResyncAfter refusals in a row the new place is taken as it is.
//
// The limits are generous on purpose. The walk of the protagonist was
// measured at 4.4 units a second (a 240 s run, docs/COOP-PLANO.md F1); the
// horizontal limit is three times that. The protagonist does not jump, so a
// climb faster than a staircase is refused; a fall is not limited.
struct GuestStepLimits {
    float max_horizontal_speed = 13.0f;  // units a second
    float max_climb_speed = 10.0f;       // units a second, upwards (supports jump velocity)
    float slack = 1.5f;                  // units, for the jitter of the packets
    uint32_t resync_after = 15;          // refusals in a row (~0.5 s at 30 Hz)
};

enum class GuestStep { Accepted, Refused, Resynced };

struct GuestStepState {
    bool placed = false;
    float position[3] = {0.0f, 0.0f, 0.0f};  // the last place the host accepted
    float elapsed = 0.0f;                    // seconds since that place
    uint32_t refused_in_a_row = 0;
};

inline GuestStep CheckGuestStep(GuestStepState* state, const float reported[3], float dt,
                                const GuestStepLimits& limits = {}) {
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(reported[i])) return GuestStep::Refused;
    }
    auto take = [&](GuestStep result) {
        for (int i = 0; i < 3; ++i) state->position[i] = reported[i];
        state->placed = true;
        state->elapsed = 0.0f;
        state->refused_in_a_row = 0;
        return result;
    };
    if (!state->placed) return take(GuestStep::Accepted);
    state->elapsed += dt > 0.0f ? dt : 0.0f;
    const float dx = reported[0] - state->position[0];
    const float dz = reported[2] - state->position[2];
    const float climb = reported[1] - state->position[1];
    const float horizontal = std::sqrt(dx * dx + dz * dz);
    const bool fits = horizontal <= limits.max_horizontal_speed * state->elapsed + limits.slack &&
                      climb <= limits.max_climb_speed * state->elapsed + limits.slack;
    if (fits) return take(GuestStep::Accepted);
    if (++state->refused_in_a_row >= limits.resync_after) return take(GuestStep::Resynced);
    return GuestStep::Refused;
}

// The flags of the pose.
//
// The trigger of the guest is a state, so the flag of the shot says that
// the partner is holding it: the pose is a state and not an event, and an
// edge would be lost by a pose that is published every few frames.
inline uint32_t PoseFlags(uint16_t held_buttons, float speed) {
    uint32_t flags = 0;
    if (held_buttons & net::coop::kInputFire) flags |= kPoseFiring;
    if (held_buttons & net::coop::kInputAim) flags |= kPoseAiming;
    if (held_buttons & net::coop::kInputCrouch) flags |= kPoseCrouching;
    if (speed > kWalkThreshold) flags |= kPoseMoving;
    return flags;
}

// The log vocabulary of the co-op: "coop: <verb> key=value key=value ...".
// The keys are lowercase, there is no space around the "=" and no value
// carries a space, so a strict regular expression can read a line.
inline std::string FormatLog(const char* verb, const std::vector<std::pair<std::string, std::string>>& fields) {
    std::string line = "coop: ";
    line += verb;
    for (const auto& field : fields) {
        line += ' ';
        line += field.first;
        line += '=';
        line += field.second;
    }
    return line;
}

// A number the log can carry: no space, no sign that a parser would trip on.
inline std::string LogNumber(double value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.3f", value);
    return text;
}

}  // namespace coop
}  // namespace game
