#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "core/log.h"
#include "mp_puppet.h"
#include "mp_world_pure.h"
#include "layout.h"
#include "multiplayer.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"

using namespace kernel;

// A probe of the draw of a character.
//
// The renderer of a character (`0x001C6150`) reads the bones of the clip and
// never the transform of the actor. So the place of the character on the
// screen lives in the root bone, and a body that does not put its transform
// there is drawn at the origin of the world: half inside the floor, and
// fighting with it for the depth.
//
// This probe says where the pieces are. It is quiet unless
// BLACK_COOP_PROBE_DRAW is 1, and it changes nothing.

namespace {

// The three rows of a matrix, in one line: the basis of a character is
// what says if it stands up or lies down.
std::string Matrix(const void* at) {
    const float* m = static_cast<const float*>(at);
    std::string out;
    for (int i = 0; i < 12; ++i) {
        if (i) out += ",";
        out += game::coop::LogNumber(m[i]);
    }
    return out;
}

bool ProbeOn() {
    static const bool on = [] {
        const char* value = std::getenv("BLACK_COOP_PROBE_DRAW");
        return value && value[0] == '1' && value[1] == '\0';
    }();
    return on;
}

void LogActor(uint32_t actor) {
    static uint32_t frames = 0;
    if (++frames != 1 && frames % 60 != 0) return;

    const uint32_t anim = R32(actor + 0x328);
    const uint32_t clip = anim ? R32(anim + 0x54) : 0;
    // The transform of the actor: the position, in the fourth row of the
    // matrix.
    const float ax = G<float>(actor + 0xA0);
    const float ay = G<float>(actor + 0xA4);
    const float az = G<float>(actor + 0xA8);
    // The root bone of the controller of the animation, and the root bone
    // of the clip.
    // A RenderWare matrix keeps its translation in the LAST row: the first
    // three floats are the basis, which is the identity for a character
    // standing still.
    const float root_x = anim ? G<float>(anim + 0x180) : 0.0f;
    const float root_y = anim ? G<float>(anim + 0x184) : 0.0f;
    const float root_z = anim ? G<float>(anim + 0x188) : 0.0f;
    const float root_w = anim ? G<float>(anim + 0x18C) : 0.0f;
    const float bone_x = clip ? G<float>(clip + 0x50 + 0x30) : 0.0f;
    const float bone_y = clip ? G<float>(clip + 0x50 + 0x34) : 0.0f;
    const float bone_z = clip ? G<float>(clip + 0x50 + 0x38) : 0.0f;
    const bool ours = actor == game::coop::Body::Get().Actor();
    // The AI controller of the actor, and the fields the gather of the
    // bones reads from it.
    const uint32_t ai = R32(actor + 0x324);
    // The fields the render path reads, so that the body and a soldier of
    // the level can be compared side by side.
    LOGI("%s", game::coop::FormatLog("draw_fields", {{"actor", std::to_string(actor)},
                                                       {"ours", ours ? "1" : "0"},
                                                       {"detail", std::to_string(R32(actor + 0x348))},
                                                       {"mask", std::to_string(R32(actor + 0x368))},
                                                       {"skin_a", std::to_string(R32(actor + 0x34C))},
                                                       {"skin_b", std::to_string(R32(actor + 0x350))},
                                                       {"size_37c", std::to_string(G<uint16_t>(actor + 0x37C))},
                                                       {"size_37e", std::to_string(G<uint16_t>(actor + 0x37E))},
                                                       {"mat", std::to_string(R32(actor + 0x60))},
                                                       {"anim", std::to_string(anim)},
                                                       {"clip", std::to_string(clip)},
                                                       {"set", std::to_string(anim ? R32(anim + 0x50) : 0)},
                                                       {"anim_234", std::to_string(anim ? G<uint8_t>(anim + 0x234) : 0)},
                                                       {"anim_ac", std::to_string(anim ? R32(anim + 0xAC) : 0)},
                                                       {"model", std::to_string(R32(actor + 0xB4))},
                                                       {"model_b8", std::to_string(R32(actor + 0xB8))},
                                                       {"ai", std::to_string(ai)},
                                                       {"ai_48", std::to_string(ai ? G<uint8_t>(ai + 0x48) : 0)},
                                                       {"ai_40", std::to_string(ai ? G<uint8_t>(ai + 0x40) : 0)},
                                                       {"ai_70", (ai ? game::coop::LogNumber(G<float>(ai + 0x70)) + "," +
                                                                                       game::coop::LogNumber(G<float>(ai + 0x74)) + "," +
                                                                                       game::coop::LogNumber(G<float>(ai + 0x78)) + "," +
                                                                                       game::coop::LogNumber(G<float>(ai + 0x7C)) : "none")},
                                                       {"ai_10", (ai ? game::coop::LogNumber(G<float>(ai + 0x10)) : "none")},
                                                       {"ai_20", (ai ? game::coop::LogNumber(G<float>(ai + 0x20)) : "none")},
                                                       {"ai_60", (ai ? game::coop::LogNumber(G<float>(ai + 0x60)) + "," +
                                                                                       game::coop::LogNumber(G<float>(ai + 0x64)) + "," +
                                                                                       game::coop::LogNumber(G<float>(ai + 0x68)) + "," +
                                                                                       game::coop::LogNumber(G<float>(ai + 0x6C)) : "none")},
                                                       {"unit", std::to_string(R32(actor + 0x320))},
                                                       {"unit_0", std::to_string(R32(actor + 0x320) ? R32(R32(actor + 0x320)) : 0)},
                                                       {"unit_24", std::to_string(R32(actor + 0x320) ? R32(R32(actor + 0x320) + 0x24) : 0)},
                                                       {"unit_3c", std::to_string(R32(actor + 0x320) ? R32(R32(actor + 0x320) + 0x3C) : 0)},
                                                       {"unit_44", std::to_string(R32(actor + 0x320) ? R32(R32(actor + 0x320) + 0x44) : 0)}})
                   .c_str());
    LOGI("%s", game::coop::FormatLog("draw_probe", {{"actor", std::to_string(actor)},
                                                      {"ours", ours ? "1" : "0"},
                                                      {"actor_pos", std::to_string(ax) + "," + std::to_string(ay) + "," + std::to_string(az)},
                                                      {"clip_root", clip ? Matrix(HostPtr(clip + 0x50)) : "none"},
                                                      {"clip_f20", clip ? std::to_string(R32(clip + 0x20)) + "," + std::to_string(R32(clip + 0x24)) + "," + std::to_string(R32(clip + 0x28)) + "," + std::to_string(R32(clip + 0x2C)) : "none"},
                                                      {"clip_f8c", clip ? std::to_string(R32(clip + 0x8C)) + "," + std::to_string(R32(clip + 0x90)) + "," + std::to_string(R32(clip + 0x94)) + "," + std::to_string(R32(clip + 0x98)) : "none"},
                                                      {"clip_f9c", clip ? std::to_string(R32(clip + 0x9AC)) + "," + std::to_string(R32(clip + 0x99C)) : "none"},
                                                      {"clip_tr0", clip ? std::to_string(R32(clip + 0x90)) + "," + std::to_string(R32(clip + 0x94)) + "," + std::to_string(R32(clip + 0x98)) + "," + std::to_string(R32(clip + 0x9C)) + "," + std::to_string(R32(clip + 0xA0)) + "," + std::to_string(R32(clip + 0xA4)) : "none"},
                                                      {"actor_basis", Matrix(HostPtr(actor + 0x70))},
                                                      {"root", std::to_string(root_x) + "," + std::to_string(root_y) + "," + std::to_string(root_z)},
                                                      {"bone", std::to_string(bone_x) + "," + std::to_string(bone_y) + "," + std::to_string(bone_z)},
                                                      {"bone_w", game::coop::LogNumber(root_w)},
                                                      {"state", std::to_string(R32(actor + 0x384))},
                                                      {"owner", std::to_string(anim ? R32(anim) : 0)},
                                                      {"clip", std::to_string(clip)}})
                   .c_str());
}

}  // namespace

X86_EXTERN_FUNC(__imp__sub_001C6150);
X86_FUNC(sub_001C6150) {
    const uint32_t actor = ctx.ecx;
    // Presentation-only fixture: leave every native actor tick and hit intact,
    // but keep campaign soldiers from obscuring the remote muzzle in captures.
    static const bool isolate = [] {
        const char* value = dev::Env("BLACK_COOP_TEST_ISOLATE_BODY");
        return value && std::strcmp(value, "1") == 0;
    }();
    if (isolate && actor != game::coop::Body::Get().Actor()) {
        ctx.esp += 8;  // native ret 4: return address and render argument
        return;
    }
    if (ProbeOn() && actor) LogActor(actor);
    __imp__sub_001C6150(ctx, base);
    auto& body = game::coop::Body::Get();
    const uint32_t flash = body.MuzzleFlashActor();
    // Native character drawing skips muzzle submission for an actor with
    // no weapon (+29C): 1C6320 jumps directly to1C6333. Submit the body's
    // flash explicitly here, with the draw lists already prepared.
    // The effect's mesh (the resource of +0x35C, the one the activation
    // gives a soldier) comes out as a dark cone in the partner's hand: the
    // native soldiers never submit it (their weapon's +0x108 stays 0). The
    // partner's flash is the gun's shot event at the muzzle
    // (Body::PlayGunSound); BLACK_COOP_FLASH_MESH=1 submits the mesh too,
    // for the diagnostic.
    static const bool mesh = [] { const char* v = std::getenv("BLACK_COOP_FLASH_MESH"); return v && v[0] == '1'; }();
    if (mesh && actor == body.Actor() && flash && body.MuzzleFlashActive()) {
        const uint32_t resource = R32(flash + 0x35C);
        if (!resource || !R32(resource + 0x24)) return;
        const X86Context saved = ctx;
        ctx.edi = flash;
        CallGuest(ctx, 0x001C5490, {});
        ctx = saved;
        static uint32_t logged = 0;
        if (logged++ < 8 || (isolate && logged % 60 == 0)) {
            if (isolate) LOGI("coop: muzzle_matrix %s type=%u primitive=%08X light=%08X",
                              Matrix(HostPtr(flash+0x110)).c_str(),
                              G<uint8_t>(R32(resource+0x38)+G<int16_t>(R32(resource+0x20))),
                              R32(resource+0x1C), R32(flash+0x2C8));
            float sx = 0, sy = 0, distance = 0;
            const bool visible = game::MultiplayerManager::Get().WorldToScreen(
                game::Vec3(G<float>(flash+0x140), G<float>(flash+0x144), G<float>(flash+0x148)), sx, sy, distance);
            LOGI("coop: body what=muzzle_draw resource=%08X elements=%u pos=%.3f,%.3f,%.3f screen=%.1f,%.1f visible=%d",
                              resource, R32(resource + 0x24), G<float>(flash + 0x140),
                              G<float>(flash + 0x144), G<float>(flash + 0x148), sx, sy, visible);
        }
    }
}
