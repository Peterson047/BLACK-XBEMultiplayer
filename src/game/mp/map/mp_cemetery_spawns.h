#pragma once
#include "mp_map_def.h"

namespace game::mp::map {
// Recorded by the user on level 5. The earlier automated recorder sample
// (98.48, 0.74, -316.22) is deliberately excluded.
inline constexpr SpawnPoint kCemeteryBlackOpsSpawns[] = {
    {98.48f, 0.78f, -316.22f, 0.0f, "BO Point 1"},
    {81.56f, 0.78f, -307.36f, -48.0f, "BO Point 2"},
    {68.34f, 0.65f, -294.76f, -33.7f, "BO Point 3"},
    {57.07f, 0.60f, -286.74f, -15.3f, "BO Point 4"},
    {57.27f, 1.20f, -268.86f, -61.7f, "BO Point 5"},
    {44.68f, -0.02f, -271.67f, -17.9f, "BO Point 6"},
    {38.85f, -0.44f, -271.72f, -17.9f, "BO Point 7"},
    {59.73f, 0.44f, -259.61f, -26.3f, "BO Point 8"},
    {64.18f, 0.11f, -255.01f, -26.3f, "BO Point 9"},
    {68.89f, -0.08f, -255.70f, -27.6f, "BO Point 10"},
    {68.04f, 0.07f, -249.62f, -38.7f, "BO Point 11"},
};
inline constexpr SpawnPoint kCemeterySeventhWaveSpawns[] = {
    {8.36f, -0.10f, -43.22f, -168.6f, "SW Point 1"},
    {-3.11f, -0.11f, -34.93f, -174.3f, "SW Point 2"},
    {-11.19f, 0.40f, -35.37f, 172.8f, "SW Point 3"},
    {-23.84f, -0.24f, -36.72f, 174.1f, "SW Point 4"},
    {-30.80f, -0.31f, -46.22f, 174.5f, "SW Point 5"},
    {-23.71f, -0.19f, -50.64f, 162.8f, "SW Point 6"},
    {-5.25f, 0.50f, -51.52f, 179.6f, "SW Point 7"},
    {2.41f, 0.24f, -51.11f, -174.6f, "SW Point 8"},
};
} // namespace game::mp::map
