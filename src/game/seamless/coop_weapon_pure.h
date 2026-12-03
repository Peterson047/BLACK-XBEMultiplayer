#pragma once

#include <cstdint>

namespace coop {

// Protocol version for seamless co-op datagrams (v19 adds persistent equipped
// weapon wire ID to State so partners display their real gun without firing).
constexpr uint16_t kSeamlessCoopProtocol = 19;

// Pure state machine for syncing a remote co-op partner's native third-person
// weapon attachment model without replacing the native actor or its animations.
//
// Contract:
// - weapon_id == 0 means unarmed / unknown weapon: clears the attachment slot
//   instead of keeping a stale gun.
// - If a weapon model lookup returns 0 (streaming resource delayed or absent),
//   the attachment slot is cleared (never retaining the old wrong gun) and a
//   bounded retry is scheduled after kMissingModelRetryMs.
// - Actor changes (spawn, revive, checkpoint, level reload) force a fresh bind.
struct PartnerWeaponSync {
    static constexpr uint64_t kMissingModelRetryMs = 500;

    uint32_t actor = 0;
    uint8_t requested_weapon = 0;
    uint32_t applied_model = 0;
    bool initialized = false;
    uint64_t retry_at = 0;

    bool NeedsSync(uint32_t current_actor, uint8_t desired_weapon, uint64_t now_ms) const {
        if (!current_actor) return false;
        if (!initialized || actor != current_actor) return true;
        if (requested_weapon != desired_weapon) return true;
        if (desired_weapon != 0 && applied_model == 0 && now_ms >= retry_at) return true;
        return false;
    }

    void Record(uint32_t current_actor, uint8_t desired_weapon, uint32_t resolved_model, uint64_t now_ms) {
        actor = current_actor;
        requested_weapon = desired_weapon;
        applied_model = desired_weapon != 0 ? resolved_model : 0;
        initialized = current_actor != 0;
        retry_at = (desired_weapon != 0 && resolved_model == 0) ? (now_ms + kMissingModelRetryMs) : 0;
    }

    void Reset() {
        actor = 0;
        requested_weapon = 0;
        applied_model = 0;
        initialized = false;
        retry_at = 0;
    }
};

}  // namespace coop
