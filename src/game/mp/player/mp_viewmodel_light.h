#pragma once
// The gun in the hands takes its shine (the vertex shader's specular registers
// -75..-73) from the level's lighting material. The cemetery (level 5) gives
// a strong, wide shine that turns every gun into chrome; in the arenas every
// map gets Veblensk's (level 0) shine.
#include <atomic>

namespace game::mp::viewmodel {

// set by the first person models' draw-list hook while it draws (desktop:
// game/engine/hooks.cpp, browser: web/timing.cpp); the shine is set before the
// draw lists, so it is not what selects the override
extern std::atomic<bool> drawing;
// around the first person models' draw list: marks its draws and, in the arenas
// outside Veblensk, draws it with Veblensk's level of light
void BeginList();
void EndList();

}  // namespace game::mp::viewmodel
