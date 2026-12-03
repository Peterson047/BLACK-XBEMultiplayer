// Standalone test of the pure part of the co-op world layer. No game
// resources, no guest memory, no network.
//
// The world layer itself reads and writes the engine's memory, so it can only
// be exercised with the game running. The decisions it makes - which actor is
// which, which actor of a snapshot pairs with which actor of the guest, how
// many actors have no pair, whether an event still arrives in order - are
// pure and live in game/coop_world_pure.h, which is what this test uses.
//
// Build: clang++ -std=c++20 -Isrc -Isdk/runtime tests/test_coop_world.cpp \
//        -o /tmp/test_coop_world && /tmp/test_coop_world
#include "mp_world_pure.h"

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using game::coop::ActorIdentity;
using game::coop::EventOrder;
using game::coop::EventOrderResult;
using game::coop::FormatLog;
using game::coop::IdentityOf;
using game::coop::PairActors;
using net::coop::ActorState;
using net::coop::Snapshot;

namespace {

[[noreturn]] void Fail(const char* message, int line) {
    throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + message);
}

#define CHECK(expr) do { if (!(expr)) Fail(#expr, __LINE__); } while (false)

ActorState MakeActor(uint32_t a, uint32_t b, uint32_t generation, uint16_t type) {
    ActorState actor{};
    actor.native_a = a;
    actor.native_b = b;
    actor.generation = generation;
    actor.type = type;
    actor.pos[0] = 1.0f;
    actor.pos[1] = 2.0f;
    actor.pos[2] = 3.0f;
    actor.yaw = 0.5f;
    actor.pitch = -0.25f;
    actor.health = 100.0f;
    return actor;
}

Snapshot MakeSnapshot(const std::vector<ActorState>& actors) {
    Snapshot snapshot{};
    snapshot.header.start_epoch = 3;
    snapshot.header.actor_count = static_cast<uint32_t>(actors.size());
    for (size_t i = 0; i < actors.size(); i++) snapshot.actors[i] = actors[i];
    return snapshot;
}

// The identity is the engine's own: the object pair, the generation and the
// type. Two of them are only the same when all four parts are.
void TestIdentityComparison() {
    ActorIdentity first{0x11112222, 0x33334444, 5, 1};
    ActorIdentity same{0x11112222, 0x33334444, 5, 1};
    CHECK(first == same);
    CHECK(!(first != same));

    // A different generation is a different actor: the same script object
    // activated again.
    ActorIdentity other_generation{0x11112222, 0x33334444, 6, 1};
    CHECK(first != other_generation);

    // The same generation with a different type is a different actor too.
    ActorIdentity other_type{0x11112222, 0x33334444, 5, 2};
    CHECK(first != other_type);

    // The pair alone is not the identity.
    ActorIdentity other_pair{0x11112222, 0x33335555, 5, 1};
    CHECK(first != other_pair);

    // The identity of an actor of a snapshot is the same thing.
    ActorState state = MakeActor(0x11112222, 0x33334444, 5, 1);
    CHECK(IdentityOf(state) == first);
}

// The pairing matches the actors of the guest with the actors of the
// snapshot, and counts the ones that match nothing.
void TestPairing() {
    Snapshot snapshot = MakeSnapshot({MakeActor(1, 2, 5, 1), MakeActor(3, 4, 6, 1), MakeActor(5, 6, 7, 1)});
    std::vector<ActorIdentity> guests = {
        ActorIdentity{1, 2, 5, 1},
        ActorIdentity{3, 4, 6, 1},
        ActorIdentity{9, 9, 9, 1},  // the guest has an actor the host does not
    };
    auto pairing = PairActors(guests, snapshot);
    CHECK(pairing.guest_to_snapshot.size() == 3);
    CHECK(pairing.guest_to_snapshot[0] == 0);
    CHECK(pairing.guest_to_snapshot[1] == 1);
    CHECK(pairing.guest_to_snapshot[2] == -1);
    CHECK(pairing.paired == 2);
    CHECK(pairing.unpaired == 1);
    // the host's third actor is not on the guest: that is counted apart
    CHECK(pairing.missing == 1);

    // An actor of another type is not a match: the type is part of the
    // identity and nothing can rescue it.
    std::vector<ActorIdentity> wrong = {
        ActorIdentity{1, 2, 5, 7},
        ActorIdentity{3, 4, 6, 7},
    };
    auto unmatched = PairActors(wrong, snapshot);
    CHECK(unmatched.paired == 0);
    CHECK(unmatched.unpaired == 2);
    CHECK(unmatched.missing == 3);

    // The same script object, activated in another order on the other side,
    // is the same actor: the generation is the manager's activation counter
    // and the two processes do not count in the same order, so the pair and
    // the position are what is left.
    // The snapshot's actors are all at (1, 2, 3).
    ActorIdentity permuted{1, 2, 99, 1};
    permuted.pos[0] = 1.0f;
    permuted.pos[1] = 2.0f;
    permuted.pos[2] = 3.5f;
    ActorIdentity other{3, 4, 6, 1};
    other.pos[0] = 1.5f;
    other.pos[1] = 2.0f;
    other.pos[2] = 3.0f;
    std::vector<ActorIdentity> shifted = {permuted, other};
    auto by_position = PairActors(shifted, snapshot);
    CHECK(by_position.paired == 2);
    // only the permuted one needed the second chance
    CHECK(by_position.by_position == 1);
    CHECK(by_position.unpaired == 0);

    // The same script object, but far away: that is another actor, and the
    // second chance does not reach it.
    ActorIdentity far = permuted;
    far.pos[0] = 500.0f;
    std::vector<ActorIdentity> distant = {far};
    auto too_far = PairActors(distant, snapshot);
    CHECK(too_far.paired == 0);
    CHECK(too_far.unpaired == 1);
    CHECK(too_far.missing == 3);

    // An empty snapshot leaves every guest actor without a pair.
    auto empty = PairActors(guests, MakeSnapshot({}));
    CHECK(empty.paired == 0);
    CHECK(empty.unpaired == 3);
    CHECK(empty.missing == 0);
}

// The order of the events: a packet of a round that is over is dropped, and
// an event that was already applied is dropped, because the engine's damage
// routine is not safe to run twice.
void TestEventOrder() {
    EventOrder order;
    order.Reset(3);
    CHECK(order.epoch() == 3);
    CHECK(order.Accept(3, 1) == EventOrderResult::kAccepted);
    CHECK(order.Accept(3, 2) == EventOrderResult::kAccepted);
    CHECK(order.last_seq() == 2);

    // the same event again
    CHECK(order.Accept(3, 2) == EventOrderResult::kOutOfOrder);
    CHECK(order.Accept(3, 1) == EventOrderResult::kOutOfOrder);
    // and the order did not move
    CHECK(order.last_seq() == 2);

    // a round that is over
    CHECK(order.Accept(2, 9) == EventOrderResult::kStaleEpoch);
    CHECK(order.epoch() == 3);
    CHECK(order.last_seq() == 2);

    // a new round starts the sequence again
    CHECK(order.Accept(4, 1) == EventOrderResult::kAccepted);
    CHECK(order.epoch() == 4);
    CHECK(order.last_seq() == 1);
    CHECK(order.Accept(4, 1) == EventOrderResult::kOutOfOrder);
    CHECK(order.Accept(3, 5) == EventOrderResult::kStaleEpoch);
}

// The activation of an actor.
//
// The descriptor of an activation is a unit of the level: a place in the
// manager's table of units. The two processes load the same level, so the
// place is the same in the two, and the place travels instead of the
// address, which is only true inside one process.
void TestActivationDescriptor() {
    // a place in the table of the units
    CHECK(game::coop::IsUnitDescriptor(static_cast<int32_t>(0x7A20)));
    CHECK(game::coop::IsUnitDescriptor(static_cast<int32_t>(0x7A20 + 35 * 0x40)));
    // the last place of the table is inside the block of the manager
    CHECK(game::coop::IsUnitDescriptor(static_cast<int32_t>(0x7A20 + 44 * 0x40)));
    CHECK(!game::coop::IsUnitDescriptor(static_cast<int32_t>(0x7A20 + 45 * 0x40)));
    // and out of it is not
    CHECK(!game::coop::IsUnitDescriptor(-1));
    CHECK(!game::coop::IsUnitDescriptor(0));
    CHECK(!game::coop::IsUnitDescriptor(static_cast<int32_t>(0x7A21)));
    CHECK(!game::coop::IsUnitDescriptor(static_cast<int32_t>(0x8540)));
    CHECK(!game::coop::IsUnitDescriptor(static_cast<int32_t>(0x7A20 + 0x40 - 4)));
}

// The decision the guest makes with an activation, and the generation its
// own actors take.
void TestActivationLedger() {
    net::coop::EventState state{};
    state.native_a = 0x11112222;
    state.native_b = 0x33334444;
    state.activation.descriptor_offset = 0x7A20;

    game::coop::ActivationLedger ledger;

    // The guest does not have the actor: the guest's own level script will
    // activate the object, and the generation of the host waits for it.
    CHECK(game::coop::DecideActivation(state, ledger, false) == game::coop::ActivationAction::kWait);
    ledger.generations.push_back(4);

    // The guest's script activates the object: it takes the generation of
    // the host that goes with it.
    uint32_t generation = 0;
    CHECK(game::coop::TakeGeneration(&ledger, &generation));
    CHECK(generation == 4);
    CHECK(ledger.generations.empty());

    // The host brings the object back: the second activation of the host
    // waits for the second activation of the guest.
    CHECK(game::coop::DecideActivation(state, ledger, false) == game::coop::ActivationAction::kWait);
    ledger.generations.push_back(6);
    CHECK(game::coop::TakeGeneration(&ledger, &generation));
    CHECK(generation == 6);

    // The guest's script was ahead of the host: it activated the object
    // before the host's word came, and the actor takes the host's
    // generation when the word comes.
    CHECK(game::coop::TakeGeneration(&ledger, &generation) == false);
    CHECK(ledger.own == 1);
    CHECK(game::coop::DecideActivation(state, ledger, true) == game::coop::ActivationAction::kAdopt);

    // A descriptor the guest cannot have is refused, whatever else is true.
    state.activation.descriptor_offset = 0x1234;
    CHECK(game::coop::DecideActivation(state, ledger, true) == game::coop::ActivationAction::kReject);
    CHECK(game::coop::DecideActivation(state, ledger, false) == game::coop::ActivationAction::kReject);
}

// The log vocabulary: "coop: <verb> key=value key=value ...". A strict
// regular expression has to be able to read it.
void TestLogVocabulary() {
    std::string line = FormatLog("snapshot", {{"epoch", "3"}, {"actors", "7"}});
    CHECK(line == "coop: snapshot epoch=3 actors=7");

    // no spaces around the "=" and no value with a space in it
    for (char c : line) CHECK(c != '\t');
    size_t space = line.find(' ');
    while (space != std::string::npos) {
        CHECK(line.find('=', space) == space + 1 || line[space + 1] != '=');
        space = line.find(' ', space + 1);
    }

    // the summary the session ends with
    std::string summary = FormatLog("summary", {{"epoch", "3"},
                                                {"snapshots", "30"},
                                                {"events", "12"},
                                                {"unpaired", "4"},
                                                {"divergent", "0"}});
    CHECK(summary == "coop: summary epoch=3 snapshots=30 events=12 unpaired=4 divergent=0");

    // the numbers the log carries have no space in them
    CHECK(game::coop::LogNumber(12.5f) == "12.500");
    CHECK(game::coop::LogNumber(-0.25f) == "-0.250");
}

// The partner of the host: the pose that the host owns and publishes.
//
// The partner is a kinematic participant: the test only needs the maths of
// it, which is the part that lives in game/coop_world_pure.h.
void TestPartnerMovement() {
    game::coop::Heading heading;  // the front at +Z, the yaw at 0
    game::coop::PartnerPose pose;

    // A straight line: the stick at the end to the front. The partner walks
    // the speed of the calibration and the position advances with the time
    // of the frame.
    game::coop::ApplyMove(&pose, heading, 0.0f, 1.0f, 0.5f);
    CHECK(std::fabs(pose.speed - game::coop::kFullSpeed) < 1e-5f);
    CHECK(std::fabs(pose.position[2] - game::coop::kFullSpeed * 0.5f) < 1e-4f);
    CHECK(std::fabs(pose.position[0]) < 1e-4f);
    CHECK(std::fabs(pose.position[1]) < 1e-6f);

    // The stick to the right moves to the right of the character: the front
    // is at +Z, so the right of the character is -X.
    game::coop::PartnerPose right;
    game::coop::ApplyMove(&right, heading, 1.0f, 0.0f, 0.5f);
    CHECK(right.position[0] < 0.0f);
    CHECK(std::fabs(right.position[2]) < 1e-4f);

    // The diagonal is not faster than the straight line: the vector of the
    // stick is normalized and its length is capped at one.
    game::coop::PartnerPose diagonal;
    game::coop::ApplyMove(&diagonal, heading, 1.0f, 1.0f, 0.5f);
    const float straight = std::sqrt(pose.position[0] * pose.position[0] + pose.position[2] * pose.position[2]);
    const float crossed =
        std::sqrt(diagonal.position[0] * diagonal.position[0] + diagonal.position[2] * diagonal.position[2]);
    CHECK(crossed <= straight + 1e-4f);
    CHECK(std::fabs(diagonal.speed - pose.speed) < 1e-5f);
    // and it goes to the side and to the front
    CHECK(diagonal.position[0] < 0.0f);
    CHECK(diagonal.position[2] > 0.0f);

    // A stick at half: the speed is half and the step is half.
    game::coop::PartnerPose half;
    game::coop::ApplyMove(&half, heading, 0.0f, 0.5f, 0.5f);
    CHECK(std::fabs(half.speed - 0.5f * game::coop::kFullSpeed) < 1e-5f);
    CHECK(std::fabs(half.position[2] - 0.5f * game::coop::kFullSpeed * 0.5f) < 1e-4f);

    // The stick at rest: the partner does not move and the speed is zero.
    game::coop::PartnerPose still;
    game::coop::ApplyMove(&still, heading, 0.0f, 0.0f, 0.5f);
    CHECK(still.speed == 0.0f);
    CHECK(still.position[0] == 0.0f && still.position[2] == 0.0f);

    // The movement is relative to the heading of the partner: a yaw of 90
    // degrees is the left, so the front is at +X.
    game::coop::PartnerPose turned;
    turned.yaw = 90.0f;
    game::coop::ApplyMove(&turned, heading, 0.0f, 1.0f, 0.5f);
    CHECK(turned.position[0] > 0.0f);
    CHECK(std::fabs(turned.position[2]) < 1e-3f);
}

void TestPartnerLook() {
    game::coop::PartnerPose pose;

    // The mouse goes down: the pitch of the engine grows to the down, and
    // the engine clamps it to seventy degrees. Two thousand counts are a
    // hundred degrees, so the clamp is what stops it.
    game::coop::ApplyLook(&pose, 0.0f, 2000.0f);
    CHECK(pose.pitch == game::coop::kPitchLimit);

    // A mouse of a thousand counts is fifty degrees, and that passes.
    game::coop::PartnerPose low;
    game::coop::ApplyLook(&low, 0.0f, 1000.0f);
    CHECK(std::fabs(low.pitch - 50.0f) < 1e-4f);

    // and to the up: the clamp is the same on the other side.
    game::coop::PartnerPose up;
    game::coop::ApplyLook(&up, 0.0f, -2000.0f);
    CHECK(up.pitch == -game::coop::kPitchLimit);

    // The mouse goes to the right: the yaw of the engine grows to the left,
    // so it falls.
    game::coop::ApplyLook(&pose, 100.0f, 0.0f);
    CHECK(pose.yaw < 0.0f);
    CHECK(std::fabs(pose.yaw + 5.0f) < 1e-4f);

    // The yaw of the engine stays between -180 and 180: five hundred
    // degrees to the right is a hundred and forty to the right.
    game::coop::PartnerPose wrapped;
    game::coop::ApplyLook(&wrapped, 10000.0f, 0.0f);
    CHECK(wrapped.yaw >= -180.0f && wrapped.yaw <= 180.0f);
    CHECK(std::fabs(wrapped.yaw + 140.0f) < 1e-3f);
}

void TestPartnerFlags() {
    // The flags of the pose are the bits of net::PlayerStateData::flags.
    CHECK(game::coop::PoseFlags(net::coop::kInputFire, 0.0f) == game::coop::kPoseFiring);
    CHECK(game::coop::PoseFlags(net::coop::kInputAim, 0.0f) == game::coop::kPoseAiming);
    CHECK(game::coop::PoseFlags(net::coop::kInputCrouch, 0.0f) == game::coop::kPoseCrouching);
    CHECK(game::coop::PoseFlags(0, 1.0f) == game::coop::kPoseMoving);
    CHECK(game::coop::PoseFlags(0, 0.0f) == 0u);
    // the trigger and the aim at the same time
    CHECK(game::coop::PoseFlags(net::coop::kInputFire | net::coop::kInputAim, 0.0f) ==
          (game::coop::kPoseFiring | game::coop::kPoseAiming));
}

void TestIntentOfInput() {
    net::coop::PlayerInputState input{};
    input.move_x = 32767;
    input.move_y = -32767;
    input.look_x = 64;  // one count
    input.look_y = -64;
    input.held_buttons = net::coop::kInputFire;

    const game::coop::Intent intent = game::coop::IntentOf(input);
    // the axes of the pad become -1..1
    CHECK(std::fabs(intent.move_x - 1.0f) < 1e-6f);
    CHECK(std::fabs(intent.move_y + 1.0f) < 1e-6f);
    // the look comes in fixed point, 64 wire units a count
    CHECK(std::fabs(intent.look_x - 1.0f) < 1e-6f);
    CHECK(std::fabs(intent.look_y + 1.0f) < 1e-6f);
    CHECK(intent.held_buttons == net::coop::kInputFire);
}

}  // namespace

void TestGuestStep() {
    using game::coop::CheckGuestStep;
    using game::coop::GuestStep;
    using game::coop::GuestStepState;
    GuestStepState state;
    const float dt = 1.0f / 30.0f;
    float at[3] = {0.0f, 0.0f, 0.0f};
    CHECK(CheckGuestStep(&state, at, dt) == GuestStep::Accepted);  // the first place is taken
    // a walk at the measured speed is accepted every frame
    for (int i = 0; i < 90; ++i) {
        at[0] += 4.4f * dt;
        CHECK(CheckGuestStep(&state, at, dt) == GuestStep::Accepted);
    }
    // a fall is not limited
    at[1] -= 8.0f;
    CHECK(CheckGuestStep(&state, at, dt) == GuestStep::Accepted);
    // a climb of ten units in one frame is refused, and the place is held
    const float held = state.position[1];
    float up[3] = {at[0], at[1] + 10.0f, at[2]};
    CHECK(CheckGuestStep(&state, up, dt) == GuestStep::Refused);
    CHECK(state.position[1] == held);
    // a teleport is refused; the refusals do not move the last good place,
    // and a run of them is a resync
    float far[3] = {at[0] + 50.0f, at[1], at[2]};
    GuestStep last = GuestStep::Refused;
    int refused = 0;
    for (int i = 0; i < 20 && last != GuestStep::Resynced; ++i) {
        last = CheckGuestStep(&state, far, dt);
        if (last == GuestStep::Refused) ++refused;
    }
    CHECK(last == GuestStep::Resynced);
    // the climb above was the first refusal of the run
    CHECK(refused == 13);
    CHECK(state.position[0] == far[0]);
    // one bad report between good ones does not lose the walk: the time
    // since the last good place keeps growing, so the next good one fits
    float good[3] = {far[0] + 4.4f * dt, far[1], far[2]};
    float bad[3] = {far[0] + 100.0f, far[1], far[2]};
    CHECK(CheckGuestStep(&state, bad, dt) == GuestStep::Refused);
    good[0] += 4.4f * dt;
    CHECK(CheckGuestStep(&state, good, dt) == GuestStep::Accepted);
    // a place that is not a number is refused
    float nan[3] = {std::nanf(""), 0.0f, 0.0f};
    CHECK(CheckGuestStep(&state, nan, dt) == GuestStep::Refused);
}

void TestObjectReplayFrames() {
    game::coop::ObjectReplayFrames frames;
    // A shot followed by an explosion arrived in one UDP batch. The shot
    // queues a native stage transition, so the later host frame must wait
    // for a guest tick. Other parts hit in the same host frame stay together.
    CHECK(frames.CanApply(9136, 500));
    frames.Applied(9136, 500);
    CHECK(frames.CanApply(9136, 500));
    CHECK(!frames.CanApply(9137, 500));
    CHECK(frames.CanApply(9137, 501));
    frames.Applied(9137, 501);
    CHECK(!frames.CanApply(9138, 501));
    CHECK(frames.CanApply(9138, 502));
    frames.Reset();
    CHECK(frames.CanApply(1, 501));
    // Frame counters wrap; equality is all that the barrier needs.
    frames.Applied(0xFFFFFFFFu, 0xFFFFFFFFu);
    CHECK(!frames.CanApply(0, 0xFFFFFFFFu));
    CHECK(frames.CanApply(0, 0));
}

int main() {
    TestIdentityComparison();
    TestPairing();
    TestEventOrder();
    TestActivationDescriptor();
    TestActivationLedger();
    TestLogVocabulary();
    TestPartnerMovement();
    TestPartnerLook();
    TestPartnerFlags();
    TestIntentOfInput();
    TestGuestStep();
    TestObjectReplayFrames();
    puts("coop world test passed");
    return 0;
}
