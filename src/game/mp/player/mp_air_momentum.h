#pragma once
#include <algorithm>
#include <cmath>
namespace game::coop::jump {
// Measured takeoff velocity; correction replaces missing native horizontal displacement
// smoothly while airborne, supports subtle air steering and per-axis wall sliding.
struct AirMomentum {
    float x = 0, z = 0;
    void Reset() { x = z = 0; }
    void Capture(float dx, float dz, float dt) {
        if (!std::isfinite(dx) || !std::isfinite(dz) || !std::isfinite(dt) || dt <= 0 || dt > .1f ||
            dx * dx + dz * dz > 144.f * dt * dt) { Reset(); return; }
        x = dx / dt; z = dz / dt;
    }
    void CaptureSmooth(float dx, float dz, float dt) {
        if (!std::isfinite(dx) || !std::isfinite(dz) || !std::isfinite(dt) || dt <= 0 || dt > .1f ||
            dx * dx + dz * dz > 144.f * dt * dt) { Reset(); return; }
        const float vx = dx / dt, vz = dz / dt;
        const float alpha = std::clamp(dt * 24.0f, 0.25f, 0.75f);
        x += (vx - x) * alpha;
        z += (vz - z) * alpha;
    }
    void OnTakeoff(float dx, float dz, float dt, bool sprinting = false) {
        if (std::isfinite(dx) && std::isfinite(dz) && std::isfinite(dt) && dt > 0 && dt <= .1f &&
            dx * dx + dz * dz <= 144.f * dt * dt) {
            const float vx = dx / dt, vz = dz / dt;
            const float inst_speed = std::hypot(vx, vz);
            const float cur_speed = std::hypot(x, z);
            if (inst_speed >= cur_speed * 0.85f) {
                x = vx;
                z = vz;
            } else if (inst_speed > 0.20f) {
                x = x * 0.5f + vx * 0.5f;
                z = z * 0.5f + vz * 0.5f;
            }
        }
        // CS:GO preserves exact horizontal ground velocity on takeoff (1:1 carry, no artificial forward speed surge),
        // clamped to the player's maximum ground movement speed (250 u/s walk/run or sprint cap).
        const float speed = std::hypot(x, z);
        const float max_ground = sprinting ? 7.8f : 5.2f;
        if (speed > max_ground && speed > 1e-4f) {
            const float k = max_ground / speed;
            x *= k;
            z *= k;
        }
    }
    void Missing(float dx, float dz, float dt, float& ox, float& oz) const {
        ox = oz = 0;
        if (dt <= 0 || dt > .1f || !std::isfinite(dt) || !std::isfinite(dx) || !std::isfinite(dz) ||
            x * x + z * z < .01f) return;
        ox = x * dt - dx; oz = z * dt - dz;
    }
    void BlendAirControl(float dx, float dz, float dt, bool sprinting = false) {
        if (dt <= 0 || dt > .1f || !std::isfinite(dt) || !std::isfinite(dx) || !std::isfinite(dz)) return;
        // CS:GO sv_airaccelerate = 12, sv_air_max_wishspeed = 30 u/s (~0.60 m/s):
        // preserves carried horizontal momentum while allowing smooth mid-air directional steering
        // and air-acceleration from a standing jump without artificial speed spikes.
        const float scale = sprinting ? 1.55f : 1.15f;
        const float vx = (dx / dt) * scale, vz = (dz / dt) * scale;
        const float input_speed = std::hypot(vx, vz);
        if (input_speed < 0.20f) return;
        const float wishdir_x = vx / input_speed, wishdir_z = vz / input_speed;
        const float cur_speed = std::hypot(x, z);
        const float max_air_speed = sprinting ? 7.8f : 5.2f;
        constexpr float kCsgoAirAccelerate = 12.0f;
        constexpr float kCsgoAirWishSpeedCap = 0.65f; // 30 Hammer units/s in BLACK meters
        const float wishspeed = std::min(input_speed, max_air_speed);
        const float wishspd_capped = std::min(wishspeed, kCsgoAirWishSpeedCap);
        const float currentspeed = x * wishdir_x + z * wishdir_z;
        const float addspeed = wishspd_capped - currentspeed;
        if (addspeed > 0.0f) {
            const float accelspeed = std::min(addspeed, kCsgoAirAccelerate * wishspeed * dt);
            x += accelspeed * wishdir_x;
            z += accelspeed * wishdir_z;
        }
        // Also allow subtle directional alignment when steering along carried velocity
        const float target_speed = std::max(cur_speed, std::min(input_speed, max_air_speed));
        const float steer = std::clamp(dt * 4.5f, 0.0f, 0.18f);
        x += (wishdir_x * target_speed - x) * steer;
        z += (wishdir_z * target_speed - z) * steer;
        const float next_speed = std::hypot(x, z);
        if (next_speed > target_speed && next_speed > 1e-4f) {
            const float k = target_speed / next_speed;
            x *= k; z *= k;
        }
    }
};
}
