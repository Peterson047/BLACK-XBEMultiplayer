#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace game::mp::match {

// Host-owned regeneration clock. Eligibility (TDM, playing, alive, loaded,
// equipped, and server setting) is supplied by the match, never by a client.
class HealthRegen {
public:
    static constexpr uint64_t kDelayMs = 5000;
    static constexpr float kHealthPerSecond = 10.0f;
    static constexpr uint64_t kMaxStepMs = 250; // do not bank stalls/loading time

    void Reset(uint64_t now) { last_damage_ = last_update_ = now; }
    void Damaged(uint64_t now) { Reset(now); }

    float Advance(uint64_t now, float health, bool eligible) {
        if (now < last_update_ || now < last_damage_) {
            Reset(now);
            return health;
        }
        const uint64_t elapsed = std::min(now - last_update_, kMaxStepMs);
        last_update_ = now;
        if (!eligible || !std::isfinite(health) || health <= 0 || health >= 100 ||
            now - last_damage_ <= kDelayMs) return health;
        // Only the portion of this update AFTER the damage delay counts.
        // Disabled/ineligible intervals are consumed above, not banked.
        const uint64_t healing_ms = std::min(elapsed, now - last_damage_ - kDelayMs);
        return std::min(100.0f, health + float(healing_ms) * (kHealthPerSecond / 1000.0f));
    }

private:
    uint64_t last_damage_ = 0, last_update_ = 0;
};

} // namespace game::mp::match
