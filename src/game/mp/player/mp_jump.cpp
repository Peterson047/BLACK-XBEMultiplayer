#include "mp_jump.h"
#include "mp_puppet_stance_pure.h"
#include "layout.h"
#include "mp_match.h"
#include "tdm_client_runtime.h"
#include "common/menu.h"
#include "net/network.h"
#include "core/log.h"
#include "xdk/hle.h"

#include <chrono>
#include <mutex>

namespace game::coop::jump {

namespace {

JumpState g_state{};
MotionView g_motion{};
JumpInputMailbox g_input{};
std::mutex g_jump_mutex;
uint32_t g_seed = 0x9E3779B9;
float g_last_feet_x = 0.0f;
float g_last_feet_z = 0.0f;
float g_horiz_speed = 0.0f;
bool g_have_last_feet = false;

inline uint32_t PlayerActor() {
    uint32_t world = kernel::R32(layout::kWorld);
    return world ? world + layout::kWorldPlayer : 0;
}

} // namespace

void Init() {
    std::lock_guard lock(g_jump_mutex);
    g_state = {};
    g_motion = {};
    g_input = {};
    g_last_feet_x = 0.0f;
    g_last_feet_z = 0.0f;
    g_horiz_speed = 0.0f;
    g_have_last_feet = false;
    g_seed = static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count());
}

void Reset() {
    std::lock_guard lock(g_jump_mutex);
    g_state = {};
    g_motion = {};
    g_input = {};
    g_last_feet_x = 0.0f;
    g_last_feet_z = 0.0f;
    g_horiz_speed = 0.0f;
    g_have_last_feet = false;
}

void CaptureInput(bool pressed,bool crouch,bool allowed){
    std::lock_guard lock(g_jump_mutex);
    g_input.Publish(pressed,crouch,allowed);
}

MotionView MotionSnapshot() {
    std::lock_guard lock(g_jump_mutex);
    return g_motion;
}

bool IsAirborne() {
    std::lock_guard lock(g_jump_mutex);
    return g_state.is_airborne;
}

bool IsCrouching() {
    std::lock_guard lock(g_jump_mutex);
    return g_state.is_airborne && g_state.is_crouching;
}

bool IsAirborneUpward() {
    std::lock_guard lock(g_jump_mutex);
    return g_state.is_airborne && (g_state.velocity_y > 0.0f);
}

float CurrentVelocityY() {
    std::lock_guard lock(g_jump_mutex);
    return g_state.velocity_y;
}

float CurrentSpreadAngle() {
    std::lock_guard lock(g_jump_mutex);
    return ComputeJumpSpreadAngle(g_state);
}

void ApplyShotSpread(const float in_dir[3], float out_dir[3]) {
    float spread = 0.0f;
    uint32_t seed = 0;
    {
        std::lock_guard lock(g_jump_mutex);
        spread = ComputeJumpSpreadAngle(g_state);
        g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5;
        seed = g_seed;
    }
    ApplySpreadToDirection(in_dir, spread, seed, out_dir);
}

void Frame(float dt) {
    const uint8_t id = net::NetworkManager::Get().GetLocalPlayerId();
    const bool pvp_active = pvp::Enabled() && pvp::Ready() && pvp::CanPlay() && pvp::Health(id) > 0;
    const bool tdm_active = game::tdm::client_runtime::GameplayInputEnabled();
    const bool recording = game::mp::match::SpawnRecorderActive();
    if((!pvp_active && !tdm_active && !recording) || app::MenuOpen()){
        Reset();return;
    }
    uint32_t player = PlayerActor();
    if (!player) {
        Reset();
        return;
    }

    // Use the real simulation step dt (world + kTimerDt) so at 60 FPS gravity is integrated
    // with the exact frame delta (~0.01667s) matching the native position integrator,
    // instead of the 30 Hz nominal constant kGameFrameTime (0.03333s) which doubled gravity.
    if (const uint32_t world = kernel::R32(layout::kWorld)) {
        const float timer_dt = kernel::G<float>(world + layout::kTimerDt);
        if (std::isfinite(timer_dt) && timer_dt > 0.001f && timer_dt <= 0.1f) {
            dt = timer_dt;
        }
    }
    if (!std::isfinite(dt) || dt <= 0.0f || dt > 0.2f) dt = 0.0166f;
    dt = std::clamp(dt, 0.001f, 0.05f);

    float health = kernel::G<float>(player + 0x2F0);
    if (health <= 0.0f) {
        Reset();
        return;
    }

    const float feet_x = kernel::G<float>(player + 0xA0);
    const float feet_z = kernel::G<float>(player + 0xA8);
    float feet_y = kernel::G<float>(player + 0xA4);
    float eye_y = kernel::G<float>(player + 0x104);
    float eye_height = (feet_y > -100.0f && feet_y < 100.0f) ? (eye_y - feet_y) : 1.70f;
    bool grounded_flag = (kernel::G<uint8_t>(player + 0x3A0) != 0);

    std::lock_guard lock(g_jump_mutex);
    if (g_have_last_feet && std::isfinite(feet_x) && std::isfinite(feet_z)) {
        const float dx = feet_x - g_last_feet_x;
        const float dz = feet_z - g_last_feet_z;
        const float inst_speed = std::hypot(dx, dz) / dt;
        if (std::isfinite(inst_speed) && inst_speed <= 14.0f) {
            g_horiz_speed += (inst_speed - g_horiz_speed) * 0.55f;
        } else {
            g_horiz_speed = 0.0f;
        }
    } else {
        g_horiz_speed = 0.0f;
    }
    g_last_feet_x = feet_x;
    g_last_feet_z = feet_z;
    g_have_last_feet = true;

    g_motion={feet_x,feet_y,feet_z,g_state.velocity_y,g_state.is_airborne};
    const bool crouch_held=g_input.crouch;
    const bool on_ground_crouching=eye_height<coop::stance::kCrouchEyeHeight||crouch_held;
    UpdateTimers(g_state, dt);

    // Strictly edge-triggered jump request with short 90 ms buffer so pressing Space
    // 1-2 frames before touchdown feels responsive without auto-hopping while held.
    if (g_input.TakePress()) {
        g_state.jump_buffer_timer = kJumpBufferWindow;
    }
    const bool jump_wanted = g_state.jump_buffer_timer > 0.0f;

    // Check if player can jump: must be standing on the ground (no crouch-jumping from ground)
    if (jump_wanted && CanJump(g_state, grounded_flag, on_ground_crouching, true)) {
        TriggerJump(g_state, feet_y, g_horiz_speed);
        kernel::G<float>(player + 0x2E4) = g_state.velocity_y;
        kernel::G<uint8_t>(player + 0x3A0) = 0; // mark in air
        kernel::G<float>(player + 0xA4) += 0.015f; // gentle lift off ground plane without camera jolt
        LOGI("jump: trigger velocity=%.2f horiz_speed=%.2f feet_y=%.2f (standing takeoff)",
             g_state.velocity_y, g_horiz_speed, feet_y);
        game::mp::match::RecordSpawnPointOnJump(player);
    } else if (g_state.is_airborne) {
        // In the air, the player CAN crouch mid-air (CS:GO duck jump) if holding crouch key
        UpdateAirborne(g_state, dt, crouch_held);

        // Sync vertical velocity with the native actor
        kernel::G<float>(player + 0x2E4) = g_state.velocity_y;
        // Rising: keep the actor cleanly airborne across slopes/curbs so the native
        // movement tick never snaps vertical speed to zero mid-ascent.
        if ((g_state.velocity_y > 0.0f || g_state.air_time < 0.08f) && grounded_flag) {
            kernel::G<uint8_t>(player + 0x3A0) = 0;
            static uint32_t told = 0;
            if (told++ < 8) LOGI("jump: ground contact while rising cleared feet_y=%.2f v=%.2f", feet_y, g_state.velocity_y);
        }

        // Landing check: once past takeoff grace and descending onto native ground contact
        if (g_state.air_time >= 0.08f && g_state.velocity_y <= 0.0f && grounded_flag) {
            OnLanded(g_state);
            LOGI("jump: landed feet_y=%.2f air_time=%.3fs land_penalty=%.3frad",
                 feet_y, g_state.air_time, ComputeJumpSpreadAngle(g_state));
        }
    } else {
        // Not jumping, but monitor sudden airborne state (falling off ledge)
        if (!grounded_flag) {
            BeginFall(g_state,kernel::G<float>(player + 0x2E4),feet_y);
            g_state.is_crouching=crouch_held;
        }
    }
}

} // namespace game::coop::jump
