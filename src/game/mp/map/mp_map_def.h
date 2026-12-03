#pragma once

#include "game/mp/match/mp_match_pure.h"
#include <cstdint>
#include <span>

namespace game::mp::map {

// Same struct game::coop::pvp::VeblenskSpawnPoint already is (x, y, z, yaw,
// name): aliased rather than duplicated so every existing kFooSpawnPoints[]
// table (and the tests that size-check it) stays the single source of truth,
// with a MapDef only slicing/pointing into it.
using SpawnPoint = coop::pvp::VeblenskSpawnPoint;

// A closed-off region of a map's native level that is not part of the arena
// for this mode (e.g. a campaign-only area). AABB is deliberately the
// simplest shape that does the job; collision against the real geometry is
// the game's own. Empty/unused until a map actually needs one.
// A corner of the arena's outline (x, z), in order around it.
struct BoundaryPoint {
    float x, z;
};

struct BlockedVolume {
    float min[3];
    float max[3];
    const char* reason;
};

// Everything that makes one map different from another. The modes (TDM,
// and any future mode) only ever consult the active MapDef; they never hold
// coordinates, base names or spawn counts of their own.
struct MapDef {
    uint8_t id = 0;                 // same value as discovery::Metadata.map / server.map
    const char* name = "";          // label for the server browser / UI
    uint8_t native_level_index = 0; // value written at game_obj + 0x2020C to load this map

    // Playable corridor (x, z) and valid Y range, same role as the literals
    // ValidateVeblenskSpawnPhysics/the abyss-fall check still use directly today.
    float bounds_min[2] = {0.0f, 0.0f};
    float bounds_max[2] = {0.0f, 0.0f};
    float abyss_y_min = 0.0f;
    float abyss_y_max = 0.0f;

    std::span<const SpawnPoint> team_spawns[2]; // [0]=team A, [1]=team B
    std::span<const BlockedVolume> blocked;     // closed passages/areas for this map
    // The arena's outline: outside it a player has a few seconds to come back
    // (mp_match.cpp). Empty: no outline, the level's own walls are the limit.
    std::span<const BoundaryPoint> boundary;

    // Inside the outline (or no outline at all), by the even-odd rule.
    bool InsideArena(float x, float z) const {
        if (boundary.size() < 3) return true;
        bool inside = false;
        for (size_t i = 0, j = boundary.size() - 1; i < boundary.size(); j = i++) {
            const auto& a = boundary[i];
            const auto& b = boundary[j];
            if ((a.z > z) != (b.z > z) && x < (b.x - a.x) * (z - a.z) / (b.z - a.z) + a.x) inside = !inside;
        }
        return inside;
    }

    std::span<const SpawnPoint> SpawnFor(uint8_t team) const {
        return team < 2 ? team_spawns[team] : std::span<const SpawnPoint>{};
    }
};

} // namespace game::mp::map
