#pragma once

#include <cstdint>

// CrossFire-style kill marks: a badge in the lower middle of the screen for
// each of the local player's kills (the kill count of the life, a headshot, a
// melee or grenade kill), with a FIRST KILL / LAST KILL / REVENGE banner above
// it. The pictures are read from assets/mark; without them the marks are text.
namespace game::mp::killmark {

// Every kill of the match, killer or victim local or not (RecordKill).
// Engine thread.
void OnKill(uint8_t killer, uint8_t victim, uint32_t weapon_wire_id, bool headshot, uint32_t match_id);
// UI thread, inside the frame's ImGui pass.
void Draw(void* draw_list);
void Reset();

}  // namespace game::mp::killmark
