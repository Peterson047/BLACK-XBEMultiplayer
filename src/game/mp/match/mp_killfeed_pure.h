#pragma once

#include "mp_loadout_pure.h"

#include <string>
#include <vector>
#include <algorithm>
#include <cstdint>
#include <mutex>

namespace game::coop::pvp {

struct KillFeedEntry {
    uint8_t killer_id = 0;       // 0: host, 1: guest, 255: environment/suicide
    uint8_t victim_id = 0;       // 0: host, 1: guest
    std::string killer_name;
    std::string victim_name;
    std::string weapon_name;     // "AK47", "P90", "Boundary", etc.
    bool is_headshot = false;
    float time_remaining = 5.0f; // 5.0s on screen
    float total_duration = 5.0f;
    uint32_t match_id = 0;
};

inline std::string LookupWeaponName(uint32_t weapon_wire_id) {
    if (weapon_wire_id == 0xFFFF) return "Boundary";
    if (weapon_wire_id == 0xFFFE) return "Melee";
    if (const auto* w = LoadoutWeaponOf(weapon_wire_id)) {
        return w->name;
    }
    switch (weapon_wire_id) {
        case 1: return "DC3 Elite";
        case 2: return "Remington 870";
        case 3: return "Walther 2000";
        case 4: return "Uzi";
        case 5: return "G36C";
        case 6: return "AK47";
        case 7: return "SPAS 12";
        case 8: return "M249";
        case 9: return "MAC10 Elite";
        case 10: return "P90";
        case 11: return "RPG-7";
        case 12: return "Magnum";
        case 13: return "M16 A2";
        case 14: return "Grenade";
        case 15: return "Glock";
        case 16: return "MP5";
        default: break;
    }
    return "Unknown";
}

class KillFeedManager {
public:
    static constexpr size_t kMaxEntries = 5;
    static constexpr float kDefaultDuration = 5.0f;
    static constexpr float kFadeDuration = 0.8f;

    void Add(uint8_t killer_id, uint8_t victim_id,
             const std::string& killer_name, const std::string& victim_name,
             const std::string& weapon_name, bool is_headshot, uint32_t match_id) {
        std::lock_guard<std::mutex> lock(mutex_);
        KillFeedEntry entry;
        entry.killer_id = killer_id;
        entry.victim_id = victim_id;
        entry.killer_name = killer_name.empty() ? (killer_id == 0 ? "Host" : killer_id == 1 ? "Guest" : "World") : killer_name;
        entry.victim_name = victim_name.empty() ? (victim_id == 0 ? "Host" : "Guest") : victim_name;
        entry.weapon_name = weapon_name.empty() ? "Combat" : weapon_name;
        entry.is_headshot = is_headshot;
        entry.time_remaining = kDefaultDuration;
        entry.total_duration = kDefaultDuration;
        entry.match_id = match_id;

        entries_.insert(entries_.begin(), entry);
        if (entries_.size() > kMaxEntries) {
            entries_.resize(kMaxEntries);
        }
    }

    void Update(float dt) {
        if (dt <= 0.0f) return;
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& entry : entries_) {
            entry.time_remaining -= dt;
        }
        entries_.erase(
            std::remove_if(entries_.begin(), entries_.end(),
                           [](const KillFeedEntry& e) { return e.time_remaining <= 0.0f; }),
            entries_.end());
    }

    void Clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
    }

    std::vector<KillFeedEntry> Snapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return entries_;
    }

    size_t Size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return entries_.size();
    }

private:
    mutable std::mutex mutex_;
    std::vector<KillFeedEntry> entries_;
};

} // namespace game::coop::pvp
