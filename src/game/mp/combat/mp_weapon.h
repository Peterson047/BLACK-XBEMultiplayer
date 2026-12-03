#pragma once

#include "layout.h"

namespace game::coop {

void EnsureRemoteWeaponBanks();
// Mode-neutral private third-person weapon bank loader shared by TDM and
// campaign co-op. Never publishes duplicate names to first-person streaming.
void EnsureRemoteWeaponBanksForWorld(uint32_t epoch_key);
void ResetRemoteWeaponBanks();
uint32_t RemoteWeaponModel(uint32_t id);

// The catalogue is identical on both peers. Wire IDs are index + 1;
// zero means no known weapon. Guest addresses never cross the wire.
inline uint32_t WeaponEntryFromWire(uint32_t id) {
    const uint32_t manager = kernel::R32(0x002D12D0);
    const uint32_t catalogue = manager ? kernel::R32(manager) : 0;
    const uint32_t count = catalogue ? kernel::G<uint8_t>(catalogue + 1) : 0;
    const uint32_t entries = catalogue ? kernel::R32(catalogue + 4) : 0;
    return entries && id && id <= count ? entries + (id - 1) * 0x20 : 0;
}

inline uint32_t WeaponWireId(uint32_t weapon) {
    const uint32_t entry = weapon ? kernel::R32(weapon + 0xE8) : 0;
    if (!entry) return 0;
    for (uint32_t id = 1; id <= 255; ++id) {
        const uint32_t candidate = WeaponEntryFromWire(id);
        if (!candidate) break;
        if (kernel::R32(candidate) == kernel::R32(entry) &&
            kernel::R32(candidate + 4) == kernel::R32(entry + 4)) return id;
    }
    return 0;
}

bool LoadoutAvailable(uint32_t id);
void BeginNativeLoadout(uint32_t player, uint32_t id);
bool NativeLoadoutReady(uint32_t player, uint32_t id);
void ArenaStartingKit(uint32_t player, uint32_t match_key); // match start: release any leftover non-starting gun
void ResetArenaStartingKit();
uint32_t NativeOtherWeaponWireId(uint32_t player, uint32_t active_wire_id);
void RefillInventory(uint32_t player); // both guns: a full magazine and the starting reserve

}  // namespace game::coop
