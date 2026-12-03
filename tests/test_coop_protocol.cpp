// Standalone test of the co-op wire format. No game resources, no network.
// Build: clang++ -std=c++20 -Isrc -Isdk/runtime tests/test_coop_protocol.cpp \
//        src/net/coop_protocol.cpp -o /tmp/test_coop_protocol && /tmp/test_coop_protocol
#include "net/coop_protocol.h"

#include <cmath>
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using namespace net;
using namespace net::coop;

namespace {

[[noreturn]] void Fail(const char* message, int line) {
    throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + message);
}

#define CHECK(expr) do { if (!(expr)) Fail(#expr, __LINE__); } while (false)

ActorState MakeActor(uint32_t a, uint32_t b, uint16_t type, float x) {
    ActorState actor{};
    actor.native_a = a;
    actor.native_b = b;
    actor.generation = 7;
    actor.type = type;
    actor.flags = kActorCrouching;
    actor.pos[0] = x;
    actor.pos[1] = 1.5f;
    actor.pos[2] = -3.25f;
    actor.yaw = 1.25f;
    actor.pitch = -0.5f;
    actor.health = 75.0f;
    return actor;
}

void TestRoomRoundTrip() {
    Room room{};
    room.state.session_id = 0xA1B2C3D4;
    room.state.revision = 42;
    room.state.start_epoch = 7;
    room.state.mission_id = 0;
    room.state.stage_id = 1;
    room.state.phase = static_cast<uint8_t>(Phase::InMission);
    room.state.present_mask = 0b11;
    room.state.ready_mask = 0b01;
    room.state.loaded_mask = 0b11;

    std::vector<uint8_t> buffer(64, 0xAA);
    const size_t written = EncodeRoom(room, buffer.data(), buffer.size());
    CHECK(written == sizeof(RoomState));

    Room decoded{};
    CHECK(DecodeRoom(buffer.data(), written, &decoded));
    CHECK(decoded.state.session_id == room.state.session_id);
    CHECK(decoded.state.revision == room.state.revision);
    CHECK(decoded.state.start_epoch == room.state.start_epoch);
    CHECK(decoded.state.phase == static_cast<uint8_t>(Phase::InMission));
    CHECK(decoded.state.present_mask == 0b11);
    CHECK(decoded.state.loaded_mask == 0b11);

    // A short buffer is refused instead of written past.
    CHECK(EncodeRoom(room, buffer.data(), sizeof(RoomState) - 1) == 0);
    // A short packet is refused instead of read past.
    CHECK(!DecodeRoom(buffer.data(), sizeof(RoomState) - 1, &decoded));
}

void TestSnapshotRoundTrip() {
    Snapshot snapshot{};
    snapshot.header.start_epoch = 3;
    snapshot.header.actor_count = 4;
    snapshot.header.part_index = 0;
    snapshot.header.part_count = 1;
    for (uint32_t i = 0; i < snapshot.header.actor_count; ++i) {
        snapshot.actors[i] = MakeActor(0x1000 + i, 0x2000 + i, 1, static_cast<float>(i) * 2.0f);
    }

    std::vector<uint8_t> buffer(kMaxSnapshotBytes, 0);
    const size_t written = EncodeSnapshot(snapshot, buffer.data(), buffer.size());
    CHECK(written == kSnapshotHeaderSize + 4 * kActorStateSize);
    CHECK(written <= kMaxSnapshotBytes);

    Snapshot decoded{};
    CHECK(DecodeSnapshot(buffer.data(), written, &decoded));
    CHECK(decoded.header.start_epoch == 3);
    CHECK(decoded.header.actor_count == 4);
    for (uint32_t i = 0; i < decoded.header.actor_count; ++i) {
        CHECK(decoded.actors[i].native_a == 0x1000 + i);
        CHECK(decoded.actors[i].native_b == 0x2000 + i);
        CHECK(decoded.actors[i].generation == 7);
        CHECK(decoded.actors[i].type == 1);
        CHECK(decoded.actors[i].flags == kActorCrouching);
        CHECK(decoded.actors[i].pos[0] == static_cast<float>(i) * 2.0f);
        CHECK(decoded.actors[i].pos[2] == -3.25f);
        CHECK(decoded.actors[i].health == 75.0f);
    }

    // The identity of an actor is the native pair plus the generation, so the
    // same actor is found and a different one is not.
    const ActorState* found = FindActor(decoded, 0x1002, 0x2002, 7);
    CHECK(found != nullptr);
    CHECK(found->pos[0] == 4.0f);
    CHECK(FindActor(decoded, 0x1002, 0x2002, 7, 1) != nullptr);
    CHECK(FindActor(decoded, 0x1002, 0x2002, 7, 2) == nullptr);
    // Another activation of the same script object is another actor.
    CHECK(FindActor(decoded, 0x1002, 0x2002, 8) == nullptr);
    CHECK(FindActor(decoded, 0x9999, 0x9999, 7) == nullptr);
}

void TestSnapshotRefusesBadCounts() {
    Snapshot snapshot{};
    snapshot.header.actor_count = 3;
    snapshot.header.part_index = 0;
    snapshot.header.part_count = 1;

    std::vector<uint8_t> buffer(kMaxSnapshotBytes, 0);
    const size_t written = EncodeSnapshot(snapshot, buffer.data(), buffer.size());
    CHECK(written > 0);

    // A packet that claims more actors than it carries is refused.
    Snapshot decoded{};
    CHECK(!DecodeSnapshot(buffer.data(), written - 1, &decoded));

    // A packet that claims more actors than a snapshot can hold is refused.
    Snapshot too_many{};
    too_many.header.actor_count = static_cast<uint32_t>(kMaxActorsPerSnapshot + 1);
    too_many.header.part_index = 0;
    too_many.header.part_count = 1;
    CHECK(EncodeSnapshot(too_many, buffer.data(), buffer.size()) == 0);
    std::vector<uint8_t> forged = buffer;
    std::memcpy(forged.data() + offsetof(SnapshotHeader, actor_count), &too_many.header.actor_count, 4);
    CHECK(!DecodeSnapshot(forged.data(), written, &decoded));

    // A packet with no part is refused: part zero of zero parts is nothing.
    Snapshot no_parts{};
    no_parts.header.actor_count = 0;
    no_parts.header.part_index = 0;
    no_parts.header.part_count = 0;
    CHECK(EncodeSnapshot(no_parts, buffer.data(), buffer.size()) == 0);
    std::memcpy(forged.data() + offsetof(SnapshotHeader, part_count), &no_parts.header.part_count, 1);
    CHECK(!DecodeSnapshot(forged.data(), written, &decoded));

    // A packet whose part index is past its part count is refused too.
    std::memcpy(forged.data() + offsetof(SnapshotHeader, part_count), &too_many.header.part_count, 1);
    forged[8] = 7;  // part_index
    CHECK(!DecodeSnapshot(forged.data(), written, &decoded));
}

void TestFullSnapshotFitsTheDatagram() {
    Snapshot snapshot{};
    snapshot.header.actor_count = static_cast<uint32_t>(kMaxActorsPerSnapshot);
    snapshot.header.part_index = 0;
    snapshot.header.part_count = 1;
    std::vector<uint8_t> buffer(kMaxSnapshotBytes, 0);
    const size_t written = EncodeSnapshot(snapshot, buffer.data(), buffer.size());
    // The snapshot is the payload; the datagram adds the packet header.
    CHECK(written + sizeof(PacketHeader) == kMaxSnapshotBytes);
    // The datagram has to stay inside the path a NAT keeps.
    CHECK(written + sizeof(PacketHeader) < 1200);
}

// The header of the snapshot: the first twelve bytes keep their places, the
// number, the frame and the clock of the host come after them, and the
// version says which layout a datagram has.
void TestSnapshotHeaderLayout() {
    static_assert(sizeof(SnapshotHeader) == kSnapshotHeaderSize, "the header");
    static_assert(offsetof(SnapshotHeader, start_epoch) == 0, "the round");
    static_assert(offsetof(SnapshotHeader, actor_count) == 4, "the count");
    static_assert(offsetof(SnapshotHeader, part_index) == 8, "the part");
    static_assert(offsetof(SnapshotHeader, part_count) == 9, "the parts");
    static_assert(offsetof(SnapshotHeader, sequence) == 12, "the number");
    static_assert(offsetof(SnapshotHeader, host_frame) == 16, "the frame");
    static_assert(offsetof(SnapshotHeader, host_time_ms) == 20, "the clock");
    static_assert(offsetof(SnapshotHeader, total_actors) == 24, "the whole");
    static_assert(sizeof(ActorState) == kActorStateSize, "an actor is 40 bytes");

    Snapshot snapshot{};
    snapshot.header.start_epoch = 3;
    snapshot.header.actor_count = 2;
    snapshot.header.part_count = 1;
    snapshot.header.sequence = 41;
    snapshot.header.host_frame = 9000;
    snapshot.header.host_time_ms = 123456;
    snapshot.actors[0] = MakeActor(1, 2, 3, 4.0f);
    snapshot.actors[1] = MakeActor(5, 6, 7, 8.0f);
    std::vector<uint8_t> buffer(kMaxSnapshotBytes, 0);
    const size_t written = EncodeSnapshot(snapshot, buffer.data(), buffer.size());
    CHECK(written == kSnapshotHeaderSize + 2 * kActorStateSize);
    Snapshot decoded{};
    CHECK(DecodeSnapshot(buffer.data(), written, &decoded));
    CHECK(decoded.header.sequence == 41);
    CHECK(decoded.header.host_frame == 9000);
    CHECK(decoded.header.host_time_ms == 123456);
    CHECK(decoded.header.version == kSnapshotVersion);
    // a single part is the whole snapshot
    CHECK(decoded.header.total_actors == 2);

    // A datagram of another layout is refused, not read with this one.
    std::vector<uint8_t> forged(buffer.begin(), buffer.begin() + written);
    const uint16_t other = kSnapshotVersion + 1;
    std::memcpy(forged.data() + offsetof(SnapshotHeader, version), &other, sizeof(other));
    CHECK(!DecodeSnapshot(forged.data(), forged.size(), &decoded));
}

// The parts of a snapshot of more than one datagram: what each part says
// about the whole has to add up.
void TestSnapshotParts() {
    std::vector<uint8_t> buffer(kMaxSnapshotBytes, 0);
    Snapshot part{};
    part.header.start_epoch = 1;
    part.header.sequence = 5;
    part.header.part_count = 3;
    part.header.part_index = 2;
    part.header.total_actors = 50;
    part.header.actor_count = 2;
    for (uint32_t i = 0; i < 2; ++i) part.actors[i] = MakeActor(48 + i, 0, 1, 0.0f);
    const size_t written = EncodeSnapshot(part, buffer.data(), buffer.size());
    CHECK(written == kSnapshotHeaderSize + 2 * kActorStateSize);
    Snapshot decoded{};
    CHECK(DecodeSnapshot(buffer.data(), written, &decoded));
    CHECK(decoded.header.part_index == 2);
    CHECK(decoded.header.part_count == 3);
    CHECK(decoded.header.total_actors == 50);
    CHECK(decoded.actors[1].native_a == 49);

    // More parts than a world needs, a world bigger than the snapshot holds,
    // a part that has more actors than the whole, and a whole that the parts
    // cannot carry are all refused.
    Snapshot bad = part;
    bad.header.part_count = uint8_t(kMaxSnapshotParts + 1);
    CHECK(EncodeSnapshot(bad, buffer.data(), buffer.size()) == 0);
    bad = part;
    bad.header.total_actors = uint16_t(kMaxSnapshotActors + 1);
    CHECK(EncodeSnapshot(bad, buffer.data(), buffer.size()) == 0);
    bad = part;
    bad.header.total_actors = 1;
    CHECK(EncodeSnapshot(bad, buffer.data(), buffer.size()) == 0);
    bad = part;
    bad.header.part_count = 2;
    bad.header.part_index = 1;
    CHECK(EncodeSnapshot(bad, buffer.data(), buffer.size()) == 0);  // 50 actors do not fit 2 parts of 24

    // The same, forged on the wire after a good encode.
    std::vector<uint8_t> forged(buffer.begin(), buffer.begin() + written);
    const uint16_t huge = uint16_t(kMaxSnapshotActors + 1);
    std::memcpy(forged.data() + offsetof(SnapshotHeader, total_actors), &huge, sizeof(huge));
    CHECK(!DecodeSnapshot(forged.data(), forged.size(), &decoded));

    // The whole world fits the parts.
    CHECK(kMaxSnapshotParts * kMaxActorsPerSnapshot >= kMaxSnapshotActors);
}

void TestEventRoundTrip() {
    Event event{};
    event.state.start_epoch = 2;
    event.state.event_seq = 99;
    event.state.event_type = static_cast<uint8_t>(EventType::ActorDamaged);
    event.state.object_type = 0;
    event.state.native_a = 0xABCD;
    event.state.native_b = 0x1234;
    event.state.generation = 3;
    event.state.value = 25.0f;
    event.state.radius = 0.5f;
    event.state.pos[0] = 1.0f;
    event.state.pos[1] = 2.0f;
    event.state.pos[2] = 3.0f;
    event.state.dir[0] = 0.0f;
    event.state.dir[1] = 0.0f;
    event.state.dir[2] = 1.0f;
    event.state.damage_type = 2;
    event.state.flags = 3;
    event.state.extra = 1;  // the player that caused it
    event.state.event_id = 77;
    std::memcpy(event.state.text[0], "door", 5);
    std::memcpy(event.state.text[1], "museum", 7);
    // The activation of an actor: the place of the descriptor in the table
    // of the units, the value the routine takes in the register, the rest of
    // the arguments and the transform of the spawn.
    event.state.activation.descriptor_offset = 0x7A20 + 35 * 0x40;
    event.state.activation.third = 1;
    event.state.activation.arg6 = 0x97C60000u;
    event.state.activation.arg7 = 0x54461272u;
    event.state.activation.arg8 = 2;
    event.state.activation.arg9 = 1;
    event.state.activation.transform[0] = -79.5f;
    event.state.activation.transform[1] = 0.25f;
    event.state.activation.transform[2] = 15.1f;
    event.state.activation.transform[3] = 3.0f;

    std::vector<uint8_t> buffer(sizeof(EventState) + 64, 0);
    const size_t written = EncodeEvent(event, buffer.data(), buffer.size());
    CHECK(written == sizeof(EventState));

    Event decoded{};
    CHECK(DecodeEvent(buffer.data(), written, &decoded));
    CHECK(decoded.state.event_seq == 99);
    CHECK(decoded.state.event_type == static_cast<uint8_t>(EventType::ActorDamaged));
    CHECK(decoded.state.native_a == 0xABCD);
    CHECK(decoded.state.generation == 3);
    CHECK(decoded.state.value == 25.0f);
    CHECK(decoded.state.radius == 0.5f);
    CHECK(decoded.state.pos[2] == 3.0f);
    CHECK(decoded.state.dir[2] == 1.0f);
    CHECK(decoded.state.damage_type == 2);
    CHECK(decoded.state.flags == 3);
    CHECK(decoded.state.extra == 1);
    CHECK(decoded.state.event_id == 77);
    CHECK(std::string(decoded.state.text[0]) == "door");
    CHECK(std::string(decoded.state.text[1]) == "museum");
    // The activation travels whole.
    CHECK(decoded.state.activation.descriptor_offset == 0x7A20 + 35 * 0x40);
    CHECK(decoded.state.activation.third == 1);
    CHECK(decoded.state.activation.arg6 == 0x97C60000u);
    CHECK(decoded.state.activation.arg7 == 0x54461272u);
    CHECK(decoded.state.activation.arg8 == 2);
    CHECK(decoded.state.activation.arg9 == 1);
    CHECK(decoded.state.activation.transform[0] == -79.5f);
    CHECK(decoded.state.activation.transform[3] == 3.0f);
}

// The event of an activation has to stay inside the path a NAT keeps: the
// datagram is the payload plus the header of the packet.
void TestEventFitsTheDatagram() {
    Event event{};
    event.state.event_type = static_cast<uint8_t>(EventType::ActorActivated);
    event.state.activation.descriptor_offset = 0x7A20;
    std::vector<uint8_t> buffer(sizeof(EventState) + 64, 0);
    const size_t written = EncodeEvent(event, buffer.data(), buffer.size());
    CHECK(written == sizeof(EventState));
    CHECK(written + sizeof(PacketHeader) < 1200);
    // A short buffer is refused instead of written past.
    CHECK(EncodeEvent(event, buffer.data(), sizeof(EventState) - 1) == 0);
}

// The request of soldiers of the host rides in the text of the event, so the
// places of the other fields do not move, and it arrives whole.
void TestScriptSpawnRoundTrip() {
    CHECK(static_cast<int>(EventType::ScriptSpawn) == 14);
    CHECK(static_cast<int>(EventType::ObjectHitIntent) == 15);
    CHECK(static_cast<int>(EventType::Destruction) == 7);
    CHECK(static_cast<int>(EventType::ScriptSignal) == 16);
    CHECK(static_cast<int>(EventType::TriggerIntent) == 17);
    ScriptSpawnState spawn{};
    spawn.kind = static_cast<uint8_t>(ScriptSpawnKind::kGroup);
    spawn.count = 2;
    spawn.object = 0x81603200u;
    spawn.fingerprint[0] = 0x816B3B50u;
    spawn.fingerprint[1] = 1;
    spawn.actors[0] = {2812280832u, 3100139808u, 2, 0};
    spawn.actors[1] = {3447717888u, 3099691497u, 3, 1};
    Event event{};
    event.state.event_type = static_cast<uint8_t>(EventType::ScriptSpawn);
    std::memcpy(event.state.text, &spawn, sizeof(spawn));

    std::vector<uint8_t> buffer(sizeof(EventState) + 64, 0);
    const size_t written = EncodeEvent(event, buffer.data(), buffer.size());
    CHECK(written == sizeof(EventState));
    Event decoded{};
    CHECK(DecodeEvent(buffer.data(), written, &decoded));
    ScriptSpawnState back{};
    std::memcpy(&back, decoded.state.text, sizeof(back));
    CHECK(back.kind == static_cast<uint8_t>(ScriptSpawnKind::kGroup));
    CHECK(back.count == 2);
    CHECK(back.object == 0x81603200u);
    CHECK(back.fingerprint[0] == 0x816B3B50u && back.fingerprint[1] == 1);
    CHECK(back.actors[1].native_a == 3447717888u && back.actors[1].generation == 3 && back.actors[1].slot == 1);
}

void TestReadyAndAck() {
    Ready ready{};
    ready.state.start_epoch = 5;
    ready.state.ready = 1;
    ready.state.loaded = 0;
    std::vector<uint8_t> buffer(16, 0);
    const size_t written = EncodeReady(ready, buffer.data(), buffer.size());
    Ready decoded_ready{};
    CHECK(DecodeReady(buffer.data(), written, &decoded_ready));
    CHECK(decoded_ready.state.ready == 1);
    CHECK(decoded_ready.state.loaded == 0);
    CHECK(decoded_ready.state.start_epoch == 5);

    AckState ack{};
    ack.start_epoch = 5;
    ack.event_seq = 1234;
    const size_t ack_written = EncodeAck(ack, buffer.data(), buffer.size());
    AckState decoded_ack{};
    CHECK(DecodeAck(buffer.data(), ack_written, &decoded_ack));
    CHECK(decoded_ack.event_seq == 1234);
    CHECK(decoded_ack.start_epoch == 5);
}

void TestPlayerInputRoundTripAndValidation() {
    PlayerInput input{};
    input.state.session_id = 0xA1B2C3D4;
    input.state.start_epoch = 9;
    input.state.input_seq = 123;
    input.state.client_tick = 0;  // valid before the guest clock starts
    input.state.move_x = kInputAxisMin;
    input.state.move_y = kInputAxisMax;
    input.state.look_x = -16384;
    input.state.look_y = 8192;
    input.state.held_buttons = kInputAim | kInputCrouch;
    input.state.pressed_buttons = kInputFire | kInputUse;

    std::vector<uint8_t> buffer(sizeof(PlayerInputState) + 1, 0xCC);
    const size_t written = EncodePlayerInput(input, buffer.data(), buffer.size());
    CHECK(written == sizeof(PlayerInputState));
    CHECK(written == 28);

    PlayerInput decoded{};
    CHECK(DecodePlayerInput(buffer.data(), written, &decoded));
    CHECK(decoded.state.session_id == 0xA1B2C3D4);
    CHECK(decoded.state.start_epoch == 9);
    CHECK(decoded.state.input_seq == 123);
    CHECK(decoded.state.client_tick == 0);
    CHECK(decoded.state.move_x == kInputAxisMin);
    CHECK(decoded.state.move_y == kInputAxisMax);
    CHECK(decoded.state.look_x == -16384);
    CHECK(decoded.state.look_y == 8192);
    CHECK(decoded.state.held_buttons == (kInputAim | kInputCrouch));
    CHECK(decoded.state.pressed_buttons == (kInputFire | kInputUse));

    // Exact framing rejects both truncation and trailing bytes.
    CHECK(!DecodePlayerInput(buffer.data(), written - 1, &decoded));
    CHECK(!DecodePlayerInput(buffer.data(), written + 1, &decoded));
    CHECK(EncodePlayerInput(input, buffer.data(), written - 1) == 0);
    CHECK(EncodePlayerInput(input, nullptr, buffer.size()) == 0);
    CHECK(!DecodePlayerInput(nullptr, written, &decoded));
    CHECK(!DecodePlayerInput(buffer.data(), written, nullptr));

    PlayerInput invalid = input;
    invalid.state.session_id = 0;
    CHECK(EncodePlayerInput(invalid, buffer.data(), buffer.size()) == 0);
    invalid = input;
    invalid.state.start_epoch = 0;
    CHECK(EncodePlayerInput(invalid, buffer.data(), buffer.size()) == 0);
    invalid = input;
    invalid.state.input_seq = 0;
    CHECK(EncodePlayerInput(invalid, buffer.data(), buffer.size()) == 0);
    invalid = input;
    invalid.state.move_x = std::numeric_limits<int16_t>::min();
    CHECK(EncodePlayerInput(invalid, buffer.data(), buffer.size()) == 0);
    invalid = input;
    invalid.state.held_buttons = 1u << 15;
    CHECK(EncodePlayerInput(invalid, buffer.data(), buffer.size()) == 0);
    invalid = input;
    invalid.state.pressed_buttons = 1u << 9;
    CHECK(EncodePlayerInput(invalid, buffer.data(), buffer.size()) == 0);

    // The decoder independently rejects forged reserved values and flags.
    auto forged = std::vector<uint8_t>(buffer.begin(), buffer.begin() + written);
    const int16_t reserved_axis = std::numeric_limits<int16_t>::min();
    std::memcpy(forged.data() + offsetof(PlayerInputState, look_y), &reserved_axis, sizeof(reserved_axis));
    CHECK(!DecodePlayerInput(forged.data(), forged.size(), &decoded));
    forged.assign(buffer.begin(), buffer.begin() + written);
    const uint16_t reserved_button = 1u << 12;
    std::memcpy(forged.data() + offsetof(PlayerInputState, held_buttons), &reserved_button, sizeof(reserved_button));
    CHECK(!DecodePlayerInput(forged.data(), forged.size(), &decoded));
    forged.assign(buffer.begin(), buffer.begin() + written);
    std::memcpy(forged.data() + offsetof(PlayerInputState, pressed_buttons), &reserved_button, sizeof(reserved_button));
    CHECK(!DecodePlayerInput(forged.data(), forged.size(), &decoded));
    forged.assign(buffer.begin(), buffer.begin() + written);
    const uint32_t zero = 0;
    std::memcpy(forged.data() + offsetof(PlayerInputState, session_id), &zero, sizeof(zero));
    CHECK(!DecodePlayerInput(forged.data(), forged.size(), &decoded));
    forged.assign(buffer.begin(), buffer.begin() + written);
    std::memcpy(forged.data() + offsetof(PlayerInputState, input_seq), &zero, sizeof(zero));
    CHECK(!DecodePlayerInput(forged.data(), forged.size(), &decoded));
}

void TestInputAcceptedRoundTripAndValidation() {
    InputAccepted accepted{};
    accepted.state.session_id = 0x10203040;
    accepted.state.start_epoch = 9;
    accepted.state.accepted_input_seq = 77;
    accepted.state.host_frame = 0;  // zero is a valid engine frame
    std::vector<uint8_t> bytes(sizeof(InputAcceptedState), 0xCC);
    const size_t written = EncodeInputAccepted(accepted, bytes.data(), bytes.size());
    CHECK(written == sizeof(InputAcceptedState));
    InputAccepted decoded{};
    CHECK(DecodeInputAccepted(bytes.data(), written, &decoded));
    CHECK(decoded.state.session_id == accepted.state.session_id);
    CHECK(decoded.state.start_epoch == accepted.state.start_epoch);
    CHECK(decoded.state.accepted_input_seq == accepted.state.accepted_input_seq);
    CHECK(decoded.state.host_frame == 0);
    CHECK(EncodeInputAccepted(accepted, bytes.data(), written - 1) == 0);
    CHECK(!DecodeInputAccepted(bytes.data(), written - 1, &decoded));
    CHECK(!DecodeInputAccepted(bytes.data(), written + 1, &decoded));

    accepted.state.session_id = 0;
    CHECK(EncodeInputAccepted(accepted, bytes.data(), bytes.size()) == 0);
    accepted.state.session_id = 1;
    accepted.state.start_epoch = 0;
    CHECK(EncodeInputAccepted(accepted, bytes.data(), bytes.size()) == 0);
    accepted.state.start_epoch = 1;
    accepted.state.accepted_input_seq = 0;
    CHECK(EncodeInputAccepted(accepted, bytes.data(), bytes.size()) == 0);
}

void TestPlayerPoseRoundTripAndValidation() {
    PlayerPose pose{};
    pose.state.session_id = 0x10203040;
    pose.state.start_epoch = 9;
    pose.state.pose_seq = 77;
    pose.state.host_frame = 1234;
    pose.state.position[0] = 1.5f;
    pose.state.position[1] = -2.25f;
    pose.state.position[2] = 3.0f;
    pose.state.yaw = 0.5f;
    pose.state.pitch = -0.25f;
    pose.state.speed = 4.5f;
    pose.state.flags = 0x5;

    std::vector<uint8_t> bytes(sizeof(PlayerPoseState), 0xCC);
    const size_t written = EncodePlayerPose(pose, bytes.data(), bytes.size());
    CHECK(written == sizeof(PlayerPoseState));
    PlayerPose decoded{};
    CHECK(DecodePlayerPose(bytes.data(), written, &decoded));
    CHECK(decoded.state.session_id == pose.state.session_id);
    CHECK(decoded.state.start_epoch == pose.state.start_epoch);
    CHECK(decoded.state.pose_seq == pose.state.pose_seq);
    CHECK(decoded.state.host_frame == pose.state.host_frame);
    CHECK(decoded.state.position[0] == 1.5f);
    CHECK(decoded.state.position[1] == -2.25f);
    CHECK(decoded.state.position[2] == 3.0f);
    CHECK(decoded.state.yaw == 0.5f);
    CHECK(decoded.state.pitch == -0.25f);
    CHECK(decoded.state.speed == 4.5f);
    CHECK(decoded.state.flags == 0x5);

    // the framing is exact, in both directions
    CHECK(EncodePlayerPose(pose, bytes.data(), written - 1) == 0);
    CHECK(!DecodePlayerPose(bytes.data(), written - 1, &decoded));
    CHECK(!DecodePlayerPose(bytes.data(), written + 1, &decoded));

    // the pose is refused when it is not about a room and a round
    pose.state.session_id = 0;
    CHECK(EncodePlayerPose(pose, bytes.data(), bytes.size()) == 0);
    pose.state.session_id = 1;
    pose.state.start_epoch = 0;
    CHECK(EncodePlayerPose(pose, bytes.data(), bytes.size()) == 0);
    pose.state.start_epoch = 1;
    pose.state.pose_seq = 0;
    CHECK(EncodePlayerPose(pose, bytes.data(), bytes.size()) == 0);

    // a position that is not a position would travel to the body of the
    // partner, and the engine would read it as a place
    pose.state.pose_seq = 1;
    pose.state.position[0] = std::nanf("");
    CHECK(EncodePlayerPose(pose, bytes.data(), bytes.size()) == 0);
    pose.state.position[0] = 1.0e30f;
    CHECK(EncodePlayerPose(pose, bytes.data(), bytes.size()) == 0);
    pose.state.position[0] = 1.0f;
    pose.state.speed = -1.0f;
    CHECK(EncodePlayerPose(pose, bytes.data(), bytes.size()) == 0);
    pose.state.speed = 1.0f;
    CHECK(EncodePlayerPose(pose, bytes.data(), bytes.size()) == sizeof(PlayerPoseState));
}

void TestMessageTypesAreDistinct() {
    // The co-op types were appended, so the old ones kept their numbers.
    CHECK(static_cast<int>(MsgType::Ping) == 0);
    CHECK(static_cast<int>(MsgType::Chat) == 8);
    CHECK(static_cast<int>(MsgType::CoopRoom) == 9);
    CHECK(static_cast<int>(MsgType::CoopReady) == 10);
    CHECK(static_cast<int>(MsgType::CoopSnapshot) == 11);
    CHECK(static_cast<int>(MsgType::CoopEvent) == 12);
    CHECK(static_cast<int>(MsgType::CoopAck) == 13);
    CHECK(static_cast<int>(MsgType::CoopCommand) == 14);
    CHECK(static_cast<int>(MsgType::CoopInput) == 15);
    CHECK(static_cast<int>(MsgType::CoopInputAccepted) == 16);
    CHECK(static_cast<int>(MsgType::CoopPose) == 17);
    CHECK(static_cast<int>(MsgType::CoopWorld) == 18);
}

}  // namespace

int main() {
    // The guest's first ready datagram can be lost while the host starts solo.
    CHECK(NeedsLoadedAcknowledgement(Phase::Loading, 1, 1));
    CHECK(NeedsLoadedAcknowledgement(Phase::InMission, 1, 1));
    CHECK(!NeedsLoadedAcknowledgement(Phase::InMission, 1, 3));
    CHECK(!NeedsLoadedAcknowledgement(Phase::Ended, 1, 1));
    CHECK(!NeedsLoadedAcknowledgement(Phase::InMission, 255, 1));
    TestRoomRoundTrip();
    TestSnapshotRoundTrip();
    TestSnapshotRefusesBadCounts();
    TestFullSnapshotFitsTheDatagram();
    TestSnapshotHeaderLayout();
    TestSnapshotParts();
    TestEventRoundTrip();
    TestEventFitsTheDatagram();
    TestScriptSpawnRoundTrip();
    TestReadyAndAck();
    TestPlayerInputRoundTripAndValidation();
    TestInputAcceptedRoundTripAndValidation();
    TestPlayerPoseRoundTripAndValidation();
    TestMessageTypesAreDistinct();
    puts("coop protocol test passed");
    return 0;
}
