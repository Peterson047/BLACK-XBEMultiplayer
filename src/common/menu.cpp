#include "tdm_client_runtime.h"
#include "tdm_menu.h"
#include "tdm_runtime.h"
// the options panel on F10
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <map>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef XBE_WIN32_HOST
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif !defined(BLACK_WEB_MULTIPLAYER)
#include <SDL3/SDL.h>
#endif

#include <imgui.h>

#include "app/app.h"
#include "audio/output.h"
#include "common/menu.h"
#include "common/monitor.h"
#include "common/mouse_keyboard.h"
#include "common/options.h"
#include "common/translations.h"
#include "common/ui_fonts.h"
#include "common/ui_font_data.h"
#include "common/ui_theme.h"
#include "mp_adapter.h"
#include "mp_map_registry.h"
#include "mp_match.h"
#include "mp_mode_manager.h"
#include "mp_voice_manager.h"
#include "multiplayer.h"
#include "net/network.h"
#include "game/seamless/coop.h"
#include "game/seamless/coop_panel.h"

namespace game { void TeardownMultiplayerSession(); }

namespace app {
#ifdef BLACK_WEB_MULTIPLAYER
void ApplyRenderQuality(uint32_t percent);
void RequestNextMusicTrack();
#else
inline void RequestNextMusicTrack() {}
#endif

namespace fonts {
namespace {
ImFont* g_body = nullptr;
ImFont* g_heading = nullptr;
ImFont* g_large = nullptr;
}

void Init(ImGuiIO& io) {
    static const ImWchar kRanges[] = {
        0x0020, 0x00FF,  // Basic Latin + Latin-1 Supplement (PT-BR accents, middle dot, times)
        0x2013, 0x2026,  // En/em dash, curly quotes, bullet, ellipsis
        0x2190, 0x2193,  // Directional arrows
        0,
    };
    io.Fonts->Clear();

    // Rasterize at 2x resolution and scale down ~0.53x so text stays razor-sharp
    // at 720p, 1080p, 1440p and HiDPI without bitmap upscaling artifacts.
    ImFontConfig body_cfg;
    body_cfg.OversampleH = 2;
    body_cfg.OversampleV = 2;
    body_cfg.PixelSnapH = true;
    g_body = io.Fonts->AddFontFromMemoryCompressedTTF(
        kRobotoMediumCompressed_compressed_data,
        int(kRobotoMediumCompressed_compressed_size),
        34.0f, &body_cfg, kRanges);
    if (g_body) g_body->Scale = 0.53f;  // ~18 px logical

    ImFontConfig heading_cfg;
    heading_cfg.OversampleH = 2;
    heading_cfg.OversampleV = 2;
    heading_cfg.PixelSnapH = true;
    g_heading = io.Fonts->AddFontFromMemoryCompressedTTF(
        kRobotoMediumCompressed_compressed_data,
        int(kRobotoMediumCompressed_compressed_size),
        46.0f, &heading_cfg, kRanges);
    if (g_heading) g_heading->Scale = 0.54f;  // ~25 px logical

    ImFontConfig large_cfg;
    large_cfg.OversampleH = 2;
    large_cfg.OversampleV = 2;
    large_cfg.PixelSnapH = true;
    g_large = io.Fonts->AddFontFromMemoryCompressedTTF(
        kRobotoMediumCompressed_compressed_data,
        int(kRobotoMediumCompressed_compressed_size),
        64.0f, &large_cfg, kRanges);
    if (g_large) g_large->Scale = 0.54f;  // ~34.5 px logical

    if (!g_body) g_body = io.Fonts->AddFontDefault();
    io.FontDefault = g_body;
}

ImFont* Body() { return g_body ? g_body : ImGui::GetFont(); }
ImFont* Heading() { return g_heading ? g_heading : Body(); }
ImFont* Large() { return g_large ? g_large : Heading(); }
}  // namespace fonts

namespace {

std::atomic<bool> g_open{false};
std::atomic<bool> g_open_multiplayer{false};
std::atomic<bool> g_admin_debug_open{false};

// BLACK 0.6 tactical dark-olive + brass/gold palette (shared via ui_theme.h)
constexpr ImVec4 kPanelBg = theme::kPanel;
constexpr ImVec4 kBorder = theme::kLine;
constexpr ImVec4 kText = theme::kText;
constexpr ImVec4 kHighlight = theme::kRaised;
constexpr ImVec4 kHeading = theme::kGold;
constexpr ImVec4 kDim = theme::kMuted;
constexpr ImVec4 kTab = theme::kField;
constexpr ImVec4 kTabHovered = theme::kRaisedHover;
constexpr ImVec4 kButton = theme::kRaised;
constexpr ImVec4 kButtonHovered = theme::kRaisedHover;
constexpr ImVec4 kLine = theme::kLine;
constexpr std::pair<ImGuiCol, ImVec4> kPanelColors[] = {
    {ImGuiCol_WindowBg, kPanelBg}, {ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0)}, {ImGuiCol_Border, kBorder},
    {ImGuiCol_Text, kText}, {ImGuiCol_TextDisabled, kDim},
    {ImGuiCol_Header, kHighlight}, {ImGuiCol_HeaderHovered, kButtonHovered}, {ImGuiCol_HeaderActive, kButtonHovered},
    {ImGuiCol_Button, kButton}, {ImGuiCol_ButtonHovered, kButtonHovered}, {ImGuiCol_ButtonActive, kHighlight},
    {ImGuiCol_FrameBg, kTab}, {ImGuiCol_FrameBgHovered, kTabHovered}, {ImGuiCol_FrameBgActive, kHighlight},
    {ImGuiCol_CheckMark, kHeading}, {ImGuiCol_SliderGrab, kHeading}, {ImGuiCol_SliderGrabActive, theme::kGoldHover},
    {ImGuiCol_ScrollbarBg, kTab}, {ImGuiCol_ScrollbarGrab, kHighlight}, {ImGuiCol_ScrollbarGrabHovered, kButtonHovered},
    {ImGuiCol_ScrollbarGrabActive, kHeading}, {ImGuiCol_Separator, kLine}, {ImGuiCol_NavHighlight, kHeading},
};

constexpr uint32_t kAnisoValues[] = {0, 2, 4, 8, 16};
const char* const kAnisoNames[] = {"GAME DEFAULT", "2x", "4x", "8x", "16x"};
constexpr uint32_t kDistances[] = {1, 2, 4, 8};
const char* const kDistanceNames[] = {"GAME DEFAULT", "2x", "4x", "8x"};
constexpr uint32_t kMsaaValues[] = {0, 2, 4, 8};
const char* const kMsaaNames[] = {"OFF", "2x", "4x", "8x"};
constexpr uint32_t kAoValues[] = {0, 1, 2};
const char* const kAoNames[] = {"OFF", "SSAO", "GTAO"};
constexpr uint32_t kFmvScales[] = {0, 1};
const char* const kFmvScaleNames[] = {"FILL", "4:3"};
constexpr uint32_t kAudioOutputs[] = {audio::kOutputAuto, audio::kOutputMono, audio::kOutputStereo,
                                      audio::kOutputSurround};
const char* const kAudioOutputNames[] = {"AUTOMATIC", "MONO", "2.0 STEREO", "5.1 SURROUND"};
const char* const kLanguageNames[] = {"ENGLISH", "FRENCH", "GERMAN", "ITALIAN", "SPANISH"};  // as game::kLanguages
constexpr uint32_t kFpsCaps[] = {30, 60, 75, 90, 120, 144, 165, 240, 360, kFpsCapRefresh, 0};

int StepIndex(int index, int step, int count) {
    if (count <= 0) return 0;
    index = (index + step) % count;
    return index < 0 ? index + count : index;
}

int NearestIndex(const uint32_t* values, int count, uint32_t value) {
    int best = 0;
    uint32_t best_d = UINT32_MAX;
    for (int i = 0; i < count; i++) {
        uint32_t d = values[i] > value ? values[i] - value : value - values[i];
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

// index nearest value, stepped first
template <size_t N>
int StepTable(const uint32_t (&values)[N], uint32_t& value, int step) {
    int i = NearestIndex(values, int(N), value);
    if (step) {
        i = StepIndex(i, step, int(N));
        value = values[i];
    }
    return i;
}

// value clamped to lo to hi, stepped by inc through the values StepIndex wraps over
int StepRange(int value, int lo, int hi, int inc, int step) {
    int count = (hi - lo) / inc + 1;
    return lo + inc * StepIndex((std::clamp(value, lo, hi) - lo) / inc, step, count);
}

// the monitor's modes smallest first, so Left steps down; the primary's for empty
std::vector<Mode> Modes(const std::string& monitor) {
    std::vector<Mode> modes;
#ifdef XBE_WIN32_HOST
    std::wstring device(monitor.begin(), monitor.end());
    const wchar_t* name = device.empty() ? nullptr : device.c_str();
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    for (DWORD i = 0; EnumDisplaySettingsW(name, i, &dm); i++) {
        if (dm.dmBitsPerPel < 32 || dm.dmPelsWidth < 640) continue;
        Mode m{dm.dmPelsWidth, dm.dmPelsHeight};
        auto same = [&](const Mode& o) { return o.width == m.width && o.height == m.height; };
        if (std::none_of(modes.begin(), modes.end(), same)) modes.push_back(m);
    }
#elif defined(BLACK_WEB_MULTIPLAYER)
    modes.push_back(Output());
#else
    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    SDL_DisplayID target = 0;
    if (displays) {
        for (int i = 0; i < count; i++) {
            const char* name = SDL_GetDisplayName(displays[i]);
            if (name && monitor == name) {
                target = displays[i];
                break;
            }
        }
        if (!target) target = SDL_GetPrimaryDisplay();
        int mode_count = 0;
        const SDL_DisplayMode* const* dmodes = SDL_GetFullscreenDisplayModes(target, &mode_count);
        if (dmodes) {
            for (int i = 0; i < mode_count; i++) {
                if (dmodes[i]->w < 640) continue;
                Mode m{uint32_t(dmodes[i]->w), uint32_t(dmodes[i]->h)};
                auto same = [&](const Mode& o) { return o.width == m.width && o.height == m.height; };
                if (std::none_of(modes.begin(), modes.end(), same)) modes.push_back(m);
            }
        }
        SDL_free(displays);
    }
    if (modes.empty()) modes.push_back({1920, 1080});
#endif
    std::sort(modes.begin(), modes.end(), [](const Mode& a, const Mode& b) {
        return a.width != b.width ? a.width < b.width : a.height < b.height;
    });
    return modes;
}

void Section(const char* title) {
    float em = ImGui::GetFontSize();
    ImGui::Dummy(ImVec2(0, em * 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Text, kHeading);
    ImGui::TextUnformatted(Ui(title).c_str());
    ImGui::PopStyleColor();
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, em * 0.2f));
}

constexpr float kValueEms = 12.0f;  // the value column's width

// a row's place and size: the label left, the value block (an arrow each side of the value) right
struct RowBox {
    float em;
    float row_w;
    float row_h;
    float value_w;
    float block_w;
    float row_x;
    float row_y;
};

RowBox MeasureRow() {
    const ImGuiStyle& style = ImGui::GetStyle();
    RowBox box;
    box.em = ImGui::GetFontSize();
    box.row_w = ImGui::GetContentRegionAvail().x;
    box.row_h = ImGui::GetFrameHeight();
    box.value_w = box.em * kValueEms;
    box.block_w = box.row_h * 2 + box.value_w + style.ItemSpacing.x * 2;
    box.row_x = ImGui::GetCursorPosX();
    box.row_y = ImGui::GetCursorPosY();
    return box;
}

void RowLabel(const RowBox& box, const char* label) {
    ImGui::SetCursorPos(ImVec2(box.row_x + ImGui::GetStyle().ItemInnerSpacing.x, box.row_y));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(Ui(label).c_str());
}

// the cursor back to the row's start, then past the whole row
void EndRow(const RowBox& box) {
    ImGui::SetCursorPos(ImVec2(box.row_x, box.row_y));
    ImGui::Dummy(ImVec2(box.row_w, box.row_h));
}

void FillItem() {
    ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                              ImGui::GetColorU32(ImGuiCol_Header));
}

// label left, arrows and value right, the row is the only nav stop
int OptionRow(const char* label, const char* value) {
    const ImGuiStyle& style = ImGui::GetStyle();
    RowBox box = MeasureRow();
    ImGui::PushID(label);
    int step = 0;
    ImGui::Selectable("##row", false, ImGuiSelectableFlags_AllowOverlap, ImVec2(box.row_w, box.row_h));
    if (ImGui::IsItemFocused()) {
        FillItem();
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft)) step = -1;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight)) step = 1;
    }
    RowLabel(box, label);
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav | ImGuiItemFlags_ButtonRepeat, true);  // held arrows keep stepping
    float block_x = box.row_x + box.row_w - box.block_w;
    ImGui::SetCursorPos(ImVec2(block_x, box.row_y));
    if (ImGui::ArrowButton("##dec", ImGuiDir_Left)) step = -1;
    float value_x = block_x + box.row_h + style.ItemSpacing.x;
    float pad = (box.value_w - ImGui::CalcTextSize(value).x) * 0.5f;
    ImGui::SetCursorPos(ImVec2(value_x + std::max(pad, 0.0f), box.row_y));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(value);
    ImGui::SetCursorPos(ImVec2(value_x + box.value_w + style.ItemSpacing.x, box.row_y));
    if (ImGui::ArrowButton("##inc", ImGuiDir_Right)) step = 1;
    ImGui::PopItemFlag();
    ImGui::PopID();
    EndRow(box);
    return step;
}

const char* OnOff(bool on) { return on ? "ON" : "OFF"; }

void Flip(bool& on, int step) {
    if (step) on = !on;
}

// applies and saves
void Changed(bool display) {
    if (display) ApplyDisplay();
    audio::SetOutputMode(game::Opt().audio_output);
    game::mp::audio::VoiceManager::Get().SetSoundsEnabled(game::Opt().mp_sounds_enabled);
    Save();
}

enum RowId { kDisplayMode, kResolution, kRenderResolution, kMaxFps, kVsync, kFpsCounter, kAniso, kReloadBlur,
             kSkipIntros, kSensitivity, kInvertMouse, kWalkSpeed, kFov, kViewmodelFov, kHoldAim, kDrawDistance, kMsaa,
             kAmbientOcclusion, kAudioOutput, kMpMusic, kMpMusicVolume, kMpCombatMusic, kMpSounds, kHdrOutput,
             kMonitor, kLanguage, kSmaa, kPauseOnFocusLoss, kFmvScale, kBrightness };

using rows::Kind;
using rows::Row;

constexpr Row kSettingsRows[] = {
    {Kind::Heading, -1, "DISPLAY"},
    {Kind::Value, kMonitor, "MONITOR"},
    {Kind::Value, kDisplayMode, "DISPLAY MODE"},
    {Kind::Value, kResolution, "RESOLUTION"},
    {Kind::Value, kRenderResolution, "RENDER RESOLUTION"},
    {Kind::Value, kFov, "FIELD OF VIEW"},
    {Kind::Value, kViewmodelFov, "VIEWMODEL FIELD OF VIEW"},
    {Kind::Value, kVsync, "VERTICAL SYNC"},
    {Kind::Value, kHdrOutput, "HDR OUTPUT"},
    {Kind::Value, kMaxFps, "MAX FRAME RATE"},
    {Kind::Value, kFpsCounter, "FPS COUNTER"},
    {Kind::Value, kFmvScale, "FMV SCALE"},
    {Kind::Heading, -1, "GRAPHICS"},
    {Kind::Value, kMsaa, "MSAA"},
    {Kind::Value, kSmaa, "SMAA"},
    {Kind::Value, kAniso, "ANISOTROPIC FILTERING"},
    {Kind::Value, kDrawDistance, "DRAW DISTANCE"},
    {Kind::Value, kAmbientOcclusion, "AMBIENT OCCLUSION"},
    {Kind::Value, kBrightness, "BRIGHTNESS"},
    {Kind::Value, kReloadBlur, "RELOAD BLUR"},
    {Kind::Heading, -1, "MULTIPLAYER AUDIO"},
    {Kind::Value, kMpMusic, "MULTIPLAYER MUSIC"},
    {Kind::Value, kMpMusicVolume, "MUSIC VOLUME"},
    {Kind::Value, kMpCombatMusic, "COMBAT MUSIC"},
    {Kind::Value, kMpSounds, "MULTIPLAYER SOUNDS"},
    {Kind::Heading, -1, "GENERAL"},
    {Kind::Value, kSkipIntros, "SKIP INTROS"},
    {Kind::Value, kPauseOnFocusLoss, "PAUSE ON FOCUS LOSS"},
    {Kind::Value, kLanguage, "LANGUAGE"},
    {Kind::Value, kAudioOutput, "AUDIO OUTPUT"},
};

const std::vector<Row>& InputRows() {
    static const std::vector<Row> list = [] {
        std::vector<Row> out = {{Kind::Heading, -1, "MOUSE"},
                                {Kind::Value, kSensitivity, "MOUSE SENSITIVITY"},
                                {Kind::Value, kInvertMouse, "INVERT LOOK"},
                                {Kind::Value, kHoldAim, "HOLD TO AIM"},
                                {Kind::Heading, -1, "KEYBOARD"}};
        size_t count = 0;
        const input::Action* actions = input::Actions(&count);
        for (size_t i = 0; i < count; i++) out.push_back({Kind::Bind, int(i), actions[i].label});
        out.push_back({Kind::Value, kWalkSpeed, "WALK SPEED"});
        return out;
    }();
    return list;
}

// the setting an ON / OFF row flips, nullptr for any other row
bool* ToggleFlag(Settings& s, int id) {
    game::Options& o = game::Opt();
    switch (id) {
        case kVsync: return &s.vsync;
        case kFpsCounter: return &o.fps_counter;
        case kHdrOutput: return &o.hdr_output;
        case kReloadBlur: return &o.reload_blur;
        case kSmaa: return &o.smaa;
        case kSkipIntros: return &o.skip_intros;
        case kPauseOnFocusLoss: return &o.pause_on_focus_loss;
        case kInvertMouse: return &o.invert_mouse;
        case kHoldAim: return &o.hold_aim;
        case kMpMusic: return &o.mp_music_enabled;
        case kMpCombatMusic: return &o.mp_combat_music;
        case kMpSounds: return &o.mp_sounds_enabled;
        default: return nullptr;
    }
}

bool DisplayRow(int id) { return id == kMonitor || id == kDisplayMode || id == kResolution; }

// shown dimmed and left as it is: HDR output without an HDR display
bool Greyed(int id) {
#ifdef BLACK_WEB_MULTIPLAYER
    // Desktop-only renderer/display features are kept visible in the shared
    // native menu, but cannot advertise settings the WebGPU backend ignores.
    switch(id){
    case kRenderResolution: case kVsync: case kReloadBlur: case kMaxFps: case kSensitivity: case kInvertMouse:
    case kHoldAim: case kWalkSpeed:
    case kMpMusic: case kMpMusicVolume: case kMpCombatMusic: case kMpSounds:
        return false;
    default: return true;
    }
#else
    return id == kHdrOutput && !game::g_hdr_display;
#endif
}

std::string g_display_monitor;  // the held monitor, beside the held display settings

// the monitor setting to read or write beside s: the held one beside the held display settings
std::string& MonitorSetting(Settings& s) {
    if (&s == &Get()) return game::Opt().monitor;
    return g_display_monitor;
}

// the setting's monitor in the list, the primary's index when it is not connected
int MonitorIndex(const std::vector<game::Display>& list, const std::string& monitor) {
    int primary = 0;
    for (size_t i = 0; i < list.size(); i++) {
        if (list[i].device == monitor) return int(i);
        if (list[i].primary) primary = int(i);
    }
    return primary;
}

// the mode shown, stepped first when step is not zero
Mode StepResolution(Settings& s, int step) {
    static std::map<std::string, std::vector<Mode>> cache;
    std::vector<game::Display> monitors = game::Displays();
    std::string device;  // the setting's monitor, the primary when it is not connected
    Mode desktop = Desktop();
    if (!monitors.empty()) {
        int index = MonitorIndex(monitors, MonitorSetting(s));
        device = monitors[size_t(index)].device;
        desktop = monitors[size_t(index)].desktop;
    }
    auto [it, fresh] = cache.try_emplace(device);
    if (fresh) it->second = Modes(device);
    const std::vector<Mode>& modes = it->second;
    Mode m = s.width && s.height ? Mode{s.width, s.height} : desktop;
    int i = 0;
    for (size_t k = 0; k < modes.size(); k++) {
        if (modes[k].width == m.width && modes[k].height == m.height) i = int(k);
    }
    if (step && !modes.empty()) {
        m = modes[size_t(StepIndex(i, step, int(modes.size())))];
        // the desktop's own mode is kept as 0, which follows the desktop
        bool native = m.width == desktop.width && m.height == desktop.height;
        s.width = native ? 0 : m.width;
        s.height = native ? 0 : m.height;
    }
    return m;
}

// both field of view rows: 45 to 140 in steps of 1, 70 the game's own
constexpr int kFovMin = 45;
constexpr int kFovMax = 140;
constexpr uint32_t kGameFov = 70;

void FovText(uint32_t fov, char (&text)[64]) {
    std::snprintf(text, sizeof(text), fov == kGameFov ? "%u (DEFAULT)" : "%u", fov);
}

// the monitor shown, stepped first when step is not zero
void StepMonitor(int step, Settings& s, char (&text)[64]) {
    std::vector<game::Display> list = game::Displays();
    if (list.empty()) {
        std::snprintf(text, sizeof(text), "PRIMARY");
        return;
    }
    int current = MonitorIndex(list, MonitorSetting(s));
    int i = StepIndex(current, step, int(list.size()));
    const game::Display& d = list[size_t(i)];
    // another monitor starts on its own desktop mode
    if (step && i != current) {
        MonitorSetting(s) = d.device;
        s.width = 0;
        s.height = 0;
    }
    const char* format = d.primary ? "%d: %ux%u (PRIMARY)" : "%d: %ux%u";
    std::snprintf(text, sizeof(text), format, d.number, d.desktop.width, d.desktop.height);
}

// the display rows that are no ON / OFF, stepped first; false for another row
bool StepDisplayRow(int id, int step, Settings& s, char (&text)[64]) {
    game::Options& o = game::Opt();
    switch (id) {
        case kMonitor:
            StepMonitor(step, s, text);
            return true;
        case kDisplayMode: {
            static const char* const kModes[] = {"FULLSCREEN", "BORDERLESS", "WINDOWED"};
            int count = int(std::size(kModes));
            if (step) s.display_mode = DisplayMode(StepIndex(int(s.display_mode), step, count));
            std::snprintf(text, sizeof(text), "%s", kModes[std::min(int(s.display_mode), count - 1)]);
            return true;
        }
        case kResolution: {
            Mode m = StepResolution(s, step);
            std::snprintf(text, sizeof(text), "%ux%u", m.width, m.height);
            return true;
        }
        case kRenderResolution: {
#ifdef BLACK_WEB_MULTIPLAYER
            if(step){s.render_percent=uint32_t(StepRange(int(s.render_percent),25,100,5,step));ApplyRenderQuality(s.render_percent);}
            std::snprintf(text,sizeof(text),"%u%%",s.render_percent);
            return true;
#else
            // 20% to 200% in steps of 5
            if (step) s.render_percent = uint32_t(StepRange(int(s.render_percent), 20, 200, 5, step));
            Mode out = Output();
            std::snprintf(text, sizeof(text), "%u%% (%ux%u)", s.render_percent, out.width * s.render_percent / 100,
                          out.height * s.render_percent / 100);
            return true;
#endif
        }
        case kFmvScale:
            std::snprintf(text, sizeof(text), "%s", kFmvScaleNames[StepTable(kFmvScales, o.fmv_scale, step)]);
            return true;
        case kBrightness:
            if (step) o.brightness = uint32_t(StepRange(int(o.brightness), 50, 200, 5, step));
            std::snprintf(text, sizeof(text), "%u%%", o.brightness);
            return true;
        case kFov:
            if (step) o.fov = uint32_t(StepRange(int(o.fov), kFovMin, kFovMax, 1, step));
            FovText(o.fov, text);
            return true;
        case kViewmodelFov:
            if (step) o.viewmodel_fov = uint32_t(StepRange(int(o.viewmodel_fov), kFovMin, kFovMax, 1, step));
            FovText(o.viewmodel_fov, text);
            return true;
        case kMaxFps: {
            uint32_t cap = kFpsCaps[StepTable(kFpsCaps, s.fps_cap, step)];
            if (cap == kFpsCapRefresh) std::snprintf(text, sizeof(text), "REFRESH RATE");
            else if (cap) std::snprintf(text, sizeof(text), "%u", cap);
            else std::snprintf(text, sizeof(text), "UNLIMITED");
            return true;
        }
        default:
            return false;
    }
}

// the graphics rows that are no ON / OFF, stepped first; false for another row
bool StepGraphicsRow(int id, int step, Settings& s, char (&text)[64]) {
    game::Options& o = game::Opt();
    switch (id) {
        case kMsaa:
            std::snprintf(text, sizeof(text), "%s", kMsaaNames[StepTable(kMsaaValues, o.msaa, step)]);
            return true;
        case kAniso:
            std::snprintf(text, sizeof(text), "%s", kAnisoNames[StepTable(kAnisoValues, s.aniso, step)]);
            return true;
        case kAmbientOcclusion:
            std::snprintf(text, sizeof(text), "%s", kAoNames[StepTable(kAoValues, o.ambient_occlusion, step)]);
            return true;
        case kDrawDistance:
            std::snprintf(text, sizeof(text), "%s", kDistanceNames[StepTable(kDistances, o.draw_distance, step)]);
            return true;
        default:
            return false;
    }
}

// the general, mouse and keyboard rows that are no ON / OFF, stepped first
void StepInputRow(int id, int step, char (&text)[64]) {
    game::Options& o = game::Opt();
    switch (id) {
        case kAudioOutput:
            std::snprintf(text, sizeof(text), "%s", kAudioOutputNames[StepTable(kAudioOutputs, o.audio_output, step)]);
            break;
        case kMpMusicVolume:
            if (step) o.mp_music_volume = uint32_t(StepRange(int(o.mp_music_volume), 0, 100, 5, step));
            std::snprintf(text, sizeof(text), "%u%%", o.mp_music_volume);
            break;
        case kSensitivity:
            // 0.1 to 5.0 in steps of 0.1
            if (step) {
                int tenths = StepRange(int(std::lround(o.mouse_sensitivity * 10.0f)), 1, 50, 1, step);
                o.mouse_sensitivity = float(tenths) / 10.0f;
            }
            std::snprintf(text, sizeof(text), "%.1f", o.mouse_sensitivity);
            break;
        case kWalkSpeed:
            // 10% to 100% in steps of 5
            if (step) o.walk_speed = uint32_t(StepRange(int(o.walk_speed), 10, 100, 5, step));
            std::snprintf(text, sizeof(text), "%u%%", o.walk_speed);
            break;
        case kLanguage: {
            int count = int(std::size(game::kLanguages));
            int i = 0;
            while (i < count - 1 && o.language != game::kLanguages[i]) i++;
            if (step) {
                i = StepIndex(i, step, count);
                o.language = game::kLanguages[i];
            }
            const char* format = o.language == game::BootLanguage() ? "%s" : "%s (RESTART)";
            std::snprintf(text, sizeof(text), format, kLanguageNames[i]);
            break;
        }
    }
}

// steps the value first when step is not zero
std::string RowText(int id, int step, Settings& s = Get()) {
    if (Greyed(id)) return "NOT SUPPORTED";
    char text[64] = "";
    if (bool* on = ToggleFlag(s, id)) {
        Flip(*on, step);
        std::snprintf(text, sizeof(text), "%s", OnOff(*on));
    } else if (!StepDisplayRow(id, step, s, text) && !StepGraphicsRow(id, step, s, text)) {
        StepInputRow(id, step, text);
    }
    if (step && &s == &Get()) Changed(DisplayRow(id));
    return text;
}

constexpr const char* kUnbound = "UNBOUND";

std::string KeyText(std::string keys) {
    if (keys.empty()) return kUnbound;
    for (char& c : keys) c = c == ',' ? '/' : char(std::toupper(uint8_t(c)));
    return keys;
}

// Page IDs preserve 0 = Settings and 1 = Controls for options_menu.cpp::rows::Page().
constexpr int kSettingsPage = 0;
constexpr int kKeyboardPage = 1;
constexpr int kMultiplayerPage = 2;
constexpr int kCoopPage = 2;  // (historic name: the TDM's page)
constexpr int kCampaignCoopPage = 3;  // the campaign co-op (src/game/seamless)
constexpr int kSessionPage = 4;       // v0.6 live session overview (shown when online)

struct NavPage {
    int id;
    const char* label;
    bool online_only;
};
constexpr NavPage kNavPages[] = {
    {kSessionPage, "MATCH", true},
    {kMultiplayerPage, "MULTIPLAYER", false},
    {kCampaignCoopPage, "CAMPAIGN CO-OP", false},
    {kSettingsPage, "SETTINGS", false},
    {kKeyboardPage, "CONTROLS", false},
};

bool HasActiveOnlineSession() {
    if (game::coop::pvp::Enabled() || net::NetworkManager::Get().GetMode() != net::NetMode::Offline) return true;
    return ::coop::GetSession().running;
}

std::vector<NavPage> VisibleNavPages() {
    const bool online = HasActiveOnlineSession();
    std::vector<NavPage> out;
    out.reserve(std::size(kNavPages));
    for (const auto& nav : kNavPages) {
        if (nav.online_only && !online) continue;
        out.push_back(nav);
    }
    return out;
}

int NavIndexForPage(const std::vector<NavPage>& pages, int page) {
    for (int i = 0; i < int(pages.size()); ++i) {
        if (pages[i].id == page) return i;
    }
    return 0;
}

void RestoreDefaults(int page) {
    if (page == kCoopPage || page == kCampaignCoopPage || page == kSessionPage) return;
    game::Options& o = game::Opt();
    if (page == kKeyboardPage) {
        o.mouse_sensitivity = game::Options{}.mouse_sensitivity;
        o.invert_mouse = false;
        o.hold_aim = true;
        o.walk_speed = game::Options{}.walk_speed;
        input::ResetBindings();
        return;
    }
    game::Options keep = o;
    Get() = Settings{};
    o = game::Options{};
    o.mouse_sensitivity = keep.mouse_sensitivity;
    o.invert_mouse = keep.invert_mouse;
    o.hold_aim = keep.hold_aim;
    o.walk_speed = keep.walk_speed;
    o.keys = keep.keys;
    Changed(true);
}

// the row being rebound, -1 when idle; its keys must be released before the next press binds
std::atomic<int> g_capture{-1};
int g_capture_slot = 0;  // its box: 0 the key, 1 the alternate
int g_hovered_box = -1;  // the box under the mouse or focused with a key in it, this frame
bool g_capture_armed = false;
int g_capture_done = 0;  // frame of the last bind, the key that bound must not start another
int g_page = kMultiplayerPage;
// the monitor, display mode and resolution wait for Apply, as Windows' display settings do; closing drops them
bool g_display_held = false;
Settings g_display;  // the held display mode and resolution

void HoldDisplay(int id, int step) {
    const Settings& s = Get();
    if (!g_display_held) {
        g_display_monitor = game::Opt().monitor;
        g_display.display_mode = s.display_mode;
        g_display.width = s.width;
        g_display.height = s.height;
    }
    RowText(id, step, g_display);
    g_display_held = g_display_monitor != game::Opt().monitor || g_display.display_mode != s.display_mode ||
                     g_display.width != s.width || g_display.height != s.height;
}

void Apply() {
    Settings& s = Get();
    game::Opt().monitor = g_display_monitor;
    s.display_mode = g_display.display_mode;
    s.width = g_display.width;
    s.height = g_display.height;
    g_display_held = false;
    Changed(true);
}

// the action's key and its alternate as their boxes show them, the alternate blank when there is none
std::vector<std::string> KeyBoxes(size_t action) {
    std::string keys = input::Binding(action);
    size_t comma = keys.find(',');
    std::string second;
    if (comma != std::string::npos) second = keys.substr(comma + 1);
    second = second.substr(0, second.find(','));
    if (!second.empty()) second = KeyText(second);
    return {KeyText(keys.substr(0, comma)), second};
}

constexpr float kKeyBoxEms = 10.0f;  // a key box's width when the row has two

// label left, a box per key right (the key and its alternate side by side), ending where the other rows' values do;
// Enter or click starts a box's capture, right click or Delete sets `cleared`; returns the box, -1 for none
int BindRow(const char* label, const std::vector<std::string>& keys, int capturing, int& cleared) {
    const ImGuiStyle& style = ImGui::GetStyle();
    RowBox row = MeasureRow();
    float value_end = row.row_x + row.row_w - row.block_w + row.row_h + style.ItemSpacing.x + row.value_w;
    int n = int(keys.size());
    int pressed = -1;
    float box_w = n > 1 ? row.em * kKeyBoxEms : row.value_w;
    ImGui::PushID(label);
    RowLabel(row, label);
    for (int i = 0; i < n; i++) {
        float x = value_end - float(n - i) * box_w - float(n - 1 - i) * style.ItemSpacing.x;
        ImGui::SetCursorPos(ImVec2(x, row.row_y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##key", ImVec2(box_w, row.row_h))) pressed = i;
        bool deleted = ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Delete, false);
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right) || deleted) cleared = i;
        bool pointed = ImGui::IsItemHovered() || ImGui::IsItemFocused();
        if (pointed && !keys[i].empty() && keys[i] != kUnbound) g_hovered_box = i;
        bool lit = capturing == i || ImGui::IsItemFocused() || ImGui::IsItemHovered();
        ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                                  ImGui::GetColorU32(lit ? ImGuiCol_Header : ImGuiCol_FrameBg));
        // key names as they are
        std::string value = keys[i];
        if (capturing == i) value = Ui("PRESS A KEY");
        else if (value == kUnbound) value = Ui(kUnbound);
        float pad = (box_w - ImGui::CalcTextSize(value.c_str()).x) * 0.5f;
        ImGui::SetCursorPos(ImVec2(x + std::max(pad, 0.0f), row.row_y));
        ImGui::AlignTextToFramePadding();
        if (capturing == i) ImGui::PushStyleColor(ImGuiCol_Text, kHeading);
        ImGui::TextUnformatted(value.c_str());
        if (capturing == i) ImGui::PopStyleColor();
        ImGui::PopID();
    }
    ImGui::PopID();
    EndRow(row);
    return pressed;
}

// Escape cancels, any other bindable key or mouse button binds
void PollCapture() {
    if (g_capture < 0) return;
    int vk = input::PressedKey();
    if (!g_capture_armed) {
        g_capture_armed = !vk;
        return;
    }
    if (!vk) return;
    if (vk != VK_ESCAPE) input::Bind(size_t(g_capture.load()), vk, g_capture_slot);
    g_capture = -1;
    g_capture_done = ImGui::GetFrameCount();
}

// not under a bind or on the button that just bound
bool CaptureFree() { return g_capture < 0 && ImGui::GetFrameCount() > g_capture_done + 1; }

void ValueRow(const Row& r) {
    bool held = g_display_held && DisplayRow(r.id);
    bool greyed = Greyed(r.id);
    ImGui::BeginDisabled(greyed);
    int step = OptionRow(r.label, Ui(RowText(r.id, 0, held ? g_display : Get())).c_str());
    ImGui::EndDisabled();
    if (!step || greyed) return;
    if (DisplayRow(r.id)) HoldDisplay(r.id, step);
    else RowText(r.id, step);
}

void KeyRow(const Row& r) {
    int cleared = -1;
    int box = BindRow(r.label, KeyBoxes(size_t(r.id)), g_capture == r.id ? g_capture_slot : -1, cleared);
    // a Delete that answered a capture is no clear
    if (cleared >= 0 && CaptureFree()) input::Bind(size_t(r.id), 0, cleared);
    if (box < 0 || !CaptureFree()) return;
    g_capture_slot = box;
    g_capture = r.id;
    g_capture_armed = false;
}

void DrawSessionPage() {
    auto& net = net::NetworkManager::Get();
    const bool tdm_active = game::coop::pvp::Enabled() || net.GetMode() != net::NetMode::Offline;
    const ::coop::Session coop_session = ::coop::GetSession();
    const bool coop_active = !tdm_active && coop_session.running;

    if (!tdm_active && !coop_active) {
        g_page = kMultiplayerPage;
        game::MultiplayerManager::Get().DrawImGuiMenu();
        return;
    }

    if (tdm_active) {
        const auto match = game::mp::match::MatchStatus();
        const auto* map = game::mp::map::ActiveMap();
        const auto* mode = game::mp::ActiveMode();
        const unsigned rem_s = (match.remaining_ms + 999u) / 1000u;
        const bool regen = game::mp::match::HealthRegenerationEnabled();

        // Compact live scoreboard + map + status card
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->ChannelsSplit(2);
        draw->ChannelsSetCurrent(1);
        const ImVec2 card_min = ImGui::GetCursorScreenPos();
        ImGui::BeginGroup();
        ImGui::Indent(16.0f);
        ImGui::Dummy(ImVec2(0, 6.0f));

        const char* phase_label = (match.phase == 2) ? "IN MATCH"
                                : (match.phase == 1) ? "PREPARING..."
                                : (match.phase == 3) ? "RESULTS"
                                : "WAITING FOR PLAYERS";
        ImGui::TextColored(theme::kGold, "%s", Ui(phase_label).c_str());
        ImGui::SameLine();
        ImGui::TextColored(theme::kMuted, "  ·  %s", map ? map->name : "Team Deathmatch");
        if (net.IsConnected()) {
            ImGui::SameLine();
            ImGui::TextColored(theme::kMuted, "  ·  %.0f ms", net.GetPing());
        }

        ImGui::Dummy(ImVec2(0, 4.0f));
        ImGui::PushFont(fonts::Large());
        ImGui::TextColored(theme::kAlly, "%d", match.frags[0]);
        ImGui::SameLine();
        ImGui::TextColored(theme::kMuted, " : ");
        ImGui::SameLine();
        ImGui::TextColored(theme::kDanger, "%d", match.frags[1]);
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetFontSize() * 0.45f);
        ImGui::TextColored(theme::kMuted, "   %u:%02u   ·   %s",
                           rem_s / 60u, rem_s % 60u,
                           Ui(regen ? "REGEN ON" : "REGEN OFF", false).c_str());

        ImGui::Dummy(ImVec2(0, 6.0f));
        ImGui::Unindent(16.0f);
        ImGui::EndGroup();
        const ImVec2 card_max(card_min.x + ImGui::GetContentRegionAvail().x, ImGui::GetItemRectMax().y + 2.0f);
        draw->ChannelsSetCurrent(0);
        theme::DrawAccentCardFrame(draw, card_min, card_max, theme::kGoldU32);
        draw->ChannelsMerge();

        ImGui::Dummy(ImVec2(0, 10.0f));

        // Teams side-by-side + balanced team switch
        int t0 = 0, t1 = 0;
        const bool can_switch = game::mp::match::CanLocalSwitchTeam(&t0, &t1);
        const uint8_t local_id = net.GetLocalPlayerId();
        const uint8_t local_team = mode ? mode->GetTeam(local_id) : 0;
        const auto players = net.GetPlayers();

        if (ImGui::BeginTable("##session_teams", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV)) {
            ImGui::TableNextRow();
            for (uint8_t team = 0; team < 2; ++team) {
                ImGui::TableNextColumn();
                const ImVec4 col = (team == 0) ? theme::kAlly : theme::kDanger;
                const char* tname = mode ? mode->GetTeamName(team) : (team == 0 ? "Black Ops" : "Seventh Wave");
                ImGui::TextColored(col, "%s (%d)", tname, team == 0 ? t0 : t1);
                ImGui::Separator();
                int shown = 0;
                for (const auto& pl : players) {
                    if (!pl.active || (net.IsDedicated() && pl.id == 0)) continue;
                    const uint8_t pt = mode ? mode->GetTeam(pl.id) : (pl.id & 1u);
                    if (pt != team) continue;
                    const bool is_me = (pl.id == local_id);
                    ImGui::TextColored(is_me ? theme::kGold : theme::kText, "%s%s",
                                       pl.name.c_str(), is_me ? " *" : "");
                    ++shown;
                }
                if (!shown) ImGui::TextColored(theme::kMuted, "%s", Ui("Empty", false).c_str());
            }
            ImGui::EndTable();
        }

        ImGui::Dummy(ImVec2(0, 10.0f));
        const char* switch_label = (local_team == 0) ? "SWITCH TO SEVENTH WAVE" : "SWITCH TO BLACK OPS";
        ImGui::BeginDisabled(!can_switch);
        if (ImGui::Button(Ui(switch_label, false).c_str(), ImVec2(0, ImGui::GetFrameHeight() * 1.15f))) {
            game::mp::match::RequestTeamSwitch();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (theme::DangerButton(Ui("LEAVE MATCH", false).c_str(), ImVec2(0, ImGui::GetFrameHeight() * 1.15f))) {
            game::TeardownMultiplayerSession();
            game::RequestReturnToFrontEnd();
            g_page = kMultiplayerPage;
        }
        if (!can_switch && mode && mode->IsTeamBased()) {
            ImGui::TextColored(theme::kMuted, "%s (%d × %d)",
                               Ui("Switch blocked to keep teams balanced.", false).c_str(), t0, t1);
        }

        // Quick multiplayer audio controls right inside the F10 MATCH tab
        ImGui::Dummy(ImVec2(0, 8.0f));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, 6.0f));
        game::Options& opt = game::Opt();
        ImGui::TextColored(theme::kGold, "%s", Ui("MULTIPLAYER AUDIO").c_str());
        ImGui::Dummy(ImVec2(0, 4.0f));
        const std::string music_btn = Ui(opt.mp_music_enabled ? "MUSIC: ON" : "MUSIC: OFF", false);
        if (ImGui::Button(music_btn.c_str())) {
            opt.mp_music_enabled = !opt.mp_music_enabled;
            Changed(false);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!opt.mp_music_enabled);
        if (ImGui::Button(Ui("NEXT TRACK", false).c_str())) {
            RequestNextMusicTrack();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        const std::string sounds_btn = Ui(opt.mp_sounds_enabled ? "MP SOUNDS: ON" : "MP SOUNDS: OFF", false);
        if (ImGui::Button(sounds_btn.c_str())) {
            opt.mp_sounds_enabled = !opt.mp_sounds_enabled;
            Changed(false);
        }
        return;
    }

    // Active Campaign Co-op room summary reuses the guided co-op panel directly.
    ::coop::panel::Draw();
}

void DrawRows(int page) {
    if (page == kSessionPage) {
        DrawSessionPage();
        return;
    }
    if (page == kCampaignCoopPage) {
        ::coop::panel::Draw();
        return;
    }
    if (page == kCoopPage) {
        game::MultiplayerManager::Get().DrawImGuiMenu();
        return;
    }
    size_t count = 0;
    const Row* list = rows::Page(page, &count);
    for (size_t i = 0; i < count; i++) {
        const Row& r = list[i];
        if (r.kind == Kind::Heading) Section(r.label);
        else if (r.kind == Kind::Value) ValueRow(r);
        else KeyRow(r);
    }
}

void Defaults() {
    g_capture = -1;
    if (g_page == kSettingsPage) g_display_held = false;
    RestoreDefaults(g_page);
}

void DrawHeader() {
    auto& net = net::NetworkManager::Get();
    const bool tdm_active = game::coop::pvp::Enabled() || net.GetMode() != net::NetMode::Offline;
    const ::coop::Session coop_session = ::coop::GetSession();
    const bool coop_active = !tdm_active && coop_session.running;

    ImGui::PushFont(fonts::Heading());
    ImGui::TextColored(theme::kText, "BLACK");
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetFontSize() * 0.25f);
    ImGui::TextColored(theme::kGold, "0.6");

    std::string status_line;
    ImU32 dot_col = IM_COL32(130, 138, 124, 255);
    if (tdm_active) {
        const auto* map = game::mp::map::ActiveMap();
        status_line = std::string(map ? map->name : "TDM");
        if (net.IsConnected()) {
            char ping_buf[32];
            std::snprintf(ping_buf, sizeof(ping_buf), " · %.0f ms", net.GetPing());
            status_line += ping_buf;
        }
        dot_col = theme::kOnlineU32;
    } else if (coop_active) {
        status_line = !coop_session.room_code.empty() ? ("Co-op · " + coop_session.room_code) : coop_session.status;
        dot_col = theme::kAllyU32;
    } else {
        status_line = Ui("OFFLINE", false);
    }

    const float close_w = ImGui::GetFrameHeight() * 1.25f;
    const float status_w = ImGui::CalcTextSize(status_line.c_str()).x;
    const float right_edge = ImGui::GetWindowContentRegionMax().x;
    const float status_x = right_edge - close_w - status_w - 28.0f;
    if (status_x > ImGui::GetCursorPosX() + 120.0f) {
        ImGui::SameLine(status_x);
        const ImVec2 dot_pos = ImGui::GetCursorScreenPos();
        theme::DrawStatusDot(ImGui::GetWindowDrawList(),
                             ImVec2(dot_pos.x + 5.0f, dot_pos.y + ImGui::GetFrameHeight() * 0.5f),
                             4.0f, dot_col);
        ImGui::Dummy(ImVec2(14.0f, 0.0f));
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::kMuted, "%s", status_line.c_str());
    }

    ImGui::SameLine(right_edge - close_w);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::kRaisedHover);
    if (ImGui::Button("×##close_f10", ImVec2(close_w, ImGui::GetFrameHeight()))) {
        ToggleMenu();
    }
    ImGui::PopStyleColor(2);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
}

void StepNavigation(const std::vector<NavPage>& pages) {
    int step = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) - ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false);
    const bool requested = g_open_multiplayer.exchange(false);
    if (requested) {
        g_page = kMultiplayerPage;
        g_capture = -1;
        return;
    }
    const bool visible = std::any_of(pages.begin(), pages.end(), [](const NavPage& p) { return p.id == g_page; });
    if (!visible && !pages.empty()) g_page = pages[0].id;
    if (step && CaptureFree() && !pages.empty()) {
        const int idx = StepIndex(NavIndexForPage(pages, g_page), step, int(pages.size()));
        g_page = pages[idx].id;
        g_capture = -1;
    }
}

void DrawSidebarNav(const std::vector<NavPage>& pages, float width) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::kSidebar);
    ImGui::BeginChild("##nav", ImVec2(width, 0), ImGuiChildFlags_Border);
    ImGui::Dummy(ImVec2(0, 4.0f));
    for (const auto& nav : pages) {
        const bool selected = (g_page == nav.id);
        ImGui::PushID(nav.id);
        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Button, theme::kRaised);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::kRaisedHover);
            ImGui::PushStyleColor(ImGuiCol_Text, theme::kGold);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::kRaised);
            ImGui::PushStyleColor(ImGuiCol_Text, theme::kText);
        }
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.0f, 9.0f));
        const std::string label = Ui(nav.label, false);
        if (ImGui::Button(label.c_str(), ImVec2(-1.0f, 0.0f))) {
            if (g_page != nav.id) {
                g_page = nav.id;
                g_capture = -1;
            }
        }
        if (selected) {
            const ImVec2 bmin = ImGui::GetItemRectMin();
            const ImVec2 bmax = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddRectFilled(bmin, ImVec2(bmin.x + 3.0f, bmax.y), theme::kGoldU32);
        }
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(3);
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void DrawCompactNav(const std::vector<NavPage>& pages) {
    for (size_t i = 0; i < pages.size(); ++i) {
        if (i > 0) ImGui::SameLine();
        const auto& nav = pages[i];
        const bool selected = (g_page == nav.id);
        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Button, theme::kRaised);
            ImGui::PushStyleColor(ImGuiCol_Text, theme::kGold);
        }
        if (ImGui::Button(Ui(nav.label, false).c_str())) {
            g_page = nav.id;
            g_capture = -1;
        }
        if (selected) ImGui::PopStyleColor(2);
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
}

void DrawFooter(float em) {
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    const bool online = HasActiveOnlineSession();
    const char* hint = online ? "Online match continues in real time"
                              : "F10 or Esc to return to the game";
    if (g_capture >= 0) hint = "Press a key or mouse button to bind, Escape cancels";
    else if (g_page == kKeyboardPage && g_hovered_box >= 0) hint = "Right click or Delete clears the key";

    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kDim, "%s", Ui(hint, false).c_str());

    const bool has_settings_buttons = (g_page == kSettingsPage || g_page == kKeyboardPage);
    const std::string back_label = Ui("BACK TO GAME", false);
    const float back_w = std::max(em * 8.2f, ImGui::CalcTextSize(back_label.c_str()).x + 28.0f);
    if (!has_settings_buttons) {
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 12.0f, ImGui::GetWindowContentRegionMax().x - back_w));
        if (theme::PrimaryButton(back_label.c_str(), ImVec2(back_w, 0))) ToggleMenu();
        return;
    }
    const float bw = em * 6.8f;
    const float total_w = back_w + bw * 2.0f + ImGui::GetStyle().ItemSpacing.x * 2.0f;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 12.0f, ImGui::GetWindowContentRegionMax().x - total_w));
    if (ImGui::Button(Ui("Defaults", false).c_str(), ImVec2(bw, 0))) Defaults();
    ImGui::SameLine();
    ImGui::BeginDisabled(!g_display_held);
    if (ImGui::Button(Ui("Apply", false).c_str(), ImVec2(bw, 0))) Apply();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (theme::PrimaryButton(back_label.c_str(), ImVec2(back_w, 0))) ToggleMenu();
}

void DrawPanel() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    // Light tactical veil so the live game remains clearly visible behind the F10 overlay.
    bg->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
                      ImGui::ColorConvertFloat4ToU32(theme::kBgVeil));

    const float em = ImGui::GetFontSize();
    const float max_w = std::max(320.0f, vp->WorkSize.x - 40.0f);
    const float max_h = std::max(280.0f, vp->WorkSize.y - 40.0f);
    const float win_w = std::clamp(vp->WorkSize.x * 0.68f, std::min(580.0f, max_w), std::min(880.0f, max_w));
    const float win_h = std::clamp(vp->WorkSize.y * 0.74f, std::min(430.0f, max_h), std::min(590.0f, max_h));
    const ImVec2 center = vp->GetCenter();
    const ImVec2 wmin(center.x - win_w * 0.5f, center.y - win_h * 0.5f);
    const ImVec2 wmax(center.x + win_w * 0.5f, center.y + win_h * 0.5f);
    theme::DrawOverlayShadow(bg, wmin, wmax);

    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_Always);
    for (const auto& [col, color] : kPanelColors) ImGui::PushStyleColor(col, color);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 5.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 1.15f, em * 0.95f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 7.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 8.0f));
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar;
    if (ImGui::Begin("##settings", nullptr, kFlags)) {
        // Signature gold top accent bar along the overlay panel.
        ImGui::GetWindowDrawList()->AddRectFilled(wmin, ImVec2(wmax.x, wmin.y + 2.5f), theme::kGoldU32);

        const auto pages = VisibleNavPages();
        StepNavigation(pages);
        DrawHeader();
        const float footer = ImGui::GetFrameHeightWithSpacing() + em * 0.95f;
        const bool compact = (win_w < em * 34.0f);
        if (compact) {
            DrawCompactNav(pages);
            ImGui::BeginChild("##rows", ImVec2(0, -footer), ImGuiChildFlags_NavFlattened);
            g_hovered_box = -1;
            DrawRows(g_page);
            ImGui::EndChild();
        } else {
            ImGui::BeginChild("##body", ImVec2(0, -footer), ImGuiChildFlags_None);
            const float nav_w = std::clamp(em * 10.5f, 155.0f, 215.0f);
            DrawSidebarNav(pages, nav_w);
            ImGui::SameLine(0.0f, em * 0.9f);
            ImGui::BeginChild("##rows", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
            g_hovered_box = -1;
            DrawRows(g_page);
            ImGui::EndChild();
            ImGui::EndChild();
        }
        DrawFooter(em);
    }
    ImGui::End();
    ImGui::PopStyleVar(6);
    ImGui::PopStyleColor(int(std::size(kPanelColors)));
}

// the game window's monitor's refresh rate, read again each second (a mode change, a move to another monitor); 0
// when unreadable
uint32_t RefreshRate() {
    static uint32_t rate = 0;
#ifdef XBE_WIN32_HOST
    static ULONGLONG next = 0;
    ULONGLONG now = GetTickCount64();
    if (now < next) return rate;
    next = now + 1000;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    HMONITOR monitor = MonitorFromWindow(static_cast<HWND>(Window()), MONITOR_DEFAULTTOPRIMARY);
    bool read = GetMonitorInfoW(monitor, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &mode);
    rate = read && mode.dmDisplayFrequency > 1 ? mode.dmDisplayFrequency : 0;
#elif defined(BLACK_WEB_MULTIPLAYER)
    rate = 60;
#else
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
    if (mode && mode->refresh_rate > 1.0f) rate = uint32_t(mode->refresh_rate);
    else rate = 60;
#endif
    return rate;
}

// as app::Pace, at this cap
void PaceAt(uint32_t cap) {
    using clock = std::chrono::steady_clock;
    static clock::time_point next = clock::now();
    auto now = clock::now();
    if (!cap) {
        next = now;
        return;
    }
    auto period = std::chrono::nanoseconds(1000000000ull / cap);
    next += period;
#ifdef XBE_WIN32_HOST
    while (clock::now() + std::chrono::milliseconds(2) < next) Sleep(1);
#elif defined(BLACK_WEB_MULTIPLAYER)
    while (clock::now() + std::chrono::milliseconds(2) < next) std::this_thread::sleep_for(std::chrono::milliseconds(1));
#else
    while (clock::now() + std::chrono::milliseconds(2) < next) SDL_Delay(1);
#endif
    while (clock::now() < next) std::this_thread::yield();
}

}  // namespace

void PaceFrame() {
    if (Get().fps_cap != kFpsCapRefresh) {
        Pace();
        return;
    }
    // a few under, so a variable refresh display stays in its range and vsync never waits a whole refresh
    constexpr uint32_t kRefreshMargin = 3;
    uint32_t rate = RefreshRate();
    PaceAt(rate > kRefreshMargin ? rate - kRefreshMargin : 0);
}

const rows::Row* rows::Page(int page, size_t* count) {
    if (page == kCoopPage) {
        *count = 0;
        return nullptr;
    }
    if (page == kKeyboardPage) {
        *count = InputRows().size();
        return InputRows().data();
    }
    static const std::vector<Row> rows = [] {
        std::vector<Row> out(std::begin(kSettingsRows), std::end(kSettingsRows));
        if (!game::HasLanguages()) std::erase_if(out, [](const Row& row) { return row.id == kLanguage; });
#ifdef BLACK_WEB_MULTIPLAYER
        // Reuse the native menu's rows, showing only working browser settings.
        // Desktop display/renderer controls do not belong in the web build.
        std::erase_if(out, [](const Row& row) { return row.kind==Kind::Value && Greyed(row.id); });
        for(size_t i=out.size();i>0;--i){const size_t at=i-1;if(out[at].kind==Kind::Heading&&(at+1==out.size()||out[at+1].kind==Kind::Heading))out.erase(out.begin()+at);}
#endif
        return out;
    }();
    *count = rows.size();
    return rows.data();
}

std::string rows::Value(const Row& row, int step) {
    return row.kind == Kind::Bind ? KeyText(input::Binding(size_t(row.id))) : RowText(row.id, step);
}

void rows::Defaults(int page) { RestoreDefaults(page); }

bool rows::Enabled(const Row& row) { return row.kind != Kind::Value || !Greyed(row.id); }

bool MenuOpen() {
    return g_open.load(std::memory_order_relaxed) ||
           game::tdm::client_runtime::UICapturing() ||
           AdminDebugOpen() ||
           game::coop::pvp::ChoosingLoadout() ||
           game::MultiplayerManager::Get().IsChatOpen();
}

bool AdminDebugOpen() { return g_admin_debug_open.load(std::memory_order_relaxed); }

void SetAdminDebugOpen(bool open) {
    g_admin_debug_open.store(open, std::memory_order_relaxed);
    if (open) {
        g_open.store(false, std::memory_order_relaxed);
        g_capture = -1;
        g_display_held = false;
        input::ReleaseCursor();
    }
}

bool Capturing() { return g_capture >= 0; }

void OpenMultiplayerMenu() {
    game::tdm::client_runtime::DismissUI();
    g_open_multiplayer.store(true);g_open.store(true);input::ReleaseCursor();
}

void ToggleMenu() {
    if(game::tdm::client_runtime::UICapturing())game::tdm::client_runtime::DismissUI();
    if (AdminDebugOpen()) {
        SetAdminDebugOpen(false);
        return;
    }
    bool open = !MenuOpen();
    if (open) {
        if (game::tdm::menu::Enabled()) g_open_multiplayer.store(true);
        else g_page = HasActiveOnlineSession() ? kSessionPage : kMultiplayerPage;
    }
    g_open.store(open, std::memory_order_relaxed);
    g_capture = -1;
    g_display_held = false;
    if (open) input::ReleaseCursor();
}

void DrawUi(double fps) {
    game::g_fps = float(fps);
    // Open the internal F10 menu once automatically on game load (without auto-joining any match).
    static bool s_auto_opened_on_boot = false;
    if (!s_auto_opened_on_boot) {
        s_auto_opened_on_boot = true;
        if (!MenuOpen() && !HasActiveOnlineSession()) {
            g_page = kMultiplayerPage;
            g_open.store(true, std::memory_order_relaxed);
            input::ReleaseCursor();
        }
    }
    game::MultiplayerManager::Get().DrawAdminDebug();
    ImGuiIO& io = ImGui::GetIO();
    if (MenuOpen()) io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    else io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.KeyRepeatRate = 0.1f;  // held arrows step ten times a second, ImGui's twenty is too fast for settings
    // Keep supersampled Roboto-Medium crisp and readable across 720p, 1080p and HiDPI displays.
    io.FontGlobalScale = std::clamp(io.DisplaySize.y / 860.0f, 0.88f, 1.25f);

    // Multiplayer tick and in-game 3D HUD
    float dt = (fps > 0) ? float(1.0 / fps) : 0.016f;
    // The co-op shares the tick with the transport; it does not add a clock.
    // It goes first, so the role of this process is known before the first
    // packet of the session is handled.
#ifndef BLACK_WEB_MULTIPLAYER
    game::coop::Adapter::Get().Tick(dt);
    game::MultiplayerManager::Get().Update(dt);
#endif
    game::MultiplayerManager::Get().DrawImGuiHUD();
    ::coop::panel::DrawMarkers();  // the campaign co-op's partners' names

    if (g_open.load(std::memory_order_relaxed)) {
        PollCapture();
        DrawPanel();
    }
}

}  // namespace app
