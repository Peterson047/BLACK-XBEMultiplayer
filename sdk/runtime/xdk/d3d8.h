#pragma once
#include <mutex>

#include "gpu/state.h"

namespace d3d {

gpu::State& State();
std::recursive_mutex& Lock();

// A hook on every vertex shader constant the title sets (hardware register,
// the four floats just stored): the game layer adjusts what a draw receives
// without patching the routines that compute it. Null: no hook.
using VertexConstantFilter = void (*)(uint32_t reg, float value[4]);
void SetVertexConstantFilter(VertexConstantFilter filter);

}  // namespace d3d
