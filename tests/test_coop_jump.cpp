#include <cassert>
#include <cstdio>
#include <cmath>
#include "mp_jump_pure.h"

using namespace game::coop::jump;

void TestJumpLifecycle() {
    JumpState state{};
    assert(!CanJump(state, false, false, true)); // not grounded
    assert(!CanJump(state, true, false, false));  // not alive
    assert(!CanJump(state, true, true, true));   // CANNOT jump while crouched on ground!
    assert(CanJump(state, true, false, true));    // grounded, standing and alive

    TriggerJump(state, 0.0f);
    assert(state.is_airborne);
    assert(!state.is_crouching); // Always starts standing
    assert(!CanJump(state, true, false, true));   // already airborne
    assert(std::abs(state.velocity_y - kJumpVelocity) < 0.001f);

    // Simulate air time upwards to apex
    float dt = 0.0333f;
    float peak_y = 0.0f;
    float current_y = 0.0f;
    while (state.velocity_y > 0.0f) {
        current_y += state.velocity_y * dt;
        peak_y = std::max(peak_y, current_y);
        UpdateAirborne(state, dt, false);
    }

    // Apex height should be ~ v0^2 / (2*g) = (4.68^2) / (2*16.0) = ~0.684m (~40% lower than 1.14m)
    assert(peak_y > 0.60f && peak_y < 0.85f);

    // CS:GO jump impulse is constant regardless of horizontal ground speed
    JumpState moving_state{};
    TriggerJump(moving_state, 0.0f, 7.0f);
    assert(std::abs(moving_state.velocity_y - kJumpVelocity) < 0.001f);

    // Simulate descent until landing
    while (current_y > 0.0f) {
        current_y += state.velocity_y * dt;
        UpdateAirborne(state, dt, false);
    }

    OnLanded(state);
    assert(!state.is_airborne);
    assert(state.velocity_y == 0.0f);
    assert(state.land_timer > 0.0f);
    assert(!CanJump(state, true, false, true)); // cooldown active

    // Advance cooldown
    UpdateTimers(state, kJumpCooldown + 0.01f);
    assert(CanJump(state, true, false, true));
    printf("test_coop_jump: TestJumpLifecycle passed (peak_y=%.3fm)\n", peak_y);
}

void TestAirCrouchAndInput() {
    JumpState state{};
    TriggerJump(state, 10.0f);
    assert(!state.is_crouching);

    // Native crouch posture follows explicit input.
    UpdateAirborne(state, 0.05f, false);
    assert(!state.is_crouching);

    // Midair with crouch.
    UpdateAirborne(state, 0.05f, true);
    assert(state.is_crouching);

    // Release crouch midair -> returns to standing
    UpdateAirborne(state, 0.05f, false);
    assert(!state.is_crouching);

    OnLanded(state);
    // Landing clears airborne state.

    JumpInputMailbox mailbox;
    mailbox.Publish(true,false,true);assert(mailbox.TakePress());assert(!mailbox.TakePress());
    mailbox.Publish(true,true,true);mailbox.Publish(false,false,false);
    mailbox.Publish(false,false,true);assert(!mailbox.TakePress());assert(!mailbox.crouch);
    mailbox.Publish(true,false,false);assert(!mailbox.TakePress());
    BeginFall(state,-3.f,10.f);assert(state.is_airborne);
    assert(ComputeJumpSpreadAngle(state)>kInaccuracyBaseAir);
    OnLanded(state);assert(!state.is_airborne&&state.land_timer>0);
    printf("test_coop_jump: air crouch, input blocking and ledge fall passed\n");
}

void TestBallisticInaccuracy() {
    JumpState state{};
    // On ground stable: no spread
    assert(ComputeJumpSpreadAngle(state) == 0.0f);

    // Initial takeoff: maximum velocity -> highest airborne spread
    TriggerJump(state, 0.0f);
    float spread_launch = ComputeJumpSpreadAngle(state);
    assert(spread_launch > 0.10f && spread_launch <= kInaccuracyMaxAir);

    // Apex: velocity_y = 0 -> minimum airborne spread (apex shot)
    state.velocity_y = 0.0f;
    float spread_apex = ComputeJumpSpreadAngle(state);
    assert(std::abs(spread_apex - kInaccuracyBaseAir) < 0.001f);
    assert(spread_apex < spread_launch);

    // Fast fall: high negative velocity_y -> high spread again
    state.velocity_y = -6.0f;
    float spread_fall = ComputeJumpSpreadAngle(state);
    assert(spread_fall > spread_apex);

    // Landing: immediate land recovery penalty
    OnLanded(state);
    float spread_touchdown = ComputeJumpSpreadAngle(state);
    assert(std::abs(spread_touchdown - kInaccuracyLandMax) < 0.001f);

    // Decays over time
    UpdateTimers(state, kLandRecoveryTime * 0.5f);
    float spread_half = ComputeJumpSpreadAngle(state);
    assert(spread_half < spread_touchdown && spread_half > 0.0f);

    UpdateTimers(state, kLandRecoveryTime);
    assert(ComputeJumpSpreadAngle(state) == 0.0f);

    // Test direction perturbation
    const float forward[3] = {0.0f, 0.0f, 1.0f};
    float perturbed[3] = {};
    ApplySpreadToDirection(forward, spread_launch, 42, perturbed);

    // Length must be preserved as 1.0 (normalized)
    float len = std::sqrt(perturbed[0]*perturbed[0] + perturbed[1]*perturbed[1] + perturbed[2]*perturbed[2]);
    assert(std::abs(len - 1.0f) < 0.001f);

    // Angle cosine must match roughly cos(spread_launch)
    float dot = perturbed[0]*forward[0] + perturbed[1]*forward[1] + perturbed[2]*forward[2];
    assert(dot < 0.999f && dot > 0.90f);

    printf("test_coop_jump: TestBallisticInaccuracy passed (apex=%.3frad launch=%.3frad)\n",
           spread_apex, spread_launch);
}

int main() {
    TestJumpLifecycle();
    TestAirCrouchAndInput();
    TestBallisticInaccuracy();
    printf("coop jump pure logic: passed\n");
    return 0;
}
