#include "mp_weapon.h"
#include "mp_weapon_bank_pure.h"
#include "mp_adapter.h"
#include "mp_match.h"
#include "mp_map_registry.h"
#include "tdm_native_session.h"
#include "core/log.h"
#include "kernel/memory.h"
#include <array>
#include <cstring>
#include <vector>

namespace game::coop {
namespace {
struct Bank { const char* path;uint32_t memory=0,textures=0,models=0;bool failed=false; };
std::array<Bank,3> banks{{
    {"D:\\Levels\\Level_03\\Stg_0001\\guns.bin"},
    {"D:\\Levels\\Level_04\\Stg_0001\\guns.bin"},
    {"D:\\Levels\\Level_06\\Stg_0001\\guns.bin"},
}};
uint32_t registered_epoch=0,registered_world=0;
uint32_t arena_trimmed_world=0,arena_trimmed_key=0,arena_probe_at=0;
}
// Called on the engine thread. These self-contained banks retain their native
// relocated model/texture memory in GPU-addressable physical RAM for the process.
// Load once, with private dictionaries: native streaming must never resolve
// first-person resources against these third-person banks.
void EnsureRemoteWeaponBanksForWorld(uint32_t epoch) {
    using namespace kernel;
    const uint32_t world=R32(0x002D45D8);
    if(!world||!epoch||(world==registered_world&&epoch==registered_epoch))return;
    registered_world=world;registered_epoch=epoch;
    for(auto& bank:banks){
        if(bank.failed)continue;
        if(!bank.memory){
            std::vector<uint8_t> data;
            if(!ReadGameFile(bank.path,data)||!ValidWeaponBank(data)){
                bank.failed=true;LOGW("coop: weapon_bank result=invalid path=%s",bank.path);continue;
            }
            bank.memory=mem::AllocContiguous(uint32_t(data.size()),0,0xFFFFFFFFu,128);
            if(!bank.memory){LOGW("coop: weapon_bank result=allocation path=%s",bank.path);continue;}
            std::memcpy(HostPtr(bank.memory),data.data(),data.size());
            // Native material initialization resolves texture names through the
            // world's dictionaries, filtered by the current streaming arena.
            // Our persistent allocation is outside those arenas. Use native
            // unrestricted-load mode (13) and this bank alone while linking;
            // materials retain texture pointers after the world is restored.
            std::array<uint32_t,11> saved_textures{}, saved_models{};
            for(uint32_t i=0;i<11;++i){
                saved_textures[i]=R32(world+0xC64+i*4);
                saved_models[i]=R32(world+0xC90+i*4);
                W32(world+0xC64+i*4,0);
            }
            const uint32_t saved_load_mode=R32(0x002D1654);
            W32(0x002D1654,13);
            auto& ctx=CurrentContext();const auto saved=ctx;ctx.eax=bank.memory;
            CallGuest(ctx,0x000B5F20,{});ctx=saved;
            W32(0x002D1654,saved_load_mode);
            for(uint32_t i=0;i<11;++i){
                W32(world+0xC64+i*4,saved_textures[i]);
                W32(world+0xC90+i*4,saved_models[i]);
            }
            bank.textures=R32(bank.memory);bank.models=R32(bank.memory+4);
        }
        LOGI("coop: weapon_bank result=isolated path=%s epoch=%u models=%u textures=%u memory=%08X",bank.path,epoch,R32(bank.models+8),R32(bank.textures+8),bank.memory);
    }
}
void EnsureRemoteWeaponBanks() {
    if(!pvp::Enabled() && !tdm::native_session::Enabled())return;
    const uint32_t epoch = pvp::Enabled() ? Adapter::Get().Session().GetStartEpoch() : 1;
    EnsureRemoteWeaponBanksForWorld(epoch);
}
uint32_t RemoteWeaponModel(uint32_t id) {
    using namespace kernel;
    const uint32_t entry=WeaponEntryFromWire(id),world=R32(0x002D45D8);
    if(!entry||!world)return 0;
    auto& ctx=CurrentContext();const auto saved=ctx;
    const uint64_t key=CallGuest64(ctx,0x000C09F0,{R32(entry),R32(entry+4),0x48000000,0xE69A1DD7});
    const uint32_t model=CallGuest(ctx,0x001F83E0,{world,uint32_t(key),uint32_t(key>>32)});
    ctx=saved;
    if(model)return model;
    // These persistent AI resources belong only to remote bodies. Never expose
    // their duplicate names to the streaming first-person resource loader.
    for(const auto& bank:banks){
        if(!bank.models)continue;
        const uint32_t count=R32(bank.models+8), entries=R32(bank.models+12);
        if(!entries||count>128)continue;
        for(uint32_t i=0;i<count;++i){
            const uint32_t item=entries+i*16;
            if(R32(item)==uint32_t(key)&&R32(item+4)==uint32_t(key>>32))return R32(item+8);
        }
    }
    return 0;
}

bool LoadoutAvailable(uint32_t id) {
    using namespace kernel;
    const uint32_t entry = WeaponEntryFromWire(id);
    return entry && R32(entry + 8);
}

void BeginNativeLoadout(uint32_t player, uint32_t id) {
    using namespace kernel;
    if (!LoadoutAvailable(id)) return;
    const uint32_t inventory = player + 0x278, weapon = R32(player + 0x29C), slots = R32(inventory + 0x20);
    if (!weapon || !slots || R32(inventory + 0x38) || G<uint8_t>(weapon) == id - 1) return;
    const uint32_t count = G<uint8_t>(inventory + 0x42); if (count != 2) return;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t owned = R32(slots + i * 4);
        if (owned && G<uint8_t>(owned) == id - 1) {
            W32(inventory + 0x38, 2); G<float>(inventory + 0x3C) = 0;
            G<uint8_t>(inventory + 0x45) = 1; W32(weapon + 0xD8, 11); return;
        }
    }
    const uint32_t entry = WeaponEntryFromWire(id), def = R32(entry + 8), capacity = R32(def + 0x60);
    if (!capacity || capacity > 1000) return;
    if (R32(slots) && R32(slots + 4)) {
        const uint32_t current = G<uint8_t>(inventory + 0x43);
        if (current >= 2 || R32(slots + current * 4) != weapon) return;
        const uint32_t other = current ^ 1, retired = R32(slots + other * 4);
        const uint32_t manager = R32(0x002D12D0), pool = manager ? R32(manager + 4) : 0, flags = manager ? R32(manager + 8) : 0;
        if (!pool || !flags || retired < pool || (retired - pool) % 0x110 || (retired - pool) / 0x110 >= 128) return;
        const uint32_t index = (retired - pool) / 0x110;
        if (G<uint8_t>(flags + index) != 1) return;
        auto& ctx = CurrentContext(); const auto saved = ctx; ctx.ebx = retired;
        CallGuest(ctx, 0x001C2A30, {}); ctx = saved;
        G<uint8_t>(flags + index) = 0; W32(slots + other * 4, 0);
        if (R32(inventory + 0x28) == retired) W32(inventory + 0x28, weapon);
        LOGI("coop: loadout result=retired slot=%u weapon=%u pool=%u", other, uint32_t(G<uint8_t>(retired)) + 1, index);
    }
    G<uint8_t>(inventory + 0x44) = uint8_t(id - 1); G<uint16_t>(inventory + 0x40) = uint16_t(capacity);
    W32(inventory + 0x30, R32(entry)); W32(inventory + 0x34, R32(entry + 4));
    G<float>(inventory + 0x3C) = 1.0f; G<uint8_t>(inventory + 0x45) = 1;
    W32(inventory + 0x38, 1); W32(weapon + 0xD8, 11);
}

// A full magazine and the starting reserve for one gun of the inventory.
static bool RefillWeapon(uint32_t weapon) {
    using namespace kernel;
    if (!weapon || !mem::IsCommitted(weapon + 0x10B)) return false;
    const uint32_t def = R32(weapon + 0xEC), mag = R32(weapon + 0xF4), reserve = R32(weapon + 0xFC);
    if (!def || !mag || !reserve) return false;
    const uint32_t capacity = R32(def + 0x60), ammo = R32(def + 0x64);
    if (!capacity || capacity > 1000 || ammo >= 64) return false;
    G<uint16_t>(mag + 0x18) = uint16_t(capacity);
    G<uint16_t>(reserve + ammo * 2) = G<uint16_t>(0x00288D04 + ammo * 2);
    return true;
}

// Every match starts with only the starting pistol (DC3 Elite): campaign levels
// such as Cemetery hand out an Uzi alongside the pistol, and a rematch without a
// map reload leaves the prior match's primary gun in the second native slot.
// Once TickLocalLoadout puts the pistol in hand, release any other gun once
// per world and match.
void ArenaStartingKit(uint32_t player, uint32_t match_key) {
    using namespace kernel;
    if (!pvp::Enabled() || !player || !mem::IsCommitted(player + 0x2A0)) return;
    const uint32_t world = R32(0x002D45D8);
    if (!world || (world == arena_trimmed_world && match_key == arena_trimmed_key)) return;
    const uint32_t inventory = player + 0x278, weapon = R32(player + 0x29C), slots = R32(inventory + 0x20);
    if (++arena_probe_at <= 8)
        LOGI("coop: arena kit probe weapon=%08X wire=%u slots=%08X switching=%u count=%u current=%u s0=%08X s1=%08X",
             weapon, WeaponWireId(weapon), slots, R32(inventory + 0x38), uint32_t(G<uint8_t>(inventory + 0x42)),
             uint32_t(G<uint8_t>(inventory + 0x43)), slots ? R32(slots) : 0, slots ? R32(slots + 4) : 0);
    if (!weapon || !slots || R32(inventory + 0x38) || G<uint8_t>(inventory + 0x42) != 2) return;
    if (WeaponWireId(weapon) != 1) return;
    const uint32_t current = G<uint8_t>(inventory + 0x43);
    if (current >= 2 || R32(slots + current * 4) != weapon) return;
    const uint32_t other = current ^ 1, retired = R32(slots + other * 4);
    if (retired && G<uint8_t>(retired) != 0) {
        const uint32_t manager = R32(0x002D12D0), pool = manager ? R32(manager + 4) : 0, flags = manager ? R32(manager + 8) : 0;
        if (!pool || !flags || retired < pool || (retired - pool) % 0x110 || (retired - pool) / 0x110 >= 128) return;
        const uint32_t index = (retired - pool) / 0x110;
        if (G<uint8_t>(flags + index) != 1) return;
        const uint32_t gun = uint32_t(G<uint8_t>(retired)) + 1;
        auto& ctx = CurrentContext(); const auto saved = ctx; ctx.ebx = retired;
        CallGuest(ctx, 0x001C2A30, {}); ctx = saved;
        G<uint8_t>(flags + index) = 0; W32(slots + other * 4, 0);
        if (R32(inventory + 0x28) == retired) W32(inventory + 0x28, weapon);
        LOGI("coop: arena kit result=pistol released=%u slot=%u", gun, other);
    }
    arena_trimmed_world = world;
    arena_trimmed_key = match_key;
}

void ResetRemoteWeaponBanks() {
    registered_epoch = 0;
    registered_world = 0;
}

void ResetArenaStartingKit() {
    arena_trimmed_world = 0;
    arena_trimmed_key = 0;
    arena_probe_at = 0;
}

uint32_t NativeOtherWeaponWireId(uint32_t player, uint32_t active_wire_id) {
    using namespace kernel;
    if (!player || !mem::IsCommitted(player + 0x2A0)) return 0;
    const uint32_t inventory = player + 0x278, slots = R32(inventory + 0x20);
    if (!slots) return 0;
    const uint32_t count = G<uint8_t>(inventory + 0x42);
    for (uint32_t i = 0; i < count && i < 2; ++i) {
        const uint32_t owned = R32(slots + i * 4);
        if (!owned) continue;
        const uint32_t wire = WeaponWireId(owned);
        if (wire && wire != active_wire_id) return wire;
    }
    return 0;
}

void RefillInventory(uint32_t player) {
    using namespace kernel;
    if (!player || !mem::IsCommitted(player + 0x2A0)) return;
    const uint32_t inventory = player + 0x278, slots = R32(inventory + 0x20);
    const uint32_t count = slots ? G<uint8_t>(inventory + 0x42) : 0;
    for (uint32_t i = 0; i < count && i < 2; ++i) RefillWeapon(R32(slots + i * 4));
    RefillWeapon(R32(player + 0x29C));
}

bool NativeLoadoutReady(uint32_t player, uint32_t id) {
    using namespace kernel;
    const uint32_t weapon = R32(player + 0x29C);
    if (!weapon || R32(player + 0x278 + 0x38) || WeaponWireId(weapon) != id) return false;
    if (!RefillWeapon(weapon)) return false;
    G<uint8_t>(weapon + 0x10B) = 0;
    return true;
}
} // namespace game::coop
