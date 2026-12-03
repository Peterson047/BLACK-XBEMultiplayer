#include "mp_puppet_render.h"

#include <cstdlib>

#include "core/log.h"
#include "mp_puppet.h"
#include "mp_adapter.h"
#include "xdk/hle.h"

using namespace kernel;

namespace game::coop {

void RenderPartner(X86Context& ctx) {
    // 1EE950 is the first opaque-list call in sub_1EE820. Enqueue before
    // sorting any list, once per rendered frame, on the engine thread. The
    // animation debug text walk (180AA0) does not submit character meshes.
    if (R32(ctx.esp) != 0x001EE950) return;
    {
        // The draw of the partner by the mod is OFF by default: the engine
        // draws the body, because the body is registered in the list of
        // the render objects of the world (`world+0x4968`) and the
        // callback of that list is what calls the renderer of a character
        // (`0x001C6150`).
        //
        // The mod's own draw calls the renderer directly, without the list
        // and without the state the engine builds around it, and the
        // character comes out wrong.
        //
        // BLACK_COOP_BODY_RENDER=1 turns the mod's draw on, for the
        // diagnostic that compares the two.
        static const bool on = [] {
            const char* value = std::getenv("BLACK_COOP_BODY_RENDER");
            return value && value[0] == '1';
        }();
        if (!on) return;
    }
    if (!Adapter::Get().IsEnabled() ||
        Adapter::Get().Session().GetPhase() != net::coop::Phase::InMission) return;
    const uint32_t actor = Body::Get().Actor();
    if (!actor) return;
    const uint32_t descriptor = R32(actor + 0x320);
    const uint32_t anim = R32(actor + 0x328);
    if (R32(actor + 0x384) != 0 || !descriptor || !anim || R32(anim) != actor || !R32(descriptor) ||
        !R32(actor + 0x34C) || !R32(actor + 0x350)) return;

    // The native character renderer binds this actor's clip bones to its
    // material records and submits the level's immutable mesh resources.
    // Its ECX argument is the actor; the stack boolean enables full detail.
    // Keep all CPU state: the surrounding caller still needs SIMD/flags.
    const X86Context saved = ctx;
    ctx.ecx = actor;
    CallGuest(ctx, 0x001C6150, {1});
    ctx = saved;

    static uint32_t frames = 0;
    if (++frames == 1 || frames % 600 == 0) {
        LOGI("coop: body_render actor=0x%08X frames=%u meshes=%u mask=0x%08X",
             actor, frames, R32(R32(descriptor) + 0x24), R32(actor + 0x368));
    }
}

}
