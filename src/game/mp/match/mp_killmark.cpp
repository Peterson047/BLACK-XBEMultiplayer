#include "mp_killmark.h"

#include "mp_match.h"
#include "app/app.h"
#include "common/aspect.h"
#include "core/log.h"
#include "d3d/gpu_frame.h"
#include "net/network.h"

#ifdef BLACK_WEB_MULTIPLAYER
#include "native_ui.h"
#else
#include <SDL3/SDL.h>
#endif
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace game::mp::killmark {
namespace {

constexpr uint32_t kMeleeWeapon = 0xFFFE;   // the killfeed's "Melee"
constexpr uint32_t kGrenadeWeapon = 14;     // the killfeed's "Grenade"
// How long a mark stays: the pop, the hold, the fade (ms).
constexpr uint64_t kPopMs = 160, kHoldMs = 2200, kFadeMs = 450;
// LAST KILL: the match ended on the frag limit this soon after our kill.
constexpr uint64_t kLastKillWindowMs = 3000;

// The pictures, by the stem of their file name (any case, any extension:
// the CrossFire files are PNGs, some of them named .tga).
enum Picture : uint8_t {
    kMulti1, kMulti2, kMulti3, kMulti4, kMulti5, kMulti6,
    kHeadshot, kHeadshotGold, kKnife1, kKnife2, kKnife3, kGrenade,
    kFirstKill, kLastKill, kRevenge, kPictureCount, kNone = 0xFF
};
constexpr const char* kStems[kPictureCount] = {
    "badge_multi1", "badge_multi2", "badge_multi3", "badge_multi4", "badge_multi5", "badge_multi6",
    "badge_headshot", "badge_headshot_gold", "badge_knife_1", "badge_knife_2", "badge_knife_3", "badge_grenade",
    "firstkill", "lastkill", "revenge",
};
// What a missing picture says instead.
constexpr const char* kTexts[kPictureCount] = {
    "KILL", "DOUBLE KILL", "TRIPLE KILL", "MULTI KILL", "ULTRA KILL", "RAMPAGE",
    "HEADSHOT", "HEADSHOT", "MELEE", "MELEE x2", "BERSERKER", "GRENADE",
    "FIRST KILL", "LAST KILL", "REVENGE",
};

struct Image {
    ImTextureID id = 0;
    float w = 0, h = 0;
};

struct Mark {
    uint8_t badge = kNone, banner = kNone;
    uint64_t at = 0;
};

std::mutex mutex;
Mark current;
uint32_t streak = 0, melee = 0;    // this life
uint8_t last_killer = 0xFF;        // who killed us last, for REVENGE
uint32_t first_kill_match = 0;     // the match whose first kill was seen
uint32_t last_kill_match = 0;      // the match our last kill was in
uint64_t last_kill_at = 0;
uint32_t last_banner_match = 0;    // LAST KILL shown once per match

uint64_t NowMs() {
    using namespace std::chrono;
    return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

std::filesystem::path FindMarkDir() {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path dir = app::ExeDir();
    for (int i = 0; i < 6; ++i) {
        if (fs::is_directory(dir / "assets" / "mark", ec)) return dir / "assets" / "mark";
        if (!dir.has_parent_path() || dir.parent_path() == dir) break;
        dir = dir.parent_path();
    }
    return {};
}

// Render thread, once: decode the pictures and hand them to the backend.
const std::array<Image, kPictureCount>& Pictures() {
    static std::array<Image, kPictureCount> images{};
    static bool loaded = false;
    if (loaded) return images;
    loaded = true;
#ifndef BLACK_WEB_MULTIPLAYER
    namespace fs = std::filesystem;
    const fs::path dir = FindMarkDir();
    if (dir.empty()) {
        LOGI("killmark: no assets/mark folder, marks are text");
        return images;
    }
    std::error_code ec;
    unsigned found = 0;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string stem = entry.path().stem().string();
        std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        const auto* match = std::find_if(std::begin(kStems), std::end(kStems), [&](const char* s) { return stem == s; });
        if (match == std::end(kStems)) continue;
        const size_t index = size_t(match - std::begin(kStems));
        // SDL_LoadPNG goes by the content: the .tga names of the pack are PNGs.
        SDL_Surface* raw = SDL_LoadPNG(entry.path().string().c_str());
        if (!raw) {
            LOGW("killmark: could not read %s: %s", entry.path().string().c_str(), SDL_GetError());
            continue;
        }
        SDL_Surface* rgba = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32);
        SDL_DestroySurface(raw);
        if (!rgba) continue;
        std::vector<uint8_t> pixels(size_t(rgba->w) * rgba->h * 4);
        for (int y = 0; y < rgba->h; ++y)
            std::memcpy(pixels.data() + size_t(y) * rgba->w * 4, static_cast<uint8_t*>(rgba->pixels) + size_t(y) * rgba->pitch,
                        size_t(rgba->w) * 4);
        const uint64_t id = gpu::CreateUiImage(pixels.data(), uint32_t(rgba->w), uint32_t(rgba->h));
        if (id) {
            images[index] = {reinterpret_cast<ImTextureID>(uintptr_t(id)), float(rgba->w), float(rgba->h)};
            ++found;
        }
        SDL_DestroySurface(rgba);
    }
    LOGI("killmark: loaded %u of %zu pictures from %s", found, size_t(kPictureCount), dir.string().c_str());
#else
    for(size_t i=0;i<kPictureCount;++i){
        const auto image=webui::FindImage(kStems[i]);
        images[i]={reinterpret_cast<ImTextureID>(image.id),float(image.width),float(image.height)};
    }
#endif

    return images;
}

void Show(uint8_t badge, uint8_t banner) {
    current = {badge, banner, NowMs()};
}

}  // namespace

void OnKill(uint8_t killer, uint8_t victim, uint32_t weapon, bool headshot, uint32_t match_id) {
    const uint8_t me = net::NetworkManager::Get().GetLocalPlayerId();
    std::lock_guard<std::mutex> lock(mutex);
    const bool first = match_id && first_kill_match != match_id && killer != victim && killer < net::kMaxPlayers;
    if (first) first_kill_match = match_id;
    if (victim == me) {
        // a new life starts the count again
        streak = melee = 0;
        if (killer != me && killer < net::kMaxPlayers) last_killer = killer;
    }
    if (killer != me || victim == me || victim >= net::kMaxPlayers) return;

    if (match_id != last_kill_match) streak = melee = 0; // a rematch starts the count again
    ++streak;
    uint8_t badge;
    if (weapon == kGrenadeWeapon) badge = kGrenade;
    else if (weapon == kMeleeWeapon) badge = uint8_t(kKnife1 + std::min<uint32_t>(++melee, 3) - 1);
    else if (headshot) badge = streak >= 2 ? kHeadshotGold : kHeadshot;
    else badge = uint8_t(kMulti1 + std::min<uint32_t>(streak, 6) - 1);

    uint8_t banner = kNone;
    if (first) banner = kFirstKill;
    else if (victim == last_killer) banner = kRevenge;
    if (victim == last_killer) last_killer = 0xFF;
    last_kill_match = match_id;
    last_kill_at = NowMs();
    Show(badge, banner);
}

void Reset() {
    std::lock_guard<std::mutex> lock(mutex);
    current = {};
    streak = melee = 0;
    last_killer = 0xFF;
    first_kill_match = last_kill_match = last_banner_match = 0;
    last_kill_at = 0;
}

void Draw(void* draw_list) {
    auto* draw = static_cast<ImDrawList*>(draw_list);
    if (!draw) return;
    // decoded and uploaded with the HUD's first frame, not at the first kill mid-fight
    const auto& images = Pictures();
    const auto state = match::MatchStatus();
    Mark mark;
    {
        std::lock_guard<std::mutex> lock(mutex);
        // the match ended on the frag limit right after our kill: that was the last kill
        const uint64_t now = NowMs();
        if (state.phase == uint32_t(match::MatchPhase::Finished) && state.end == uint32_t(match::MatchEnd::FragLimit) &&
            state.id && state.id == last_kill_match && last_banner_match != state.id &&
            now - last_kill_at < kLastKillWindowMs) {
            last_banner_match = state.id;
            Show(current.badge != kNone && now - current.at < kPopMs + kHoldMs ? current.badge : kNone, kLastKill);
        }
        mark = current;
    }
    if (mark.badge == kNone && mark.banner == kNone) return;
    const uint64_t age = NowMs() - mark.at;
    if (age >= kPopMs + kHoldMs + kFadeMs) return;

    // pop in: from 1.8x and transparent to 1x and opaque; fade out at the end
    float scale = 1.0f, alpha = 1.0f;
    if (age < kPopMs) {
        const float t = float(age) / float(kPopMs);
        scale = 1.8f - 0.8f * (1.0f - (1.0f - t) * (1.0f - t));
        alpha = t;
    } else if (age > kPopMs + kHoldMs) {
        alpha = 1.0f - float(age - kPopMs - kHoldMs) / float(kFadeMs);
    }
    const uint8_t a = uint8_t(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);

    // Inside the game's 4:3 (or wider) frame, like the killfeed: centred, the
    // badge's middle at 72% of the height, a fifth of the height tall.
    const ImGuiIO& io = ImGui::GetIO();
    const float aspect = game::Aspect();
    const float frame_w = aspect > 0.1f ? std::min(io.DisplaySize.x, io.DisplaySize.y * aspect) : io.DisplaySize.x;
    const float frame_h = aspect > 0.1f ? frame_w / aspect : io.DisplaySize.y;
    const float frame_x = (io.DisplaySize.x - frame_w) * 0.5f;
    const float frame_y = (io.DisplaySize.y - frame_h) * 0.5f;
    const float cx = frame_x + frame_w * 0.5f;
    const float cy = frame_y + frame_h * 0.72f;
    const float unit = frame_h * 0.20f / 158.0f; // the pack's badges are 158 px

    float badge_top = cy;
    if (mark.badge != kNone) {
        const Image& image = images[mark.badge];
        if (image.id) {
            const float w = image.w * unit * scale, h = image.h * unit * scale;
            draw->AddImage(image.id, ImVec2(cx - w * 0.5f, cy - h * 0.5f), ImVec2(cx + w * 0.5f, cy + h * 0.5f),
                           ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, a));
            badge_top = cy - image.h * unit * 0.5f;
        } else {
            const char* text = kTexts[mark.badge];
            const float size = ImGui::GetFontSize() * 1.9f * scale;
            const ImVec2 extent = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
            const ImVec2 at(cx - extent.x * 0.5f, cy - extent.y * 0.5f);
            draw->AddText(ImGui::GetFont(), size, ImVec2(at.x + 2, at.y + 2), IM_COL32(0, 0, 0, a), text);
            draw->AddText(ImGui::GetFont(), size, at, IM_COL32(255, 196, 64, a), text);
            badge_top = at.y;
        }
    }
    if (mark.banner != kNone) {
        const Image& image = images[mark.banner];
        const float gap = 6.0f * unit;
        if (image.id) {
            const float w = image.w * unit * 1.25f, h = image.h * unit * 1.25f;
            const float bottom = mark.badge != kNone ? badge_top - gap : cy + h * 0.5f;
            draw->AddImage(image.id, ImVec2(cx - w * 0.5f, bottom - h), ImVec2(cx + w * 0.5f, bottom), ImVec2(0, 0),
                           ImVec2(1, 1), IM_COL32(255, 255, 255, a));
        } else {
            const char* text = kTexts[mark.banner];
            const float size = ImGui::GetFontSize() * 1.4f;
            const ImVec2 extent = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
            const float bottom = mark.badge != kNone ? badge_top - gap : cy + extent.y * 0.5f;
            const ImVec2 at(cx - extent.x * 0.5f, bottom - extent.y);
            draw->AddText(ImGui::GetFont(), size, ImVec2(at.x + 2, at.y + 2), IM_COL32(0, 0, 0, a), text);
            draw->AddText(ImGui::GetFont(), size, at, IM_COL32(230, 60, 40, a), text);
        }
    }
}

}  // namespace game::mp::killmark
