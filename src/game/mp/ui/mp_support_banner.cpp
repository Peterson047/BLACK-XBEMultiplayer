#include "mp_support_banner.h"

#include "app/app.h"
#include "common/aspect.h"
#include "core/log.h"
#include "d3d/gpu_frame.h"
#include "layout.h"
#include "xdk/hle.h"

#ifdef BLACK_WEB_MULTIPLAYER
#include "native_ui.h"
#else
#include <SDL3/SDL.h>
#endif
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <vector>

namespace game::mp::support_banner {
namespace {

constexpr uint64_t kFadeInMs = 400, kHoldMs = 9000, kFadeOutMs = 700;
constexpr uint64_t kLevelSettleMs = 1500;  // after a level appears, past its first frames

std::atomic<uint64_t> g_shown_at{0};

uint64_t NowMs() {
    using namespace std::chrono;
    return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

struct Picture {
    ImTextureID id = 0;
    float w = 0, h = 0;
};

const Picture& Banner() {
    static Picture picture;
    static bool loaded = false;
    if (loaded) return picture;
    loaded = true;
#ifdef BLACK_WEB_MULTIPLAYER
    const auto image = webui::FindImage("support");
    picture = {reinterpret_cast<ImTextureID>(image.id), float(image.width), float(image.height)};
#else
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path dir = app::ExeDir(), file;
    for (int i = 0; i < 6 && file.empty(); ++i) {
        if (fs::is_regular_file(dir / "assets" / "mark" / "support.png", ec)) file = dir / "assets" / "mark" / "support.png";
        if (!dir.has_parent_path() || dir.parent_path() == dir) break;
        dir = dir.parent_path();
    }
    if (file.empty()) return picture;
    SDL_Surface* raw = SDL_LoadPNG(file.string().c_str());
    if (!raw) return picture;
    SDL_Surface* rgba = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(raw);
    if (!rgba) return picture;
    std::vector<uint8_t> pixels(size_t(rgba->w) * rgba->h * 4);
    for (int y = 0; y < rgba->h; ++y)
        std::memcpy(pixels.data() + size_t(y) * rgba->w * 4, static_cast<uint8_t*>(rgba->pixels) + size_t(y) * rgba->pitch,
                    size_t(rgba->w) * 4);
    if (const uint64_t id = gpu::CreateUiImage(pixels.data(), uint32_t(rgba->w), uint32_t(rgba->h)))
        picture = {reinterpret_cast<ImTextureID>(uintptr_t(id)), float(rgba->w), float(rgba->h)};
    SDL_DestroySurface(rgba);
#endif
    LOGI("support_banner: %s", picture.id ? "loaded" : "missing (assets/mark/support.png)");
    return picture;
}

// A new level: the world appears (or is another one) with a living protagonist.
// It shows the banner once it has been up for a moment, past the load.
void WatchLevel() {
    static uint32_t last_world = 0;
    static uint64_t seen_at = 0;
    const uint32_t world = kernel::R32(layout::kWorld);
    const uint32_t player = world ? world + layout::kWorldPlayer : 0;
    const bool alive = player && kernel::G<float>(player + 0x2F0) > 0.0f;
    if (!world || !alive) {
        if (!world) last_world = 0;
        seen_at = 0;
        return;
    }
    if (world == last_world) {
        if (seen_at && NowMs() - seen_at >= kLevelSettleMs) {
            seen_at = 0;
            Show();
        }
        return;
    }
    last_world = world;
    seen_at = NowMs();
}

}  // namespace

// A banner already on screen keeps going: a level coming up and its match
// starting a moment later are one start, not two.
void Show() {
    const uint64_t now = NowMs(), at = g_shown_at.load();
    if (at && now - at < kFadeInMs + kHoldMs) return;
    g_shown_at.store(now);
}

void Draw() {
    WatchLevel();
    const uint64_t at = g_shown_at.load();
    if (!at) return;
    const uint64_t age = NowMs() - at;
    if (age >= kFadeInMs + kHoldMs + kFadeOutMs) return;
    const Picture& picture = Banner();
    if (!picture.id || picture.w <= 0) return;
    float alpha = 1.0f;
    if (age < kFadeInMs) alpha = float(age) / float(kFadeInMs);
    else if (age > kFadeInMs + kHoldMs) alpha = 1.0f - float(age - kFadeInMs - kHoldMs) / float(kFadeOutMs);
    const auto a = uint8_t(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);

    // inside the game's frame, like the kill marks: centred, 26% of its width, a little above the bottom
    const ImGuiIO& io = ImGui::GetIO();
    const float aspect = game::Aspect();
    const float frame_w = aspect > 0.1f ? std::min(io.DisplaySize.x, io.DisplaySize.y * aspect) : io.DisplaySize.x;
    const float frame_h = aspect > 0.1f ? frame_w / aspect : io.DisplaySize.y;
    const float frame_x = (io.DisplaySize.x - frame_w) * 0.5f;
    const float frame_y = (io.DisplaySize.y - frame_h) * 0.5f;
    const float w = frame_w * 0.26f, h = w * picture.h / picture.w;
    const float slide = (1.0f - std::clamp(alpha, 0.0f, 1.0f)) * h * 0.25f;  // rises into place
    const float x = frame_x + (frame_w - w) * 0.5f, bottom = frame_y + frame_h * 0.965f + slide;
    ImGui::GetForegroundDrawList()->AddImage(picture.id, ImVec2(x, bottom - h), ImVec2(x + w, bottom), ImVec2(0, 0),
                                             ImVec2(1, 1), IM_COL32(255, 255, 255, a));
}

}  // namespace game::mp::support_banner
