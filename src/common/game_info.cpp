#include "tdm_client_runtime.h"
#include "mp_match.h"
#include "mp_jump.h"
#include "tdm_native_session.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iterator>

#ifdef XBE_WIN32_HOST
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <toml++/toml.hpp>

#include "app/app.h"
#include "audio/output.h"
#include "common/menu.h"
#include "common/monitor.h"
#include "common/mouse_keyboard.h"
#include "common/options.h"
#include "multiplayer.h"
#include "game/seamless/coop.h"
#include "game/seamless/coop_control.h"
#include "game/seamless/coop_life.h"
#include "game/mp/audio/mp_voice_manager.h"
#include "common/dev_hooks.h"

namespace game {

namespace {

#ifdef XBE_WIN32_HOST
constexpr uint32_t kHostApplyDisplay = WM_APP + 1;  // main.cpp's kApplyDisplay
constexpr intptr_t kKeyWasDown = 1 << 30;  // WM_KEYDOWN lParam: a held key's repeat

// the panel shows the system arrow, the game's menus their own cursor, play none
HCURSOR WindowCursor() {
    if (app::MenuOpen()) return LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
    if (input::CursorShown()) return static_cast<HCURSOR>(app::CursorImage());
    return nullptr;
}

// the panel's keys and the mouse; F3 and the display mode stay with the host
bool Message(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result) {
    using namespace app;
    switch (msg) {
        case WM_CREATE:
            UpdateSplashMonitor();
            UpdateWindowMonitor(hwnd);
            break;
        case kHostApplyDisplay:
            UpdateWindowMonitor(hwnd);
            break;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (!(lp & kKeyWasDown) && input::PanelKey(int(wp))) {
                ToggleMenu();
                *result = 0;
                return true;
            }
            if (!(lp & kKeyWasDown) && !MenuOpen() && input::HudKey(int(wp))) {
                g_hide_hud = !g_hide_hud;
                *result = 0;
                return true;
            }
            if (msg == WM_KEYDOWN && wp == VK_ESCAPE && MenuOpen() && !Capturing()) ToggleMenu();
            break;
        case WM_SYSCOMMAND:
            // a bound Alt must not open the window menu
            if ((wp & 0xFFF0) == SC_KEYMENU) {
                *result = 0;
                return true;
            }
            break;
        case WM_CHAR:
            input::OnChar(unsigned(wp));
            break;
        case WM_INPUT:
            input::OnRawInput(reinterpret_cast<void*>(lp));
            break;
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE) input::ReleaseCursor();
            break;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                SetCursor(WindowCursor());
                *result = TRUE;
                return true;
            }
            break;
    }
    return false;
}
#else
bool Message(void*, uint32_t, uintptr_t, intptr_t, intptr_t*) { return false; }
#endif

// port 0 has the keyboard; the game sees no input while the panel is open
void Pad(int port, input::Pad& pad) {
    if (game::tdm::native_session::Enabled()) {
        if(port==0 && game::tdm::client_runtime::Enabled()) {
            input::SeenPad(pad);
            pad.connected = true;
            if(!app::MenuOpen())input::Keyboard(pad);
            else pad=input::Pad{.connected=true};
            uint32_t flags=0;
            if(!app::MenuOpen()) {
                if(input::CrouchHeld()||(pad.buttons&0x40)||game::coop::jump::IsCrouching())flags|=1;
                if(pad.buttons&0x80)flags|=2;
                if(input::JumpHeld()||game::coop::jump::IsAirborne())flags|=4;
            }
            game::tdm::client_runtime::CapturePad(pad.lx,pad.ly,flags,pad.analog[7]>0,
                (pad.analog[0]?1u:0u)|(pad.analog[1]?2u:0u)|(pad.analog[6]?4u:0u));
            const bool jump_allowed = !app::MenuOpen() && game::tdm::client_runtime::GameplayInputEnabled();
            game::coop::jump::CaptureInput(input::TakeJumpPress(),
                (flags & 1) != 0, jump_allowed);
            return;
        }
        pad = input::Pad{.connected = port == 0};
        return;
    }
    if (::coop::control::Override(port, pad)) return;  // the co-op: a test copy plays the control channel's pad
    input::SeenPad(pad);
    ::coop::PadRescue(port, pad.buttons);  // the co-op: L3 + R3 held a second, "get me out of here"
    if (port == 0) pad.connected = true;
    if(port==0&&game::coop::pvp::Enabled()&&(!app::MenuOpen()||game::coop::pvp::ChoosingLoadout())&&
       (std::abs(int(pad.lx))>8000||std::abs(int(pad.ly))>8000||input::MovementHeld()))game::coop::pvp::ArmoryMovement();
    if (app::MenuOpen()) pad = input::Pad{.connected = pad.connected};
    else if (port == 0) input::Keyboard(pad);
    if (port == 0) {
        uint16_t buttons = 0;
        // The synthetic stick: a diagnostic for the calibration and for the
        // physics of the body of the partner. The instances of the gate run
        // without a person at the keyboard, so without this the stick is
        // always at rest and nothing that depends on the movement can be
        // measured.
        //
        // BLACK_COOP_TEST_STICK=x,y pushes the stick: the numbers are the
        // axes as the game reads them, -1..1.
        {
            // the stick is read once: the variable is cached, the way the
            // other probes of the project cache theirs
            static const float stick_x = [] {
                const char* value = dev::Env("BLACK_COOP_TEST_STICK");
                return value ? static_cast<float>(std::atof(value)) : 0.0f;
            }();
            static const float stick_y = [] {
                const char* value = dev::Env("BLACK_COOP_TEST_STICK");
                if (!value) return 0.0f;
                const char* comma = std::strchr(value, ',');
                return comma ? static_cast<float>(std::atof(comma + 1)) : 0.0f;
            }();
            static const bool probed = [] {
                const char* value = dev::Env("BLACK_COOP_TEST_STICK");
                return value && value[0] != '\0';
            }();
            // The stick of the test only fills in for a keyboard that is
            // not there: a person at the keyboard keeps the keyboard, and
            // the test does not take the game away from them.
            //
            // The test is for the keyboard that is NOT there, so the
            // question is not which device is in use - the keyboard is the
            // device in use from the first frame - but whether a person
            // has touched it. With nobody there, the stick of the test
            // holds; with a person there, the keyboard wins.
            // BLACK_COOP_TEST_STICK_DELAY=s holds the stick back for s seconds
            // from the start of the process, so a run can watch a character
            // start to walk from standing.
            static const auto started = std::chrono::steady_clock::now();
            static const float delay = [] {
                const char* value = dev::Env("BLACK_COOP_TEST_STICK_DELAY");
                return value ? static_cast<float>(std::atof(value)) : 0.0f;
            }();
            // BLACK_COOP_TEST_STICK_FOR=s lets go of it s seconds after it
            // was pushed, so a run can watch a character stop.
            static const float hold = [] {
                const char* value = dev::Env("BLACK_COOP_TEST_STICK_FOR");
                return value ? static_cast<float>(std::atof(value)) : 0.0f;
            }();
            const float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - started).count();
            const bool due = elapsed >= delay && (hold <= 0.0f || elapsed < delay + hold);
            if (probed && due && !input::KeyboardUsed()) {
                pad.lx = static_cast<int>(stick_x * 32767.0f);
                pad.ly = static_cast<int>(stick_y * 32767.0f);
            }
        }
        // Native crouch input for repeatable rig measurements; never enabled in manual launcher.
        static const bool test_crouch=[] {const char* v=dev::Env("BLACK_COOP_TEST_CROUCH");return v&&v[0]=='1';}();
        if(test_crouch&&!app::MenuOpen()&&!input::KeyboardUsed())pad.buttons|=1u<<6;
        // a crouch kept from the last life (the native toggle survives death): one tap stands up
        if(game::coop::pvp::StandPulse())pad.buttons|=1u<<6;
        // BLACK_COOP_TEST_TRIGGER=1 pulls the trigger of the test: pressed
        // and let go every few polls (the pistol of the level fires once a
        // press), in bursts of half a second every two, like the stick only
        // while nobody is at the keyboard (docs/COOP-PLANO.md, F2).
        {
            static const bool trigger = [] {
                const char* value = dev::Env("BLACK_COOP_TEST_TRIGGER");
                return value && value[0] == '1';
            }();
            static uint32_t polls = 0;
            if (trigger && !app::MenuOpen() && !input::KeyboardUsed() && (polls % 120) < 30 && (polls % 6) < 3) pad.analog[7] = 255;
            if (trigger) ++polls;
        }
        // BLACK_COOP_TEST_USE=1 presses "use" (analog 2) in pulses, like the
        // trigger of the test, while nobody is at the keyboard: a run can take
        // an item of the level.
        {
            static const bool use = [] {
                const char* value = dev::Env("BLACK_COOP_TEST_USE");
                return value && value[0] == '1';
            }();
            static uint32_t polls = 0;
            if (use && !app::MenuOpen() && !input::KeyboardUsed() && (polls % 60) < 10) pad.analog[2] = 255;
            if (use) ++polls;
        }
        if (pad.analog[7] > 0) buttons |= net::coop::kInputFire;
        if (pad.buttons & (1u << 7)) buttons |= net::coop::kInputAim;
        if (pad.buttons & (1u << 6)) buttons |= net::coop::kInputCrouch;
        if (pad.analog[2] > 0) buttons |= net::coop::kInputUse;
        ::coop::SetLocalUseHeld(!app::MenuOpen() && pad.analog[2] > 128);
        if (!app::MenuOpen()&&input::JumpHeld()) buttons |= net::coop::kInputJump;
        // TAB (the pad's Back) is the scoreboard in a match: the native
        // objectives screen of the campaign opened under it as well
        if (game::coop::pvp::Enabled()) pad.buttons &= static_cast<decltype(pad.buttons)>(~(1u << 5));
        if(std::abs(int(pad.lx))>8000||std::abs(int(pad.ly))>8000)game::coop::pvp::ArmoryMovement();
        const uint8_t local_player_id = net::NetworkManager::Get().GetLocalPlayerId();
        const bool recording = game::mp::match::SpawnRecorderActive();
        if(game::coop::pvp::Enabled()&&!recording&&(!game::coop::pvp::CanPlay()||
           game::coop::pvp::Health(local_player_id)<=0)){
            pad=input::Pad{.connected=pad.connected};buttons=0;
        }
        const bool jump_allowed=!app::MenuOpen()&&(recording || (game::coop::pvp::Enabled()&&
            game::coop::pvp::Ready()&&game::coop::pvp::CanPlay()&&
            game::coop::pvp::Health(local_player_id)>0));
        const bool jump_pressed = input::TakeJumpPress();
        if (jump_pressed && jump_allowed) {
            game::mp::audio::VoiceManager::Get().OnLocalJumpOrMelee();
        }
        game::coop::jump::CaptureInput(jump_pressed,
            (buttons&net::coop::kInputCrouch)!=0,jump_allowed);

        // Edge detection for local melee attack (grenade throw is triggered authoritatively in mp_match.cpp when grenades > 0)
        static bool prev_melee_held = false;
        // BLACK_COOP_TEST_MELEE=1 swings the rifle butt about once a second
        // while nobody is at the keyboard, like the trigger of the test.
        {
            static const bool melee = [] {
                const char* value = dev::Env("BLACK_COOP_TEST_MELEE");
                return value && value[0] == '1';
            }();
            static uint32_t polls = 0;
            if (melee && !app::MenuOpen() && !input::KeyboardUsed() && (polls % 60) < 5) pad.analog[1] = 255;
            if (melee) ++polls;
        }
        const bool melee_held = !app::MenuOpen() && pad.analog[1] > 128;
        if (melee_held && !prev_melee_held && jump_allowed) {
            game::mp::audio::VoiceManager::Get().OnLocalJumpOrMelee();
            game::mp::match::LocalMelee();
        }
        prev_melee_held = melee_held;

        game::MultiplayerManager::Get().CaptureLocalPad(pad.lx, pad.ly, buttons);
    }
    // the co-op, down: A or Space watches the next living partner
    if (port == 0 || pad.connected) {
        uint16_t watch = pad.buttons;
        if (port == 0 && !app::MenuOpen() && input::JumpHeld()) watch |= 0x1000;
        ::coop::life::PadWatch(port, watch);
    }
}

// no vibration while the keyboard and mouse are in use
void Rumble(int port, uint16_t& left, uint16_t& right) {
    if (port != 0 || !input::KeyboardActive()) return;
    left = 0;
    right = 0;
}

// what the options list cannot hold
void Load(const void* table) {
    const toml::table& t = *static_cast<const toml::table*>(table);
    Options& o = Opt();
    o.monitor = t["monitor"].value_or(o.monitor);
    o.mouse_sensitivity = float(t["mouse_sensitivity"].value_or(double(o.mouse_sensitivity)));
    std::string language = t["language"].value_or(o.language);
    bool known = std::find(std::begin(kLanguages), std::end(kLanguages), language) != std::end(kLanguages);
    if (known) o.language = language;
    o.player_name = t["player_name"].value_or(o.player_name);
    o.last_server = t["last_server"].value_or(o.last_server);
    o.coop_nickname = ::coop::CleanNickname(t["coop_nickname"].value_or(o.coop_nickname));
    if (const toml::table* keys = t["keys"].as_table())
        for (auto&& [id, value] : *keys)
            if (auto v = value.value<std::string>()) o.keys[std::string(id.str())] = *v;
}

// after the settings load, before boot
void Init() {
    BootLanguage();  // latched before the panel can change the setting
    input::LoadBindings();
    audio::SetOutputMode(Opt().audio_output);
    game::mp::audio::VoiceManager::Get().SetSoundsEnabled(Opt().mp_sounds_enabled);
    ::coop::Init();  // the campaign co-op: its settings, the command line, the socket
}

void Save(void* table) {
    toml::table& t = *static_cast<toml::table*>(table);
    const Options& o = Opt();
    t.insert("monitor", o.monitor);
    t.insert("mouse_sensitivity", double(o.mouse_sensitivity));
    t.insert("language", o.language);
    t.insert("player_name", o.player_name);
    t.insert("last_server", o.last_server);
    t.insert("coop_nickname", o.coop_nickname);
    toml::table keys;
    for (const auto& [id, value] : o.keys) keys.insert(id, value);
    t.insert("keys", keys);
}

}  // namespace

Options& Opt() {
    static Options o;
    return o;
}

const std::string& BootLanguage() {
    static const std::string language = Opt().language;
    return language;
}

}  // namespace game

const app::GameInfo app::kGame = {
    .title = L"Black - XBE Recomp",
    .short_title = L"Black",
    .name = L"Black",
    .log = "black",
    .settings = "black.toml",
    .splash = L"BlackLogo",
    .missing = L"Put the game in the assets folder: its disc image (.iso), or default.xbe with GlobData.bin and the "
               L"chars, data, export, language, levels, sound and videos folders beside it.",
    .images = {{"default.xbe", "Black"}},
    .options = {{"skip_intros", &game::Opt().skip_intros, nullptr},
                {"fps_counter", &game::Opt().fps_counter, nullptr},
                {"reload_blur", &game::Opt().reload_blur, nullptr},
                {"fmv_scale", nullptr, &game::Opt().fmv_scale},
                {"hdr_output", &game::Opt().hdr_output, nullptr},
                {"invert_mouse", &game::Opt().invert_mouse, nullptr},
                {"hold_aim", &game::Opt().hold_aim, nullptr},
                {"walk_speed", nullptr, &game::Opt().walk_speed},
                {"sprint_speed", nullptr, &game::Opt().sprint_speed},
                {"coop", nullptr, &game::Opt().coop},
                {"coop_port", nullptr, &game::Opt().coop_port},
                {"fov", nullptr, &game::Opt().fov},
                {"msaa", nullptr, &game::Opt().msaa},
                {"smaa", &game::Opt().smaa, nullptr},
                {"pause_on_focus_loss", &game::Opt().pause_on_focus_loss, nullptr},
                {"draw_distance", nullptr, &game::Opt().draw_distance},
                {"ambient_occlusion", nullptr, &game::Opt().ambient_occlusion},
                {"brightness", nullptr, &game::Opt().brightness},
                {"viewmodel_fov", nullptr, &game::Opt().viewmodel_fov},
                {"audio_output", nullptr, &game::Opt().audio_output},
                {"mp_music_enabled", &game::Opt().mp_music_enabled, nullptr},
                {"mp_music_volume", nullptr, &game::Opt().mp_music_volume},
                {"mp_combat_music", &game::Opt().mp_combat_music, nullptr},
                {"mp_sounds_enabled", &game::Opt().mp_sounds_enabled, nullptr},
                {"host_port", nullptr, &game::Opt().host_port},
                {"discovery_port", nullptr, &game::Opt().discovery_port}},
    .load = game::Load,
    .save = game::Save,
    .init = game::Init,
    .loaded = nullptr,
    .window = input::StartMouse,
    .message = game::Message,
    .ui = app::DrawUi,
    .pad = game::Pad,
    .rumble = game::Rumble,
};
