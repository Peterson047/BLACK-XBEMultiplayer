#include "net/tdm/movement.h"
#include "net/tdm/combat_binding.h"
#include <cassert>
#include <cstdio>
#include <limits>
#include <stdexcept>

using namespace net::tdm;
namespace m = net::tdm::movement;
namespace {
ServerRunId Run() { ServerRunId run; run.bytes[0] = 1; return run; }
PrincipalId Principal(uint8_t value) { PrincipalId principal; principal.bytes[0] = value; return principal; }
const m::MoveProfile profile{4, 2, 1, .25f, -1, 1, .5f}; // Test fixture, not game balance.
const m::MovementAuthority::Sweep flat = [](const m::SweepRequest& request) -> std::optional<m::Vec3> {
    auto position = request.from;
    for (size_t i = 0; i < position.size(); ++i) position[i] += request.proposed_displacement[i];
    return position;
};
bool Near(float a, float b, float tolerance = .0001f) { return std::fabs(a - b) <= tolerance; }
struct Fixture {
    Participants participants{Run()};
    combat::Bindings bindings{participants};
    m::MovementAuthority movement{[this](const ParticipantRef& owner) -> std::optional<combat::LifeRef> {
        const auto state = bindings.Resolve(owner);
        return state && state->health > 0 ? std::optional{state->life} : std::nullopt;
    }};
    ParticipantRef Add(uint8_t id, combat::Team team = combat::Team::BlackOps) {
        const auto admission = participants.AdmitVerified(Principal(id)); assert(admission.ref);
        assert(bindings.SpawnBinding(*admission.ref, team, 100));
        return *admission.ref;
    }
    combat::LifeRef Life(ParticipantRef owner) { const auto state = bindings.Resolve(owner); assert(state); return state->life; }
    void Spawn(ParticipantRef owner, uint64_t now = 0, m::Vec3 position = {}) {
        assert(movement.Spawn(owner, Life(owner), position, 0, 0, now, profile));
    }
    m::MoveIntent Intent(ParticipantRef owner, uint64_t sequence, float x = 0, float forward = 1) {
        return {Life(owner), sequence, {x, forward}, 0, 0, 0};
    }
    void Kill(ParticipantRef victim, ParticipantRef shooter) {
        const auto result = bindings.ApplyResolvedShot(shooter,
            {Life(shooter), 1, combat::Impact::Hit, Life(victim), 100});
        assert(result.combat == combat::ShotStatus::Killed);
    }
};
void ProfilesAndAnalog() {
    Fixture f; const auto owner = f.Add(1);
    assert(!f.movement.Spawn(owner, f.Life(owner), {}, 0, 0, 0, {}));
    auto invalid = profile; invalid.radius = 0;
    assert(!f.movement.Spawn(owner, f.Life(owner), {}, 0, 0, 0, invalid));
    invalid = profile; invalid.max_step = -1;
    assert(!f.movement.Spawn(owner, f.Life(owner), {}, 0, 0, 0, invalid));
    invalid = profile; invalid.aim_speed = std::numeric_limits<float>::infinity();
    assert(!f.movement.Spawn(owner, f.Life(owner), {}, 0, 0, 0, invalid));
    f.Spawn(owner);
    assert(!f.movement.Spawn(owner, f.Life(owner), {100, 0, 0}, 0, 0, 0, profile));
    auto intent = f.Intent(owner, 1, 1, 1);
    auto result = f.movement.Apply(owner, intent, 1, 100, flat);
    assert(result.status == m::MoveStatus::Accepted && result.root && result.sequence_consumed);
    assert(Near(std::hypot(result.root->position[0], result.root->position[2]), .4f));
    intent = f.Intent(owner, 2, 100, 100);
    result = f.movement.Apply(owner, intent, 2, 200, flat);
    assert(result.status == m::MoveStatus::Accepted);
    assert(Near(std::hypot(result.root->position[0], result.root->position[2]), .8f));
    intent = f.Intent(owner, 3, 0, .5f); intent.yaw = 1.5707963268f; intent.pitch = 99;
    const auto previous = result.root->position;
    result = f.movement.Apply(owner, intent, 3, 300, flat);
    assert(result.status == m::MoveStatus::Accepted && Near(result.root->position[0] - previous[0], .2f));
    assert(Near(result.root->position[2], previous[2]) && result.root->pitch == profile.max_pitch);
    intent = f.Intent(owner, 4); intent.flags = m::Crouch;
    auto before = result.root->position;
    result = f.movement.Apply(owner, intent, 4, 400, flat);
    assert(Near(result.root->position[2] - before[2], .2f));
    intent = f.Intent(owner, 5); intent.flags = m::Aim | m::Crouch | m::Jump;
    before = result.root->position;
    result = f.movement.Apply(owner, intent, 5, 500, flat);
    assert(Near(result.root->position[2] - before[2], .1f) && result.root->position[1] == 0);
    assert(result.root->flags == (m::Aim | m::Crouch | m::Jump));
    // Jump carries no generated impulse, and look-only input cannot gain travel.
    before = result.root->position;
    intent = f.Intent(owner, 6, 0, 0); intent.yaw = -10000; intent.pitch = -99;
    result = f.movement.Apply(owner, intent, 6, 600, flat);
    assert(result.root->pitch == profile.min_pitch && std::fabs(result.root->yaw) <= 3.141593f);
    assert(result.root->position == before);
}
void ServerTimeAndFrequency() {
    Fixture fast, slow;
    const auto a = fast.Add(1), b = slow.Add(1); fast.Spawn(a); slow.Spawn(b);
    for (uint64_t i = 1; i <= 1000; ++i) {
        const auto result = fast.movement.Apply(a, fast.Intent(a, i), i, i, flat);
        assert(result.status == m::MoveStatus::Accepted);
        assert(fast.movement.Apply(a, fast.Intent(a, i + 1), i, i, flat).status == m::MoveStatus::Cooldown);
    }
    for (uint64_t i = 1; i <= 10; ++i)
        assert(slow.movement.Apply(b, slow.Intent(b, i), i, i * 100, flat).status == m::MoveStatus::Accepted);
    assert(Near(fast.movement.Inspect(a)->position[2], 4) && Near(slow.movement.Inspect(b)->position[2], 4));
    assert(Near(fast.movement.Inspect(a)->position[2], slow.movement.Inspect(b)->position[2]));
    auto result = slow.movement.Apply(b, slow.Intent(b, 11), 11, 5000, flat);
    assert(result.status == m::MoveStatus::Accepted && Near(result.root->position[2], 4.4f));
    auto retry = slow.Intent(b, 12);
    assert(slow.movement.Apply(b, retry, 12, 4999, flat).status == m::MoveStatus::ClockRegressed);
    assert(slow.movement.Apply(b, retry, 11, 5001, flat).status == m::MoveStatus::InconsistentTick);
    assert(slow.movement.Apply(b, retry, 10, 5001, flat).status == m::MoveStatus::ClockRegressed);
    assert(slow.movement.Apply(b, retry, 12, 5000, flat).status == m::MoveStatus::Cooldown);
    assert(slow.movement.Apply(b, retry, 12, 5001, flat).status == m::MoveStatus::InconsistentTick);
    result = slow.movement.Apply(b, retry, 13, 5010, flat);
    assert(result.status == m::MoveStatus::Accepted && Near(result.root->position[2], 4.44f));
    // A timestamp cannot differ between peers in the same server frame.
    const auto c = slow.Add(2); slow.Spawn(c, 5010);
    assert(slow.movement.Apply(c, slow.Intent(c, 1), 13, 5011, flat).status == m::MoveStatus::InconsistentTick);
    assert(slow.movement.Apply(c, slow.Intent(c, 1), 14, 5020, flat).status == m::MoveStatus::Accepted);
}
void TrustedGeometryAndInvalidResults() {
    Fixture f; const auto owner = f.Add(1); f.Spawn(owner);
    const m::MovementAuthority::Sweep wall = [](const m::SweepRequest& request) -> std::optional<m::Vec3> {
        auto position = *flat(request);
        // Test capsule against a known plane x=1, not a claimed native sweep.
        position[0] = std::min(position[0], 1.0f - request.radius);
        return position;
    };
    for (uint64_t i = 1; i <= 5; ++i) {
        const auto result = f.movement.Apply(owner, f.Intent(owner, i, 1, 0), i, i * 100, wall);
        assert(result.status == m::MoveStatus::Accepted);
    }
    assert(Near(f.movement.Inspect(owner)->position[0], .75f));
    auto intent = f.Intent(owner, 6);
    auto result = f.movement.Apply(owner, intent, 6, 600,
        [](const m::SweepRequest& request) -> std::optional<m::Vec3> {
            auto position = *flat(request); position[1] += .25f; return position;
        });
    assert(result.status == m::MoveStatus::Accepted && Near(result.root->position[1], .25f));
    const auto position = result.root->position;
    unsigned backend_calls = 0;
    for (unsigned mode = 0; mode < 5; ++mode) {
        intent = f.Intent(owner, uint64_t(mode + 7));
        const m::MovementAuthority::Sweep bad = [&](const m::SweepRequest& request) -> std::optional<m::Vec3> {
            ++backend_calls;
            if (mode == 0) return {};
            if (mode == 1) throw std::runtime_error("geometry unavailable");
            auto answer = request.from;
            if (mode == 2) answer[0] += request.max_travel + 2;
            if (mode == 3) answer[1] += request.max_step + request.max_travel + 2;
            if (mode == 4) answer[0] = std::numeric_limits<float>::quiet_NaN();
            return answer;
        };
        result = f.movement.Apply(owner, intent, mode + 7, (mode + 7) * 100, bad);
        assert(result.status == m::MoveStatus::BackendRejected && result.sequence_consumed);
        assert(f.movement.Inspect(owner)->position == position);
        assert(f.movement.Apply(owner, intent, mode + 7, (mode + 7) * 100, bad).status == m::MoveStatus::StaleSequence);
    }
    assert(backend_calls == 5);
    // A failed tick consumes its time budget as well as its request sequence.
    result = f.movement.Apply(owner, f.Intent(owner, 12), 12, 1110, flat);
    assert(result.status == m::MoveStatus::Accepted && Near(result.root->position[2] - position[2], .04f));
}
void InvalidInputsAndReentrancy() {
    Fixture f; const auto owner = f.Add(1); f.Spawn(owner);
    unsigned calls = 0;
    const m::MovementAuthority::Sweep counter = [&](const m::SweepRequest& request) { ++calls; return flat(request); };
    auto intent = f.Intent(owner, 1);
    intent.axes[0] = std::numeric_limits<float>::quiet_NaN();
    assert(f.movement.Apply(owner, intent, 1, 100, counter).status == m::MoveStatus::InvalidIntent);
    intent = f.Intent(owner, 1); intent.yaw = std::numeric_limits<float>::infinity();
    assert(f.movement.Apply(owner, intent, 1, 100, counter).status == m::MoveStatus::InvalidIntent);
    intent = f.Intent(owner, 1); intent.flags = 8;
    assert(f.movement.Apply(owner, intent, 1, 100, counter).status == m::MoveStatus::InvalidIntent);
    intent = f.Intent(owner, 0);
    assert(f.movement.Apply(owner, intent, 1, 100, counter).status == m::MoveStatus::InvalidSequence);
    assert(calls == 0 && f.movement.Inspect(owner)->last_sequence == 0);
    auto forged = owner; ++forged.connection;
    assert(f.movement.Apply(forged, f.Intent(owner, 1), 1, 100, counter).status == m::MoveStatus::InvalidOwner);
    intent = f.Intent(owner, 1);
    const auto result = f.movement.Apply(owner, intent, 1, 100,
        [&](const m::SweepRequest& request) {
            assert(f.movement.Apply(owner, intent, 1, 100, flat).status == m::MoveStatus::Busy);
            assert(!f.movement.Spawn(owner, intent.expected_life, {}, 0, 0, 100, profile));
            assert(!f.movement.Remove(owner) && !f.movement.Inspect(owner));
            return flat(request);
        });
    assert(result.status == m::MoveStatus::Accepted);
    assert(f.movement.Apply(owner, intent, 2, 200, flat).status == m::MoveStatus::StaleSequence);
    intent.sequence = std::numeric_limits<uint64_t>::max();
    assert(f.movement.Apply(owner, intent, 2, 200, flat).status == m::MoveStatus::Accepted);
    intent.sequence = 1;
    assert(f.movement.Apply(owner, intent, 3, 300, flat).status == m::MoveStatus::StaleSequence);

    bool resolver_throws = false;
    m::MovementAuthority unavailable([&](const ParticipantRef& who) -> std::optional<combat::LifeRef> {
        if (resolver_throws) throw std::runtime_error("resolver unavailable");
        return who == owner ? std::optional{f.Life(owner)} : std::nullopt;
    });
    assert(unavailable.Spawn(owner, f.Life(owner), {}, 0, 0, 0, profile));
    resolver_throws = true;
    assert(unavailable.Apply(owner, f.Intent(owner, 1), 1, 100, counter).status == m::MoveStatus::InvalidOwner);
    assert(!unavailable.Inspect(owner));
    resolver_throws = false;
    assert(unavailable.Apply(owner, f.Intent(owner, 1), 1, 100, counter).status == m::MoveStatus::Accepted);
}
void LifecycleChangesDuringSweep() {
    Fixture f; const auto owner = f.Add(1), opponent = f.Add(2, combat::Team::SeventhWave); f.Spawn(owner);
    const auto old_life = f.Life(owner);
    auto intent = f.Intent(owner, 1);
    auto result = f.movement.Apply(owner, intent, 1, 100,
        [&](const m::SweepRequest& request) {
            f.Kill(owner, opponent); assert(f.bindings.Respawn(owner, old_life)); return flat(request);
        });
    assert(result.status == m::MoveStatus::StateChanged && result.sequence_consumed && !f.movement.Inspect(owner));
    f.Spawn(owner, 100, {10, 0, 10});
    assert(f.movement.Apply(owner, intent, 2, 200, flat).status == m::MoveStatus::StaleLife);
    intent = f.Intent(owner, 1);
    assert(f.movement.Apply(owner, intent, 2, 200, flat).status == m::MoveStatus::Accepted);
    result = f.movement.Apply(owner, f.Intent(owner, 2), 3, 300,
        [&](const m::SweepRequest& request) {
            assert(f.participants.Remove(owner)); return flat(request);
        });
    assert(result.status == m::MoveStatus::StateChanged && !f.movement.Inspect(owner));
    const auto replacement = f.Add(3);
    assert(replacement.slot == owner.slot);
    f.Spawn(replacement, 300);
    assert(!f.movement.Remove(owner) && f.movement.Inspect(replacement));
    assert(f.movement.Apply(owner, intent, 4, 400, flat).status == m::MoveStatus::InvalidOwner);
    auto from_old_life = f.Intent(replacement, 1); from_old_life.expected_life = old_life;
    assert(f.movement.Apply(replacement, from_old_life, 4, 400, flat).status == m::MoveStatus::StaleLife);
    assert(f.movement.Apply(replacement, f.Intent(replacement, 1), 4, 400, flat).status == m::MoveStatus::Accepted);
    const auto map_life = f.Life(replacement);
    result = f.movement.Apply(replacement, f.Intent(replacement, 2), 5, 500,
        [&](const m::SweepRequest& request) {
            f.bindings.ResetMap(); return flat(request);
        });
    assert(result.status == m::MoveStatus::StateChanged && !f.movement.Inspect(replacement));
    assert(f.bindings.SpawnBinding(replacement, combat::Team::BlackOps, 100));
    assert(f.Life(replacement) != map_life);
    f.Spawn(replacement, 500);
    assert(f.movement.Apply(replacement, f.Intent(replacement, 1), 6, 600, flat).status == m::MoveStatus::Accepted);
}
} // namespace
int main() {
    ProfilesAndAnalog(); ServerTimeAndFrequency(); TrustedGeometryAndInvalidResults();
    InvalidInputsAndReentrancy(); LifecycleChangesDuringSweep();
    std::puts("TDM movement: server-time speed budgets, geometry fixtures, replay, invalid backends and current-life isolation passed");
}
