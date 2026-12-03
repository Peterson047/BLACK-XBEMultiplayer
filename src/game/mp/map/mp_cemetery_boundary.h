#pragma once
#include "mp_map_def.h"

namespace game::mp::map {
// The cemetery arena's outline, recorded in the game with the spawn recorder
// (F4, out/recorded_boundary.txt). Empty until it is surveyed: no limit is
// enforced. Paste the recorded corners here, in order around the arena:
//     {98.48f, -316.22f},
inline constexpr BoundaryPoint kCemeteryBoundary[] = {
    {0.0f, 0.0f},  // placeholder: fewer than three corners is "no outline"
};
inline constexpr std::span<const BoundaryPoint> CemeteryBoundary() {
    return sizeof(kCemeteryBoundary) / sizeof(kCemeteryBoundary[0]) >= 3 ? std::span<const BoundaryPoint>(kCemeteryBoundary)
                                                                          : std::span<const BoundaryPoint>{};
}
}  // namespace game::mp::map
