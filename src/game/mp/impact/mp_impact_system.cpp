#include "mp_impact_system.h"
#include <cmath>
#include <cstring>
#include <algorithm>
#include "core/log.h"
#include "layout.h"
#include "mp_world.h"

namespace game::mp {

ImpactSystem& ImpactSystem::Get() {
    static ImpactSystem instance;
    return instance;
}

bool ImpactSystem::IsGlassOrShatterable(uint32_t object) {
    using namespace kernel;
    if (!object || !mem::IsCommitted(object)) return false;
    const uint32_t vtable = R32(object);
    if (!vtable || !mem::IsCommitted(vtable + 0x2C)) return false;
    return R32(vtable + 0x2C) == 0x001E8D80u; // kShatterImpact
}

void ImpactSystem::ShatterObject(uint32_t object, const float point[3], const float dir[3], float damage) {
    game::coop::World::Get().ShatterBreakable(object, point, dir, damage);
}

void ImpactSystem::OnShotFired(const float origin[3], const float direction[3], float range,
                               uint32_t gun_entry, uint32_t shooter_actor) {
    using namespace kernel;

    const uint32_t system = R32(0x002D1990);
    const uint32_t world = R32(layout::kWorld);
    if (!system || !world) return;

    if (!std::isfinite(range) || range <= 0.0f) range = 100.0f;
    range = std::min(range, 1000.0f);

    float start[4] = {origin[0], origin[1], origin[2], 1.0f};
    float end[4] = {origin[0] + direction[0] * range,
                    origin[1] + direction[1] * range,
                    origin[2] + direction[2] * range, 1.0f};

    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(start[i]) || !std::isfinite(end[i])) return;
    }

    static const uint32_t scratch = mem::AllocSystem(0x100, 16);
    if (!scratch) return;

    std::memcpy(HostPtr(scratch), start, 16);
    std::memcpy(HostPtr(scratch + 0x10), end, 16);
    std::memset(HostPtr(scratch + 0x20), 0, 0x40);

    auto& ctx = CurrentContext();
    const X86Context saved = ctx;

    // Raycast: 0x001DAFF0 returns position, normal, fraction, object, material in 0x40 result.
    // Mask 7 = 1 (static level geometry: floor, walls, ceiling) | 2 (world objects/glass/doors) | 4 (actors).
    ctx.eax = scratch;
    ctx.ecx = scratch + 0x10;
    const bool hit = (CallGuest(ctx, 0x001DAFF0,
                               {world, 7, shooter_actor, 1, scratch + 0x20}) & 0xFF) != 0;
    ctx = saved;

    const float fraction = hit ? G<float>(scratch + 0x40) : 1.0f;
    if (!std::isfinite(fraction) || fraction < 0.0f || fraction > 1.0f) return;

    float hit_pos[3];
    for (int i = 0; i < 3; ++i) {
        hit_pos[i] = origin[i] + direction[i] * range * fraction;
        G<float>(scratch + 0x10 + i * 4) = hit_pos[i];
    }

    // Tracer effect
    ctx.edx = system + 0x4E2C0;
    ctx.ebx &= ~0xFFu;
    CallGuest(ctx, 0x00168E20, {scratch, scratch + 0x10});
    ctx = saved;

    if (hit) {
        const uint32_t hit_object = R32(scratch + 0x44);
        // A pane already broken (kind 3, stage -1) still stops the ray, and the
        // native decal code dereferences its missing stage record whatever the
        // order: present the hit as plain surface (no object) instead.
        if (hit_object && mem::IsCommitted(hit_object + 0x1A4) && R32(hit_object + 0xC4) == 3 &&
            R32(hit_object + 0x1A4) == 0xFFFFFFFFu) {
            W32(scratch + 0x44, 0);
        }

        // 1. Full native impact presentation, on the object as the ray found it.
        // It comes before the shatter: the decal path (sub_00165AD0) reads the
        // object's stage record, which a broken pane no longer has - breaking
        // the glass first made it read [0+0x10] and crashed the host.
        // sub_0016A140 draws bullet decal, spawns dust/smoke/sparks, and plays 3D surface impact sound
        const uint32_t player = world + layout::kWorldPlayer;
        uint32_t actor_for_impact = shooter_actor;

        auto has_valid_weapon = [](uint32_t act) -> bool {
            using namespace kernel;
            if (!act || !mem::IsCommitted(act + 0x29C)) return false;
            const uint32_t w = R32(act + 0x29C);
            if (!w || !mem::IsCommitted(w + 0xE8)) return false;
            const uint32_t e = R32(w + 0xE8);
            return e && mem::IsCommitted(e);
        };

        if (!has_valid_weapon(actor_for_impact)) {
            if (has_valid_weapon(player)) {
                actor_for_impact = player;
            } else {
                actor_for_impact = 0;
            }
        }

        if (actor_for_impact) {
            const uint32_t effects = gun_entry ? R32(gun_entry + 0x10) : 0;
            uint32_t arg3 = 0, arg4 = 0;
            if (effects && mem::IsCommitted(effects + 0x58)) {
                arg3 = R32(effects + 0x54);
                arg4 = R32(effects + 0x58);
            } else {
                const uint32_t w = R32(actor_for_impact + 0x29C);
                const uint32_t e = w ? R32(w + 0xE8) : 0;
                const uint32_t fx = e ? R32(e + 0x10) : 0;
                if (fx && mem::IsCommitted(fx + 0x58)) {
                    arg3 = R32(fx + 0x54);
                    arg4 = R32(fx + 0x58);
                }
            }

            ctx.eax = scratch + 0x20; // Hit structure
            CallGuest(ctx, 0x0016A140, {system, actor_for_impact, arg3, arg4});
            ctx = saved;
        } else {
            // Fallback: spawn basic particle at hit point without weapon-dependent sub_0016A140
            ctx.ecx = scratch + 0x20;
            CallGuest(ctx, 0x0015F2E0, {});
            ctx = saved;
        }

        // 2. Then break glass or a shatterable prop for all observers
        if (hit_object && IsGlassOrShatterable(hit_object)) {
            ShatterObject(hit_object, hit_pos, direction, 100.0f);
        }
    }
}

} // namespace game::mp

// Safety guards against null-pointer dereferences in Xbox impact routines:
// Native sub_001516B0 and sub_00146960 assume param_2 (the shooter actor) has
// a valid weapon pointer at actor + 0x29C. When a remote puppet or unarmed actor
// triggers an impact, [actor + 0x29C] is 0, causing a segmentation fault when
// dereferencing *(actor + 0x29c) + 0xe8.
X86_EXTERN_FUNC(__imp__sub_001516B0);
X86_FUNC(sub_001516B0) {
    const uint32_t actor = ctx.edx;
    if (!actor || !mem::IsCommitted(actor) || !mem::IsCommitted(actor + 0x29C)) {
        ctx.esp += 8;
        return;
    }
    const uint32_t weapon = kernel::R32(actor + 0x29C);
    if (!weapon || !mem::IsCommitted(weapon) || !mem::IsCommitted(weapon + 0xE8)) {
        ctx.esp += 8;
        return;
    }
    const uint32_t entry = kernel::R32(weapon + 0xE8);
    if (!entry || !mem::IsCommitted(entry)) {
        ctx.esp += 8;
        return;
    }
    __imp__sub_001516B0(ctx, base);
}

X86_EXTERN_FUNC(__imp__sub_00146960);
X86_FUNC(sub_00146960) {
    const uint32_t actor = kernel::R32(ctx.esp + 8);
    if (!actor || !mem::IsCommitted(actor) || !mem::IsCommitted(actor + 0x29C)) {
        ctx.esp += 12;
        return;
    }
    const uint32_t weapon = kernel::R32(actor + 0x29C);
    if (!weapon || !mem::IsCommitted(weapon) || !mem::IsCommitted(weapon + 0xE8)) {
        ctx.esp += 12;
        return;
    }
    const uint32_t entry = kernel::R32(weapon + 0xE8);
    if (!entry || !mem::IsCommitted(entry)) {
        ctx.esp += 12;
        return;
    }
    __imp__sub_00146960(ctx, base);
}
