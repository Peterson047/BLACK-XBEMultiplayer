#pragma once
#include "kernel/kernel.h"
#include <cmath>
namespace game::mouse {
// Shared with the desktop adaptation: raw counts, zoom-scaled degrees, no
// frame-time multiplier or emulated-stick acceleration. Guest code clamps pitch.
inline void ApplyLook(X86Context& ctx,float dx,float dy) {
    const float scale=0.05f*ctx.xmm[2].f[0];
    kernel::G<float>(ctx.esi+0x18)-=std::remainder(dx*scale,360.0f);
    kernel::G<float>(ctx.esi+0x1C)+=dy*scale;
}
}
