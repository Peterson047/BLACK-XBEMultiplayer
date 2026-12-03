#pragma once
#include <cstdint>

namespace sound {
// Explicit world emitter for game sounds whose native buffer is created as 2D.
struct WorldEmitter {
    float position[3]{};
    float min_distance = 4;
    float max_distance = 300; // Tactical FPS reach: spawn-to-spawn (~120-150m) is clearly audible
    // The remote player that owns the emitter, or 0xFF when it has none. The
    // mixer reuses the same buffer for every shooter, so the owner is what
    // tells whose shot a voice carries.
    uint8_t player = 0xFF;
    uint32_t weapon = 0;
};
void SetWorldEmitter(uint32_t buffer, const WorldEmitter* emitter);
void SetEmitterListener(const float position[3], const float front[3]);
void GetEmitterListener(float position[3], float front[3]);

using VoiceMixCallback = void (*)(float* out, uint32_t frames);
void SetVoiceMixCallback(VoiceMixCallback callback);
// adds the voices to interleaved audio::kChannels frames (browser output only)
void MixMultiplayerVoices(float* out, uint32_t frames);
}
