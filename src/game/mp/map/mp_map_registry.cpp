#include "mp_map_registry.h"
#include "mp_cemetery_spawns.h"
#include "mp_cemetery_boundary.h"
#include "common/dev_hooks.h"
#include <cstring>

namespace game::mp::map {

namespace {
// kVeblenskSpawnPoints itself is untouched (mp_match_pure.h) — this MapDef
// only points into it. Indices 0..7 are Team Black Ops, 8..15 Team Seventh
// Wave, exactly as TdmGameMode::GetSpawnRange used to carve out by hand.
MapDef MakeVeblenskMapDef() {
    const std::span<const SpawnPoint> all(coop::pvp::kVeblenskSpawnPoints);

    MapDef map;
    map.id = 1;
    map.name = "Veblensk City Street";
    map.native_level_index = 0;

    // Same corridor ValidateVeblenskSpawnPhysics (mp_match_pure.h) validates
    // against, and the same fall-to-death threshold mp_match.cpp's abyss
    // check uses; kept here as data for the mode/network side to read,
    // without changing either of those existing call sites.
    map.bounds_min[0] = -145.0f; map.bounds_min[1] = 20.0f;
    map.bounds_max[0] = -10.0f;  map.bounds_max[1] = 85.0f;
    map.abyss_y_min = -35.0f;
    map.abyss_y_max = 50.0f;

    map.team_spawns[0] = all.subspan(0, 8);
    map.team_spawns[1] = all.subspan(8, 8);
    return map;
}
} // namespace

MapRegistry& MapRegistry::Get() {
    static MapRegistry instance;
    return instance;
}

MapRegistry::MapRegistry() {
    Init();
}

void MapRegistry::Init() {
    if (!maps_.empty()) return;
    RegisterMap(MakeVeblenskMapDef());
    MapDef cemetery;
    cemetery.id = 2;
    cemetery.name = "Naszran Cemetery";
    cemetery.native_level_index = 5;
    // Envelope of recorded spawn positions, with a small margin. Arena
    // boundaries and campaign passage blockers still need a separate survey.
    cemetery.bounds_min[0] = -35.0f; cemetery.bounds_min[1] = -321.0f;
    cemetery.bounds_max[0] = 103.0f; cemetery.bounds_max[1] = -30.0f;
    cemetery.abyss_y_min = -35.0f;
    cemetery.abyss_y_max = 50.0f;
    cemetery.team_spawns[0] = kCemeteryBlackOpsSpawns;
    cemetery.team_spawns[1] = kCemeterySeventhWaveSpawns;
    cemetery.boundary = CemeteryBoundary();
    RegisterMap(cemetery);
    SetActiveMap(1);
    // Experimental local test only; public map selection is not enabled yet.
    const char* test_level = dev::Env("BLACK_TDM_TEST_LEVEL");
    if (test_level && std::strcmp(test_level, "5") == 0) SetActiveMap(2);
}

void MapRegistry::RegisterMap(const MapDef& map) {
    for (auto& m : maps_) {
        if (m->id == map.id) {
            *m = map;
            return;
        }
    }
    maps_.push_back(std::make_unique<MapDef>(map));
}

const MapDef* MapRegistry::Find(uint8_t id) const {
    for (const auto& m : maps_) {
        if (m->id == id) return m.get();
    }
    return nullptr;
}

bool MapRegistry::SetActiveMap(uint8_t id) {
    for (auto& m : maps_) {
        if (m->id == id) {
            active_map_.store(m.get(), std::memory_order_release);
            return true;
        }
    }
    return false;
}

const MapDef* MapRegistry::ActiveMap() const {
    const auto* active = active_map_.load(std::memory_order_acquire);
    if (!active && !maps_.empty()) return maps_.front().get();
    return active;
}

} // namespace game::mp::map
