#pragma once
#include <cstdint>
namespace game::coop {
// Engine-thread only. Supplies the native Black Ops resource when the
// current mission does not contain it; never substitutes another faction.
bool EnsureBlackOpsBodyResource(uint32_t manager);
}
