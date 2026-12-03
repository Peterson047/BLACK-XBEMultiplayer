#pragma once

#include "net/tdm/combat_authority.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <optional>
#include <utility>

namespace net::tdm::movement {
using Vec3 = std::array<float, 3>;
enum MoveFlag : uint32_t { Crouch = 1, Aim = 2, Jump = 4 };
inline constexpr uint32_t kFlags = Crouch | Aim | Jump;
struct MoveIntent {
    combat::LifeRef expected_life;
    uint64_t sequence = 0;
    std::array<float, 2> axes{}; // right strafe, forward; normalized to unit disc
    float yaw = 0, pitch = 0; // radians, yaw right-positive, pitch up-positive
    uint32_t flags = 0;
};
struct MoveProfile {
    // Deliberately no balance defaults: these are explicit server settings.
    float walk_speed = 0, crouch_speed = 0, aim_speed = 0, radius = 0;
    float min_pitch = 0, max_pitch = 0, max_step = 0;
};
struct AcceptedRoot {
    ParticipantRef owner;
    combat::LifeRef life;
    Vec3 position{};
    float yaw = 0, pitch = 0;
    uint32_t flags = 0;
    uint64_t last_sequence = 0, accepted_ms = 0, server_tick = 0;
};
struct SweepRequest {
    ParticipantRef owner;
    combat::LifeRef life;
    Vec3 from{}, proposed_displacement{};
    float yaw = 0, pitch = 0, radius = 0, dt_seconds = 0;
    float max_travel = 0, max_step = 0;
    uint32_t flags = 0;
};
enum class MoveStatus {
    Accepted, InvalidOwner, Unspawned, StaleLife, InvalidIntent, InvalidSequence,
    StaleSequence, ClockRegressed, InconsistentTick, Cooldown, BackendRejected,
    StateChanged, Busy
};
struct MoveResult {
    MoveStatus status = MoveStatus::InvalidOwner;
    std::optional<AcceptedRoot> root;
    bool sequence_consumed = false;
};

// Authority-thread owner; no client clock/position, transport, HP mutations,
// interpolation or camera access. The resolver must validate the FULL owner
// through Participants/Bindings and return only its current movement-enabled
// life (the caller decides death/competition policy). It must not mutate/reenter
// this object. A resolver exception fails closed.
//
// Apply integrates only the submitted input, never a held state between calls.
// Server tick IDs must remain monotonic across map changes. All owners sharing
// one tick must share its server timestamp. At most one validated attempt per
// owner/tick is permitted; frequency cannot manufacture elapsed time. Elapsed
// time is measured since spawn/previous attempt and capped to 100 ms, with no
// catch-up bank. Backend rejection consumes that sequence/tick/time budget.
//
// Sweep is trusted server geometry: resolve capsule/ground/stairs and return
// accepted feet. It may project vertically by max_step + max_travel, but may not
// exceed the horizontal speed budget. These bounds alone are NOT collision or
// gravity. Jump is an intention for that backend, not a generated jump impulse.
class MovementAuthority {
public:
    using LifeResolver = std::function<std::optional<combat::LifeRef>(const ParticipantRef&)>;
    using Sweep = std::function<std::optional<Vec3>(const SweepRequest&)>;
    explicit MovementAuthority(LifeResolver resolve) : resolve_(std::move(resolve)) {}
    MovementAuthority(const MovementAuthority&) = delete;
    MovementAuthority& operator=(const MovementAuthority&) = delete;

    // Trusted server spawn only. A repeated spawn of the same owner/life is
    // refused so it cannot reset sequence/time or teleport an existing life.
    bool Spawn(const ParticipantRef& owner, combat::LifeRef life, const Vec3& position,
               float yaw, float pitch, uint64_t now_ms, const MoveProfile& profile) {
        if (busy_) return false;
        Guard guard(busy_);
        if (!owner.Valid() || !ValidLife(life) || !ValidProfile(profile) || !Finite(position) ||
            !std::isfinite(yaw) || !std::isfinite(pitch) || (have_time_ && now_ms < last_time_)) return false;
        const auto current = Resolve(owner);
        if (!current || *current != life) return false;
        auto& previous = entries_[owner.slot];
        if (previous && previous->root.owner == owner && previous->root.life == life) return false;
        Entry entry;
        entry.root = {owner, life, position, WrapYaw(yaw), std::clamp(pitch, profile.min_pitch, profile.max_pitch),
                      0, 0, now_ms, 0};
        entry.profile = profile; entry.last_attempt_ms = now_ms;
        previous = entry;
        have_time_ = true; last_time_ = now_ms;
        return true;
    }
    MoveResult Apply(const ParticipantRef& owner, const MoveIntent& intent,
                     uint64_t server_tick, uint64_t now_ms, const Sweep& sweep) {
        if (busy_) return {MoveStatus::Busy, {}, false};
        Guard guard(busy_);
        if (!owner.Valid()) return {MoveStatus::InvalidOwner, {}, false};
        const auto current = Resolve(owner);
        if (!current || !ValidLife(*current)) return {MoveStatus::InvalidOwner, {}, false};
        auto& slot = entries_[owner.slot];
        if (!slot || slot->root.owner != owner) return {MoveStatus::Unspawned, {}, false};
        auto& entry = *slot;
        if (intent.expected_life != *current || entry.root.life != *current)
            return {MoveStatus::StaleLife, {}, false};
        if (!intent.sequence) return {MoveStatus::InvalidSequence, {}, false};
        if (intent.sequence <= entry.last_processed) return {MoveStatus::StaleSequence, {}, false};
        if (!std::isfinite(intent.axes[0]) || !std::isfinite(intent.axes[1]) ||
            !std::isfinite(intent.yaw) || !std::isfinite(intent.pitch) || (intent.flags & ~kFlags))
            return {MoveStatus::InvalidIntent, {}, false};
        // Clock rejection never consumes a sequence or changes movement state.
        if ((have_time_ && now_ms < last_time_) || now_ms < entry.last_attempt_ms ||
            (have_tick_ && server_tick < last_tick_)) return {MoveStatus::ClockRegressed, {}, false};
        if (!server_tick || (have_tick_ && server_tick == last_tick_ && now_ms != tick_ms_))
            return {MoveStatus::InconsistentTick, {}, false};
        have_time_ = true; last_time_ = now_ms;
        have_tick_ = true; last_tick_ = server_tick; tick_ms_ = now_ms;
        if ((entry.have_attempt && entry.last_attempt_tick == server_tick) || now_ms == entry.last_attempt_ms)
            return {MoveStatus::Cooldown, {}, false};
        const uint64_t elapsed = std::min<uint64_t>(now_ms - entry.last_attempt_ms, 100);
        const double dt = double(elapsed) / 1000;
        const auto& profile = entry.profile;
        float speed = profile.walk_speed;
        if (intent.flags & Crouch) speed = profile.crouch_speed;
        if (intent.flags & Aim) speed = (intent.flags & Crouch) ? std::min(speed, profile.aim_speed) : profile.aim_speed;
        const double speed_budget = double(speed) * dt;
        const double length = std::hypot(double(intent.axes[0]), double(intent.axes[1]));
        const double maximum = speed_budget * std::min(length, 1.0);
        const double scale = length > 1 ? 1 / length : 1;
        const double right = double(intent.axes[0]) * scale;
        const double forward = double(intent.axes[1]) * scale;
        const float yaw = WrapYaw(intent.yaw);
        const float pitch = std::clamp(intent.pitch, profile.min_pitch, profile.max_pitch);
        // Facing +Z at yaw zero; right basis (cos(yaw), 0, -sin(yaw)).
        Vec3 displacement{float((right * std::cos(double(yaw)) + forward * std::sin(double(yaw))) * speed_budget),
                          0, float((-right * std::sin(double(yaw)) + forward * std::cos(double(yaw))) * speed_budget)};
        entry.have_attempt = true; entry.last_attempt_tick = server_tick;
        entry.last_attempt_ms = now_ms; entry.last_processed = intent.sequence;
        if (!Finite(displacement) || !sweep) return {MoveStatus::BackendRejected, {}, true};
        SweepRequest request{owner, *current, entry.root.position, displacement, yaw, pitch, profile.radius,
                             float(dt), float(maximum), profile.max_step, intent.flags};
        std::optional<Vec3> accepted;
        bool backend_failed = false;
        try { accepted = sweep(request); } catch (...) { backend_failed = true; }
        // A callback can trigger external disconnect, respawn or map teardown.
        // Never commit that callback's old-life answer into a replacement.
        const auto after = Resolve(owner);
        if (!after || *after != *current) return {MoveStatus::StateChanged, {}, true};
        if (backend_failed || !accepted || !Finite(*accepted)) return {MoveStatus::BackendRejected, {}, true};
        const double dx = double((*accepted)[0]) - entry.root.position[0];
        const double dz = double((*accepted)[2]) - entry.root.position[2];
        const double dy = std::fabs(double((*accepted)[1]) - entry.root.position[1]);
        // Fixed small numeric tolerance, never scaled by world coordinates or
        // client axes. The backend cannot turn an invalid answer into a warp.
        constexpr double tolerance = 0.00001;
        if (std::hypot(dx, dz) > maximum + tolerance || dy > double(profile.max_step) + maximum + tolerance)
            return {MoveStatus::BackendRejected, {}, true};
        entry.root.position = *accepted;
        entry.root.yaw = yaw; entry.root.pitch = pitch; entry.root.flags = intent.flags;
        entry.root.last_sequence = intent.sequence; entry.root.accepted_ms = now_ms; entry.root.server_tick = server_tick;
        return {MoveStatus::Accepted, entry.root, true};
    }
    std::optional<AcceptedRoot> Inspect(const ParticipantRef& owner) const {
        if (busy_ || !owner.Valid()) return {};
        Guard guard(busy_);
        const auto& entry = entries_[owner.slot];
        if (!entry || entry->root.owner != owner) return {};
        const auto current = Resolve(owner);
        return current && *current == entry->root.life ? std::optional{entry->root} : std::nullopt;
    }
    // May be used after disconnect; full-owner comparison preserves a reused slot.
    bool Remove(const ParticipantRef& owner) {
        if (busy_ || !owner.Valid()) return false;
        Guard guard(busy_);
        auto& entry = entries_[owner.slot];
        if (!entry || entry->root.owner != owner) return false;
        entry.reset(); return true;
    }
private:
    struct Guard {
        bool& busy;
        explicit Guard(bool& value) : busy(value) { busy = true; }
        ~Guard() { busy = false; }
    };
    struct Entry {
        AcceptedRoot root;
        MoveProfile profile;
        uint64_t last_processed = 0, last_attempt_ms = 0, last_attempt_tick = 0;
        bool have_attempt = false;
    };
    LifeResolver resolve_;
    std::array<std::optional<Entry>, kClientCapacity> entries_{};
    mutable bool busy_ = false;
    uint64_t last_time_ = 0, last_tick_ = 0, tick_ms_ = 0;
    bool have_time_ = false, have_tick_ = false;
    static bool ValidLife(combat::LifeRef life) { return life.entity.value && life.generation; }
    static bool Finite(const Vec3& position) {
        return std::all_of(position.begin(), position.end(), [](float value) { return std::isfinite(value); });
    }
    static bool ValidProfile(const MoveProfile& profile) {
        const float values[]{profile.walk_speed, profile.crouch_speed, profile.aim_speed, profile.radius,
                             profile.min_pitch, profile.max_pitch, profile.max_step};
        for (float value : values) if (!std::isfinite(value)) return false;
        constexpr float half_pi = 1.5707963267948966f;
        return profile.walk_speed > 0 && profile.crouch_speed > 0 && profile.aim_speed > 0 && profile.radius > 0 &&
               profile.min_pitch >= -half_pi && profile.max_pitch <= half_pi && profile.min_pitch <= profile.max_pitch &&
               profile.max_step >= 0;
    }
    static float WrapYaw(float yaw) { return float(std::remainder(double(yaw), 6.2831853071795864769)); }
    std::optional<combat::LifeRef> Resolve(const ParticipantRef& owner) const {
        if (!resolve_) return {};
        try { return resolve_(owner); } catch (...) { return {}; }
    }
};
} // namespace net::tdm::movement
