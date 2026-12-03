#pragma once
// Custom kill feedback: announcer lines (first blood, multi kills, streaks,
// revenge) and effects (head hit, headshot kill), from the WAV files
// in assets/sounds/kill (48 kHz mono PCM16; name_1.wav, name_2.wav... are
// variants picked at random). A missing file is silence for that event.
#include <cstdint>

namespace game::mp::audio::announcer {

// a new round (a new epoch, a new map): first blood, streaks and revenge start over
void Reset();
// loads the sounds on a thread of its own, so the first kill does not wait for the disk
void Preload();
// every kill of the match, as the kill feed gets it
void OnKill(uint8_t killer, uint8_t victim, uint32_t weapon, bool headshot, uint32_t match_id);
// the local player's bullet hit someone in the head (the kill has its own sound)
void OnLocalHeadHit();
// an announcer line started in the last moment (the radio confirm stays quiet)
bool SpokeRecently();
// an announcer line is playing (or about to): the game's radio waits its turn
bool Speaking();

}  // namespace game::mp::audio::announcer
