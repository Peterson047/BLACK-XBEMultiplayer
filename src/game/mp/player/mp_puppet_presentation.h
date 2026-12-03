#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace game::coop::presentation {

inline bool DeathPoseActive(uint32_t generation, bool eliminated) {
    return generation != 0 && eliminated;
}

// Fire posture follows the held trigger through burst/reload gaps. Shot
// effects and damage remain driven by confirmed projectile events.
inline bool FirePoseActive(bool pvp, bool trigger, float shot_flash) {
    return shot_flash > 0.0f || (pvp && trigger);
}
inline float CombatAimHold(float remaining, float dt, bool pvp, bool firing,
                           bool moving, bool reloading, bool dead) {
    if (dead) return 0.0f;
    if (pvp) return 1.0f; // In PvP/TDM, always maintain combat-ready aim posture while alive
    if (firing || (pvp && remaining > 0.0f && (moving || reloading))) return 1.0f;
    return std::max(0.0f, remaining - std::max(0.0f, dt));
}

// Presentation only: angles are radians and position is the feet. This
// filter never writes its delayed position back into gameplay authority.
struct Pose {
    float position[3]{};
    float yaw = 0.0f;
    float pitch = 0.0f;
    float speed = 0.0f;
    uint32_t flags = 0;
};

inline float WrappedAngle(float value) {
    return std::remainder(value, 6.283185307179586f);
}

class Smoother {
public:
    void Reset() { initialized_ = false; }
    bool Initialized() const { return initialized_; }

    const Pose& Update(const Pose& target, float dt) {
        float distance_squared = 0.0f;
        for (int i = 0; i < 3; ++i) {
            const float delta = target.position[i] - displayed_.position[i];
            distance_squared += delta * delta;
        }
        // Spawn and large relocations must not fly through the level. Clear
        // speed for the teleport frame so the locomotion blend stays stable.
        if (!initialized_ || distance_squared > 36.0f) {
            const bool teleport = initialized_;
            displayed_ = target;
            displayed_.yaw = WrappedAngle(displayed_.yaw);
            if (teleport) displayed_.speed = 0.0f;
            initialized_ = true;
            return displayed_;
        }
        if (!std::isfinite(dt) || dt <= 0.0f) return displayed_;
        dt = std::min(dt, 0.25f);
        const float position_alpha = -std::expm1(-18.0f * dt);
        const float turn_alpha = -std::expm1(-24.0f * dt);
        const float speed_alpha = -std::expm1(-14.0f * dt);
        for (int i = 0; i < 3; ++i) {
            displayed_.position[i] += (target.position[i] - displayed_.position[i]) * position_alpha;
        }
        displayed_.yaw = WrappedAngle(displayed_.yaw +
            WrappedAngle(target.yaw - displayed_.yaw) * turn_alpha);
        displayed_.pitch += (target.pitch - displayed_.pitch) * turn_alpha;
        const float desired_speed = std::clamp(target.speed, 0.0f, 20.0f);
        displayed_.speed += (desired_speed - displayed_.speed) * speed_alpha;
        if (desired_speed < 0.08f && displayed_.speed < 0.08f) displayed_.speed = 0.0f;
        displayed_.flags = target.flags;
        return displayed_;
    }

private:
    Pose displayed_{};
    bool initialized_ = false;
};

} // namespace game::coop::presentation
