#pragma once

#include <cstdint>
#include "xdk/hle.h"

namespace game::mp {

class ImpactSystem {
public:
    static ImpactSystem& Get();

    // Process a bullet fired by a player for client-side environment impact:
    // Traces raycast, emits tracer, draws bullet decal on floor/wall,
    // plays surface hit audio, generates sparks/debris, and shatters glass.
    void OnShotFired(const float origin[3], const float direction[3], float range,
                     uint32_t gun_entry, uint32_t shooter_actor);

    // Helpers
    static bool IsGlassOrShatterable(uint32_t object);
    static void ShatterObject(uint32_t object, const float point[3], const float dir[3], float damage);

private:
    ImpactSystem() = default;
};

} // namespace game::mp
