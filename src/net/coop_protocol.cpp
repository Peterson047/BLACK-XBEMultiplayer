#include "net/coop_protocol.h"

#include <cstring>

namespace net {
namespace coop {
namespace {

// The packets are packed, so a copy is a copy. The size is checked before
// the copy, so a short buffer is rejected instead of read past.
bool Copy(const void* from, size_t size, uint8_t* out, size_t capacity) {
    if (capacity < size) return false;
    std::memcpy(out, from, size);
    return true;
}

bool Restore(const uint8_t* data, size_t size, void* to, size_t expected) {
    if (size < expected) return false;
    std::memcpy(to, data, expected);
    return true;
}

}  // namespace

size_t EncodeRoom(const Room& room, uint8_t* out, size_t capacity) {
    if (!Copy(&room.state, sizeof(RoomState), out, capacity)) return 0;
    return sizeof(RoomState);
}

bool DecodeRoom(const uint8_t* data, size_t size, Room* out) {
    return Restore(data, size, &out->state, sizeof(RoomState));
}

size_t EncodeReady(const Ready& ready, uint8_t* out, size_t capacity) {
    if (!Copy(&ready.state, sizeof(ReadyState), out, capacity)) return 0;
    return sizeof(ReadyState);
}

bool DecodeReady(const uint8_t* data, size_t size, Ready* out) {
    return Restore(data, size, &out->state, sizeof(ReadyState));
}

// A part of the snapshot. The header says how many actors this datagram has
// and how many the whole snapshot has; a single part is the whole snapshot.
namespace {
bool ValidSnapshotHeader(const SnapshotHeader& header) {
    if (header.actor_count > kMaxActorsPerSnapshot) return false;
    if (header.part_count == 0 || header.part_count > kMaxSnapshotParts) return false;
    if (header.part_index >= header.part_count) return false;
    if (header.total_actors > kMaxSnapshotActors || header.actor_count > header.total_actors) return false;
    if (header.total_actors > size_t(header.part_count) * kMaxActorsPerSnapshot) return false;
    return true;
}
}  // namespace

size_t EncodeSnapshot(const Snapshot& snapshot, uint8_t* out, size_t capacity) {
    SnapshotHeader header = snapshot.header;
    header.version = kSnapshotVersion;
    if (header.part_count == 1 && header.total_actors == 0) header.total_actors = uint16_t(header.actor_count);
    if (!ValidSnapshotHeader(header)) return 0;
    if (!Copy(&header, sizeof(SnapshotHeader), out, capacity)) return 0;
    const size_t actors = static_cast<size_t>(header.actor_count) * kActorStateSize;
    if (!Copy(snapshot.actors, actors, out + sizeof(SnapshotHeader), capacity - sizeof(SnapshotHeader))) return 0;
    return sizeof(SnapshotHeader) + actors;
}

bool DecodeSnapshot(const uint8_t* data, size_t size, Snapshot* out) {
    if (!Restore(data, size, &out->header, sizeof(SnapshotHeader))) return false;
    if (out->header.version != kSnapshotVersion) return false;
    if (!ValidSnapshotHeader(out->header)) return false;
    const size_t actors = static_cast<size_t>(out->header.actor_count) * kActorStateSize;
    if (size < sizeof(SnapshotHeader) + actors) return false;
    std::memcpy(out->actors, data + sizeof(SnapshotHeader), actors);
    return true;
}

size_t EncodeEvent(const Event& event, uint8_t* out, size_t capacity) {
    if (!Copy(&event.state, sizeof(EventState), out, capacity)) return 0;
    return sizeof(EventState);
}

bool DecodeEvent(const uint8_t* data, size_t size, Event* out) {
    return Restore(data, size, &out->state, sizeof(EventState));
}

size_t EncodeAck(const AckState& ack, uint8_t* out, size_t capacity) {
    if (!Copy(&ack, sizeof(AckState), out, capacity)) return 0;
    return sizeof(AckState);
}

bool DecodeAck(const uint8_t* data, size_t size, AckState* out) {
    return Restore(data, size, out, sizeof(AckState));
}

namespace {
bool ValidPlayerInput(const PlayerInputState& state) {
    if (state.session_id == 0 || state.start_epoch == 0 || state.input_seq == 0) return false;
    const int16_t axes[] = {state.move_x, state.move_y, state.look_x, state.look_y};
    for (int16_t axis : axes) if (axis < kInputAxisMin || axis > kInputAxisMax) return false;
    if ((state.held_buttons & static_cast<uint16_t>(~kInputKnownButtons)) != 0) return false;
    if ((state.pressed_buttons & static_cast<uint16_t>(~kInputKnownButtons)) != 0) return false;
    return true;
}
}  // namespace

size_t EncodePlayerInput(const PlayerInput& input, uint8_t* out, size_t capacity) {
    if (!out || capacity < sizeof(PlayerInputState) || !ValidPlayerInput(input.state)) return 0;
    std::memcpy(out, &input.state, sizeof(PlayerInputState));
    return sizeof(PlayerInputState);
}

bool DecodePlayerInput(const uint8_t* data, size_t size, PlayerInput* out) {
    if (!data || !out || size != sizeof(PlayerInputState)) return false;
    PlayerInput decoded{};
    std::memcpy(&decoded.state, data, sizeof(PlayerInputState));
    if (!ValidPlayerInput(decoded.state)) return false;
    *out = decoded;
    return true;
}

// The pose is refused when it is not about this room, not about this round,
// or when it carries a position that is not a position: a NaN or an
// infinity in the pose would travel to the body of the partner and the
// engine would read it as a place.
namespace {

bool Finite(float value) { return value == value && value > -1.0e30f && value < 1.0e30f; }

bool ValidPlayerPose(const PlayerPoseState& state) {
    if (state.session_id == 0 || state.start_epoch == 0 || state.pose_seq == 0) return false;
    // support up to 8 players (player_id 0..7)
    if (state.player_id >= 8) return false;
    for (float coordinate : state.position) {
        if (!Finite(coordinate)) return false;
        if (coordinate < -1.0e6f || coordinate > 1.0e6f) return false;
    }
    if (!Finite(state.yaw) || !Finite(state.pitch) || !Finite(state.speed)) return false;
    if (state.speed < 0.0f || state.speed > 1.0e4f) return false;
    return true;
}

}  // namespace

size_t EncodePlayerPose(const PlayerPose& pose, uint8_t* out, size_t capacity) {
    if (!out || capacity < sizeof(PlayerPoseState) || !ValidPlayerPose(pose.state)) return 0;
    std::memcpy(out, &pose.state, sizeof(PlayerPoseState));
    return sizeof(PlayerPoseState);
}

bool DecodePlayerPose(const uint8_t* data, size_t size, PlayerPose* out) {
    if (!data || !out || size != sizeof(PlayerPoseState)) return false;
    PlayerPose decoded{};
    std::memcpy(&decoded.state, data, sizeof(decoded.state));
    if (!ValidPlayerPose(decoded.state)) return false;
    *out = decoded;
    return true;
}

size_t EncodeInputAccepted(const InputAccepted& accepted, uint8_t* out, size_t capacity) {
    const InputAcceptedState& state = accepted.state;
    if (!out || capacity < sizeof(InputAcceptedState) || state.session_id == 0 || state.start_epoch == 0 ||
        state.accepted_input_seq == 0) return 0;
    std::memcpy(out, &state, sizeof(state));
    return sizeof(state);
}

bool DecodeInputAccepted(const uint8_t* data, size_t size, InputAccepted* out) {
    if (!data || !out || size != sizeof(InputAcceptedState)) return false;
    InputAccepted decoded{};
    std::memcpy(&decoded.state, data, sizeof(decoded.state));
    if (decoded.state.session_id == 0 || decoded.state.start_epoch == 0 || decoded.state.accepted_input_seq == 0)
        return false;
    *out = decoded;
    return true;
}

const ActorState* FindActor(const Snapshot& snapshot, uint32_t native_a, uint32_t native_b, uint32_t generation) {
    for (size_t i = 0; i < snapshot.header.actor_count && i < kMaxSnapshotActors; ++i) {
        const ActorState& actor = snapshot.actors[i];
        if (actor.native_a == native_a && actor.native_b == native_b && actor.generation == generation) return &actor;
    }
    return nullptr;
}

const ActorState* FindActor(const Snapshot& snapshot, uint32_t native_a, uint32_t native_b, uint32_t generation,
                            uint16_t type) {
    for (size_t i = 0; i < snapshot.header.actor_count && i < kMaxSnapshotActors; ++i) {
        const ActorState& actor = snapshot.actors[i];
        if (actor.native_a == native_a && actor.native_b == native_b && actor.generation == generation &&
            actor.type == type) {
            return &actor;
        }
    }
    return nullptr;
}

}  // namespace coop
}  // namespace net
