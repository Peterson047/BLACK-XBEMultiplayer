#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <string>

// the game's own settings, in the settings file through app::kGame.options
namespace game {

// the languages, saved by these codes: English, French, German, Italian, Spanish
inline constexpr const char* kLanguages[] = {"int", "fra", "deu", "ita", "esp"};

struct Options {
    std::string monitor;  // its device name, \\.\DISPLAY2; empty the primary
    bool skip_intros = false;  // logos at boot and the film after pressing start
    bool fps_counter = false;
    uint32_t fmv_scale = 0;  // 4:3 films on a wider screen: 0 fill it, top and bottom cut; 1 kept 4:3
    bool hdr_output = true;  // HDR10 on a display with Windows HDR on
    bool reload_blur = false;  // the screen blurs while reloading: off, it hides the fight
    uint32_t brightness = 115;  // percent: a gamma on the final picture, 100 the game as it is; levels are dark
    uint32_t ambient_occlusion = 0;  // screen space, from the scene's depth: 0 off, 1 SSAO, 2 GTAO
    uint32_t msaa = 0;  // samples a pixel of the scene, 0 off
    uint32_t draw_distance = 1;  // times the game's LOD and draw distances
    float mouse_sensitivity = 1.0f;
    bool invert_mouse = false;
    bool hold_aim = true;  // scopes too, keyboard and mouse
    uint32_t fov = 70;  // horizontal degrees on a 4:3 frame, 70 is the game's
    uint32_t viewmodel_fov = 70;  // the gun and arms, the same measure
    uint32_t walk_speed = 50;  // percent of running, while the walk key is held
    uint32_t audio_output = 0;  // audio::kOutputAuto, kOutputStereo, kOutputSurround or kOutputMono
    bool mp_music_enabled = true;      // TDM lobby/combat/result music (never touches campaign solo/co-op)
    uint32_t mp_music_volume = 25;     // 0..100 percent
    bool mp_combat_music = true;       // full tracks during active TDM combat
    bool mp_sounds_enabled = true;     // TDM announcer, kill/headshot cues, and faction radio callouts
    std::string language = "int";  // one of kLanguages
    bool smaa = false;  // over the finished frame, HUD included; combines with msaa
    bool pause_on_focus_loss = false;  // the game and its sound stop while the window is in the background
    uint32_t host_port = 1508;       // TDM: the UDP port a hosted room listens on - the one players connect to
    uint32_t discovery_port = 1510;  // TDM: the LAN beacon/query port; must differ from host_port, or Windows's
                                      // looser SO_REUSEADDR lets both sockets receive the same datagram, causing
                                      // duplicate join processing (seen as repeated "Client N joined" log lines)
    std::string player_name;  // multiplayer: the name others see, kept from the last join
    std::string last_server;  // multiplayer: "ip:port" of the last server joined by address
    // The campaign co-op (src/game/seamless, the black-seamless-coop mod).
    uint32_t sprint_speed = 140;  // percent of running, while the sprint key is held, in the co-op
    uint32_t coop = 0;  // 0 off, 1 host, 2 join the host at join_ip; --coop host|join for one copy
    uint32_t coop_port = 45410;  // UDP, the host's (the native build; the browser uses the relay)
    std::string coop_nickname = "Player";
    std::map<std::string, std::string> keys;  // action id to key names, absent is the default
};
Options& Opt();
// the language setting as this run started, the language the game boots in
const std::string& BootLanguage();
bool HasLanguages();  // language.cpp
inline std::atomic<float> g_fps{0};  // from the host, for the game's own counter
inline std::atomic<bool> g_hdr_display{false};  // the window's display has Windows HDR on, from the renderer
inline std::atomic<bool> g_scope_zoomed{false};  // game thread: the local player's aim zoom is past 1 (a scope)
inline std::atomic<bool> g_hide_hud{false};  // the toggle HUD key: the gameplay HUD is not drawn
inline std::atomic<bool> g_focus_paused{false};  // the game thread waits for the window's focus
inline std::atomic<uint32_t> g_focus_pauses{0};  // focus pauses ended so far
void WaitWhileUnfocused();  // focus_pause.cpp: game thread, before the present

}  // namespace game
