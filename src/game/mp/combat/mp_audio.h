#pragma once
#include <cstdint>
namespace game::coop::pvp_audio {
// Engine thread only. The remote audio registry: one EnemyWeapon context per
// remote player (the index is the remote player's id), so N shooters are
// spatialized each from its own emitter. A zero context drops that player's
// entry; 0xFF drops every one. Zero disables the tagging of the native
// submissions entirely.
void SetContext(uint8_t player, uint32_t context, uint32_t weapon = 0);
void Reset();
// Whether a submission's context belongs to a registered remote shooter.
bool Registered(uint32_t context, uint32_t* weapon = nullptr, uint8_t* player = nullptr);
}
