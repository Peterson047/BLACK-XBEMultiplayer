#pragma once
#include <cstdint>

namespace game::coop::pvp {
enum class LoadoutCategory : uint8_t { Pistols, Smgs, Rifles };
struct LoadoutWeapon {
    uint32_t id, key_a, key_b;
    const char* name;
    LoadoutCategory category;
};
inline constexpr LoadoutWeapon kLoadoutWeapons[] = {
    {1, 0x182C0000, 0x544614B7, "DC3 Elite", LoadoutCategory::Pistols},
    {12, 0x10FD0000, 0x54461439, "Magnum", LoadoutCategory::Pistols},
    {15, 0x79860000, 0x54461357, "Glock", LoadoutCategory::Pistols},
    {4, 0x80DB8000, 0x54461523, "Uzi", LoadoutCategory::Smgs},
    {9, 0x31830000, 0x54461523, "MAC10 Elite", LoadoutCategory::Smgs},
    {10, 0x487F8000, 0x544614A4, "P90", LoadoutCategory::Smgs},
    {16, 0x1FFA0000, 0x54461441, "MP5", LoadoutCategory::Smgs},
    {6, 0x97C60000, 0x54461272, "AK47", LoadoutCategory::Rifles},
    {5, 0xD7970000, 0x5446127A, "G36C", LoadoutCategory::Rifles},
    {13, 0x5B1E8000, 0x5446142A, "M16 A2", LoadoutCategory::Rifles},
    {3, 0xB8230000, 0x54461524, "Walther 2000", LoadoutCategory::Rifles},
};
inline const LoadoutWeapon* LoadoutWeaponOf(uint32_t id) {
    for (const auto& weapon : kLoadoutWeapons) if (weapon.id == id) return &weapon;
    return nullptr;
}
// Opening has a deadline; an already-open menu can finish after that time.
struct SpawnArmoryWindow {
    uint64_t until = 0;
    bool moved = false, open = false;
    void Reset(uint64_t now) { until = now + 5000; moved = open = false; }
    uint32_t Remaining(uint64_t now) const { return !moved && now < until ? uint32_t(until-now) : 0; }
    bool CanOpen(uint64_t now) const { return Remaining(now) != 0; }
    bool Open(uint64_t now) { if (!CanOpen(now)) return false; open = true; return true; }
    void Close() { open = false; }
    void Move() { moved = true; open = false; }
    bool CanSelect() const { return open && !moved; }
};
// Initial equipment plus host-authorized replacements. A retry replaces a pending request;
// delayed acknowledgements cannot confirm a different request or life.
struct SpawnLoadout {
    uint32_t generation = 0, request = 0, weapon = 0;
    bool ready = false;
    uint32_t confirmed_request = 0;
    void Reset(uint32_t life) { *this = {}; generation = life; }
    bool Select(uint32_t life, uint32_t sequence, uint32_t id, bool allow_ready = false) {
        if (!generation || life != generation || (ready && !allow_ready) || !sequence || !LoadoutWeaponOf(id)) return false;
        if (request && (sequence - request == 0 || sequence - request >= 0x80000000u)) return false;
        request = sequence; weapon = id; return true;
    }
    bool Matches(uint32_t life, uint32_t sequence, uint32_t id) const {
        return generation && generation == life && request && request == sequence && weapon == id;
    }
    bool Confirm(uint32_t life, uint32_t sequence, uint32_t id) {
        if (!Matches(life, sequence, id)) return false;
        ready = true; confirmed_request = request; return true;
    }
};
} // namespace game::coop::pvp
