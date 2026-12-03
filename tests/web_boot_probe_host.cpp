// Diagnostic boot host only. Never linked into the browser product.
// It has no desktop hooks, no display and muted mixer output.
#include "app/app.h"
#include "core/input.h"
#include "film_input.h"
#include "display_state.h"
#include "audio/audio.h"
#include "kernel/kernel.h"
#include "core/log.h"
#include <algorithm>
#include <cmath>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include <emscripten/emscripten.h>
namespace app {
const GameInfo kGame{};
Settings& Get() { static Settings settings; return settings; }
Mode Desktop() { return {640, 480}; }
Mode Output() {
#ifdef BLACK_WEB_MULTIPLAYER
    const auto size=webdisplay::output.load();return {uint32_t(size>>32),uint32_t(size)};
#else
    return {640,480};
#endif
}
bool Widescreen() { const auto size=Output();return double(size.width)/size.height>1.34; }
float RenderScale(uint32_t h) {
    const auto size=Output();const float aspect=std::max(float(size.width)/size.height,4.f/3.f);
    return h?std::min(float(size.height),size.width/aspect)/h:1;
}
void SplashFirstFrame() {}
bool HandingOver() { return false; }
void FinishHandover() {}
void Pace() {
    const auto fps = Get().fps_cap;
    // Refresh-rate pacing is handled by the renderer, using actual display callbacks.
    if (fps <= 1) return;
    using Clock = std::chrono::steady_clock;
    static thread_local Clock::time_point next = Clock::now();
    const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / fps));
    next += period;
    const auto now = Clock::now();
    if (now < next) {
        std::this_thread::sleep_until(next);
    } else {
        next = now;
    }
}
}
#ifdef BLACK_WEB_MULTIPLAYER
void WebMultiplayerPad(input::Pad&);
#endif
namespace input {
namespace { std::mutex padLock; Pad pad{true}; }
Pad Poll(int port) { std::lock_guard lock(padLock); Pad result=port==0?pad:Pad{};
#ifdef BLACK_WEB_MULTIPLAYER
if(port==0)WebMultiplayerPad(result);
#endif
return result; }
void Rumble(int, uint16_t, uint16_t) {} // Browser haptics are not part of this boot target.
}
#ifdef BLACK_WEB_MULTIPLAYER
namespace sound { void MixMultiplayerVoices(float* out, uint32_t frames); }
#endif
namespace audio {
// Browser output: the mixer writes 48 kHz stereo into a ring that the page's
// AudioWorklet reads straight from the shared Wasm memory. Header (int32):
// [0] write frame, [1] read frame, [2] capacity, [3] consumer heartbeat.
// While a consumer is reading, the mixer is paced by the ring's fill level
// (no clock drift); without one it falls back to real time so guest audio
// streams keep advancing and the game never waits on sound.
namespace {
constexpr int32_t kRingFrames = 16384;           // ~341 ms
constexpr uint32_t kChunk = 960;                 // 20 ms at 48 kHz
constexpr int32_t kTargetFill = kChunk * 4;      // ~80 ms of latency
struct alignas(16) Ring {
    std::atomic<int32_t> write{0}, read{0};
    int32_t capacity = kRingFrames;
    std::atomic<int32_t> heartbeat{0};
    float samples[kRingFrames * 2]{};
};
Ring ring;
#ifdef BLACK_WEB_MULTIPLAYER
// The multiplayer voices (callouts, footsteps) come from the desktop mixer's voice
// callback, in 5.1 frames: front left/right fold onto this stereo mix.
void AddMultiplayerVoices(float* pcm, uint32_t frames) {
    constexpr uint32_t kSpeakers = 6;
    static std::vector<float> voices;
    voices.assign(size_t(frames) * kSpeakers, 0.0f);
    sound::MixMultiplayerVoices(voices.data(), frames);
    static bool heard = false;
    float peak = 0.0f;
    for (uint32_t i = 0; i < frames; ++i)
        for (uint32_t c = 0; c < 2; ++c) {
            peak = std::max(peak, std::abs(voices[i * kSpeakers + c]));
            const float v = pcm[i * 2 + c] + voices[i * kSpeakers + c];
            // a soft knee instead of a hard clip: a voice over a gunshot stays a voice
            const float a = std::abs(v);
            pcm[i * 2 + c] = a <= 0.85f ? v : std::copysign(0.85f + 0.15f * std::tanh((a - 0.85f) / 0.15f), v);
        }
    if (!heard && peak > 0.0f) { heard = true; LOGI("web audio: first multiplayer voice mixed peak=%.3f", peak); }
    // one line per burst of multiplayer voice (silence of half a second before it): the log shows what was heard
    static uint32_t quiet_chunks = 1000;
    static float burst_peak = 0.0f;
    if (peak > 0.02f) {
        if (quiet_chunks >= 25) burst_peak = 0.0f;
        if (peak > burst_peak * 1.5f) { burst_peak = peak; LOGI("web audio: voice burst peak=%.3f", peak); }
        quiet_chunks = 0;
    } else if (quiet_chunks < 1000) ++quiet_chunks;
}
#else
void AddMultiplayerVoices(float*, uint32_t) {}
#endif
}
void StartOutput(std::function<void(float*, uint32_t)> render) {
    std::thread([render = std::move(render)] {
        std::vector<float> pcm(kChunk * 2);
        using Clock = std::chrono::steady_clock;
        auto next = Clock::now(), lastBeat = Clock::now();
        int32_t beat = ring.heartbeat.load();
        for (;;) {
            const auto now = Clock::now();
            const int32_t seen = ring.heartbeat.load(std::memory_order_acquire);
            if (seen != beat) { beat = seen; lastBeat = now; }
            const bool listening = beat != 0 && now - lastBeat < std::chrono::milliseconds(250);
            if (listening) {
                const int32_t w = ring.write.load(std::memory_order_relaxed), r = ring.read.load(std::memory_order_acquire);
                const int32_t fill = (w - r + kRingFrames) % kRingFrames;
                if (fill >= kTargetFill) { std::this_thread::sleep_for(std::chrono::milliseconds(4)); continue; }
                render(pcm.data(), kChunk);AddMultiplayerVoices(pcm.data(), kChunk);
                for (uint32_t i = 0; i < kChunk; ++i) {
                    const int32_t at = (w + int32_t(i)) % kRingFrames;
                    ring.samples[at * 2] = pcm[i * 2];
                    ring.samples[at * 2 + 1] = pcm[i * 2 + 1];
                }
                ring.write.store((w + int32_t(kChunk)) % kRingFrames, std::memory_order_release);
                next = Clock::now();
            } else {
                render(pcm.data(), kChunk);AddMultiplayerVoices(pcm.data(), kChunk);
                next += std::chrono::milliseconds(20);
                if (next < now - std::chrono::milliseconds(200)) next = now;
                std::this_thread::sleep_until(next);
            }
        }
    }).detach();
}
}
extern "C" EMSCRIPTEN_KEEPALIVE void* black_get_audio_ring() { return &audio::ring; }
extern "C" EMSCRIPTEN_KEEPALIVE int black_boot(const uint8_t* data, uint32_t size) {
    #ifdef BLACK_WEB_MULTIPLAYER
    constexpr const char* root="/game";
#else
    constexpr const char* root="/disc";
#endif
    return kernel::Boot(std::vector<uint8_t>(data, data + size), "default.xbe", root, "/saves");
}

extern "C" EMSCRIPTEN_KEEPALIVE void black_set_pad(uint32_t buttons, uint32_t a) {
    std::lock_guard lock(input::padLock);
    input::pad.buttons = uint16_t(buttons);
    input::pad.analog[0] = uint8_t(a);
    webinput::UpdateFilmButtons(input::pad.analog[0] || (input::pad.buttons & 0x10));
}

// Complete Xbox controller report; read atomically by guest XInput polling.
extern "C" EMSCRIPTEN_KEEPALIVE void black_update_pad(uint32_t buttons,
    uint32_t a, uint32_t b, uint32_t x, uint32_t y,
    uint32_t black, uint32_t white, uint32_t lt, uint32_t rt,
    int32_t lx, int32_t ly, int32_t rx, int32_t ry) {
    std::lock_guard lock(input::padLock);
    input::pad.buttons = uint16_t(buttons);
    const uint32_t analog[] = {a, b, x, y, black, white, lt, rt};
    for (unsigned i = 0; i < 8; ++i) input::pad.analog[i] = uint8_t(analog[i]);
    input::pad.lx = int16_t(lx); input::pad.ly = int16_t(ly);
    input::pad.rx = int16_t(rx); input::pad.ry = int16_t(ry);
    webinput::UpdateFilmButtons(input::pad.analog[0] || (input::pad.buttons & 0x10));
}
