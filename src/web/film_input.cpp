// Browser counterpart of engine/hooks.cpp SkipVideo: explicit controller presses
// and proper movie clock pacing.
#include "film_input.h"
#include <atomic>
#include <string>
#include "game/engine/layout.h"

namespace {
std::atomic<bool> pendingPress{false};
}
void webinput::UpdateFilmButtons(bool down) {
    static bool held = false; // Serialized by the host pad mutex.
    if (down && !held) pendingPress.store(true, std::memory_order_release);
    held = down;
}

void WebSkipVideo(X86Context&, uint8_t*) {
    using namespace layout;
    using namespace kernel;

    const uint32_t object = R32(kGame);
    if (!object) return;
    const uint32_t player = object + kFrontEnd + kFilmPlayer;
    const uint32_t film = R32(object + kCurrentFilm);
    const uint32_t state = R32(player + 0x1A8);

    // Keep movie frame length and clock step synchronized with game frame time.
    if (uint32_t movie = R32(player); movie && state >= 4 && state <= 0x1C) {
        G<float>(movie + 0x54) = G<float>(kGameFrameTime);
        G<float>(movie + 0x5C) = G<float>(object + kGameClockStep);
    }

    const bool background = film < kFilms && G<uint8_t>(kFilmTable + film * kFilmEntry + kFilmBehindMenu);
    bool pressed = pendingPress.exchange(false, std::memory_order_acq_rel);
    std::string name = ReadCString(player + 0x84, 8);
    bool intro = (name.rfind("LO_", 0) == 0 || name.rfind("AK_", 0) == 0 || name.rfind("02_", 0) == 0);

    if (background || state < 2 || state > 0x1C) return;

    if (pressed || intro) {
        G<uint8_t>(player + 0x1B9) = 1;
        LOGI("Web film %u (%s): requested stop in state %X (pressed=%d, intro=%d)", film, name.c_str(), state, (int)pressed, (int)intro);
    }
}
