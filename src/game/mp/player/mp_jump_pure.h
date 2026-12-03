#pragma once

#include <cmath>
#include <algorithm>
#include <cstdint>

namespace game::coop::jump {

// CS:GO jump physics dynamics scaled down ~40% in peak height for BLACK's world geometry:
// - kJumpGravity = 16.00 m/s^2 (CS:GO sv_gravity = 800 u/s^2)
// - kJumpVelocity = 4.68 m/s (reduced from 6.04 m/s by sqrt(0.60) so peak height h = v0^2 / (2*g) is ~0.684 m, ~40% lower than 1.14 m)
// - Constant vertical impulse regardless of horizontal speed; crouch-jump (duck-jump) clears higher ledges.
constexpr float kJumpVelocity = 4.68f;               // CS:GO impulse scaled for ~40% lower peak height (~0.68m apex)
constexpr float kJumpGravity = 16.0f;                // CS:GO sv_gravity (800.0 u/s^2 -> 16.0 m/s^2)
constexpr float kJumpMoveVerticalScale = 0.0f;       // CS:GO jump impulse is constant (no extra vertical height from horizontal speed)
constexpr float kJumpMoveVerticalMaxBonus = 0.0f;    // CS:GO uses mid-air duck-jump for extra ledge clearance, not variable impulse
constexpr float kJumpCooldown = 0.08f;               // Minimum interval between landing and next jump (seconds)
constexpr float kJumpBufferWindow = 0.08f;           // Short pre-landing input buffer for responsive CS:GO jump timing (seconds)
constexpr float kLandRecoveryTime = 0.24f;           // Landing inaccuracy settling duration (seconds)

// Ballistic spread parameters (in radians)
constexpr float kInaccuracyBaseAir = 0.045f;      // Spread at apex (vy ~ 0), ~2.5 degrees
constexpr float kInaccuracyVelocityScale = 0.025f;// Extra spread per m/s of vertical velocity
constexpr float kInaccuracyMaxAir = 0.175f;       // Maximum airborne spread, ~10.0 degrees
constexpr float kInaccuracyLandMax = 0.080f;      // Extra spread immediately upon touchdown (~4.5 deg)

struct JumpState {
    float velocity_y = 0.0f;
    bool is_airborne = false;
    bool is_crouching = false;
    float air_time = 0.0f;
    float land_timer = 0.0f;
    float cooldown_timer = 0.0f;
    float jump_buffer_timer = 0.0f;
    float takeoff_feet_y = 0.0f;
};

inline bool CanJump(const JumpState& state, bool is_grounded, bool is_crouching, bool is_alive) {
    if (!is_alive) return false;
    if (state.is_airborne) return false;
    if (state.cooldown_timer > 0.0f) return false;
    if (is_crouching) return false; // Cannot jump from crouched stance (must be standing)
    return is_grounded;
}

inline void TriggerJump(JumpState& state, float current_feet_y, float horizontal_speed = 0.0f) {
    const float clean_speed = (std::isfinite(horizontal_speed) && horizontal_speed > 0.0f)
        ? std::min(horizontal_speed, 12.0f)
        : 0.0f;
    const float move_bonus = std::min(kJumpMoveVerticalMaxBonus, clean_speed * kJumpMoveVerticalScale);
    state.velocity_y = kJumpVelocity + move_bonus;
    state.is_airborne = true;
    state.air_time = 0.0f;
    state.takeoff_feet_y = current_feet_y;
    state.is_crouching = false; // Always begin jump standing errect
    state.land_timer = 0.0f;
    state.jump_buffer_timer = 0.0f;
}

inline void UpdateAirborne(JumpState& state, float dt, bool crouch_held, float gravity = kJumpGravity) {
    if (!state.is_airborne) return;
    state.air_time += dt;
    state.velocity_y -= gravity * dt;
    state.is_crouching = crouch_held; // Only crouch mid-air if player explicitly holds crouch
}

inline void OnLanded(JumpState& state) {
    state.is_airborne = false;
    state.velocity_y = 0.0f;
    state.land_timer = kLandRecoveryTime;
    state.cooldown_timer = kJumpCooldown;
}

inline void UpdateTimers(JumpState& state, float dt) {
    if (state.land_timer > 0.0f) {
        state.land_timer = std::max(0.0f, state.land_timer - dt);
    }
    if (state.cooldown_timer > 0.0f) {
        state.cooldown_timer = std::max(0.0f, state.cooldown_timer - dt);
    }
    if (state.jump_buffer_timer > 0.0f) {
        state.jump_buffer_timer = std::max(0.0f, state.jump_buffer_timer - dt);
    }
}

// Single-consumer input mailbox. The producer already applied PvP/menu/life
// policy; blocked input is discarded instead of being replayed at respawn.
struct JumpInputMailbox {
    bool pressed=false,crouch=false;
    void Publish(bool edge,bool duck,bool allowed){
        if(!allowed){pressed=false;crouch=false;return;}
        pressed|=edge;crouch=duck;
    }
    bool TakePress(){const bool result=pressed;pressed=false;return result;}
};
inline void BeginFall(JumpState& state,float native_velocity,float feet_y){
    state={};state.is_airborne=true;state.velocity_y=native_velocity;
    state.takeoff_feet_y=feet_y;
}

// Angular spread (in radians) to apply based on jump/fall velocity and landing recovery.
inline float ComputeJumpSpreadAngle(const JumpState& state) {
    if (state.is_airborne) {
        float abs_vy = std::abs(state.velocity_y);
        float spread = kInaccuracyBaseAir + kInaccuracyVelocityScale * abs_vy;
        return std::clamp(spread, kInaccuracyBaseAir, kInaccuracyMaxAir);
    }
    if (state.land_timer > 0.0f) {
        float factor = state.land_timer / kLandRecoveryTime;
        return kInaccuracyLandMax * std::clamp(factor, 0.0f, 1.0f);
    }
    return 0.0f;
}

// Perturbs normalized direction vector `dir` by `spread_angle` (radians) using pseudo-random components.
inline void ApplySpreadToDirection(const float dir[3], float spread_angle, uint32_t seed, float out_dir[3]) {
    if (spread_angle <= 0.0001f) {
        out_dir[0] = dir[0];
        out_dir[1] = dir[1];
        out_dir[2] = dir[2];
        return;
    }

    // Fast deterministic pseudo-random unit disk coordinates from seed
    uint32_t s = seed ? seed : 0x12345678;
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    float u1 = static_cast<float>(s & 0xFFFF) / 65535.0f;
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    float u2 = static_cast<float>(s & 0xFFFF) / 65535.0f;

    float r = std::tan(spread_angle) * std::sqrt(u1);
    float theta = u2 * 6.2831853f;
    float offset_x = r * std::cos(theta);
    float offset_y = r * std::sin(theta);

    // Build tangent basis around forward direction `dir`
    float up[3] = {0.0f, 1.0f, 0.0f};
    if (std::abs(dir[1]) > 0.95f) {
        up[0] = 1.0f; up[1] = 0.0f; up[2] = 0.0f;
    }

    // right = cross(up, dir)
    float right[3] = {
        up[1] * dir[2] - up[2] * dir[1],
        up[2] * dir[0] - up[0] * dir[2],
        up[0] * dir[1] - up[1] * dir[0]
    };
    float right_len = std::sqrt(right[0]*right[0] + right[1]*right[1] + right[2]*right[2]);
    if (right_len > 0.0001f) {
        right[0] /= right_len; right[1] /= right_len; right[2] /= right_len;
    }

    // actual_up = cross(dir, right)
    float actual_up[3] = {
        dir[1] * right[2] - dir[2] * right[1],
        dir[2] * right[0] - dir[0] * right[2],
        dir[0] * right[1] - dir[1] * right[0]
    };

    float perturbed[3] = {
        dir[0] + right[0] * offset_x + actual_up[0] * offset_y,
        dir[1] + right[1] * offset_x + actual_up[1] * offset_y,
        dir[2] + right[2] * offset_x + actual_up[2] * offset_y
    };
    float len = std::sqrt(perturbed[0]*perturbed[0] + perturbed[1]*perturbed[1] + perturbed[2]*perturbed[2]);
    if (len > 0.0001f) {
        out_dir[0] = perturbed[0] / len;
        out_dir[1] = perturbed[1] / len;
        out_dir[2] = perturbed[2] / len;
    } else {
        out_dir[0] = dir[0]; out_dir[1] = dir[1]; out_dir[2] = dir[2];
    }
}

} // namespace game::coop::jump
