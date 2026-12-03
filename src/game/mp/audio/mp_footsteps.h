#pragma once

#include <cstdint>

namespace game::mp::audio {

// The footsteps of the other players. Their bodies are driven by the network,
// not by the animations that trigger the game's own step sounds, so nobody
// heard an enemy coming. The step samples come from the game's sound/banks/
// Anim.awd (walk1a/b, run1a/b, run2a/b) and play in 3D at each remote
// player's feet, timed by their speed. Crouched players make no sound.
namespace footsteps {

// once a frame on the UI thread, while a multiplayer match is shown
void Tick(float dt);

}  // namespace footsteps
}  // namespace game::mp::audio
