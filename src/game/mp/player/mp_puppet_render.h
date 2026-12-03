#pragma once

struct X86Context;

namespace game::coop {
// Enqueue the remote character before the frame's opaque mesh lists are drawn.
void RenderPartner(X86Context& ctx);
}
