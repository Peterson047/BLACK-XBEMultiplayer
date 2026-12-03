#pragma once

#include <cstdint>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <vector>
#include "net/coop_protocol.h"
#include "net/network.h"
#include "xdk/hle.h"
#include "net/tdm/discovery.h"
#include "common/options.h"

namespace game {

// Represents a 3D coordinate in game space
struct Vec3 {
    float x, y, z;
    Vec3() : x(0), y(0), z(0) {}
    Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}

    Vec3 operator-(const Vec3& o) const { return Vec3(x - o.x, y - o.y, z - o.z); }
};

// The name of a phase of the co-op session, for the panel and the window.
const char* CoopPhaseName(net::coop::Phase phase);
void RequestReturnToFrontEnd();

class MultiplayerManager {
public:
    static MultiplayerManager& Get();

    void Init();
#ifdef BLACK_WEB_MULTIPLAYER
    void SetWebPreferences(const char* address,const char* name);
    struct WebServerInfo {
        bool probed = false;
        bool online = false;
        std::string name;
        std::string map;
        uint8_t players = 0;
        uint8_t max_players = 0;
        uint32_t ping_ms = 0;
        uint8_t flags = 0;
    };
    void SetWebServerInfo(bool online, const char* name, const char* map,
                          uint8_t players, uint8_t max_players, uint32_t ping_ms, uint8_t flags);
    WebServerInfo GetWebServerInfo() const;
#endif
    void Update(float dt);
    void RequestDirectMapLaunch();
    void RejectSessionMap();
    // Joins a TDM host or dedicated server by IP over the UDP transport: the
    // "Connect by IP" button and the TDM tab. The level loads when the host
    // names the mission; a host that never answers is given up on after
    // kJoinTimeout seconds instead of leaving the guest in an empty level.
    // The name and the address are kept in the settings for the next run.
    bool ConnectDirect(const std::string& ip, uint16_t port, const std::string& name = {},
                       const std::string& password = {});
    const char* PlayerName() const { return name_buffer_; }
    // The state of the last ConnectDirect, for the menus ("" when idle).
    std::string DirectJoinStatus() const;
    bool HasDirectMapLaunchRequest() const;
    bool ConsumeDirectMapLaunchRequest();
    void RefreshServerList();
    void PollDiscovery();
    void DrawImGuiMenu();
    void DrawImGuiHUD();
    void DrawSpawnRecorderHUD();
    void DrawInGameChat();
    bool IsChatOpen() const { return chat_open_; }
    bool IsChatTeamOnly() const { return chat_team_only_; }
    void OpenChat(bool team_only = false);
    void CloseChat();
    // A place of the world on the screen of the game: the tag of the
    // partner and the bar of its life are drawn with it.
    bool WorldToScreen(const Vec3& world_pos, float& screen_x, float& screen_y, float& dist) const;
    // The co-op panel: the partner, the mission and the state of the two
    // copies of the world.
    void DrawMultiplayerHUD(void* draw_list);
    // Scoreboard overlay for Team Deathmatch, Deathmatch and Co-op
    void DrawScoreboard();
    // The tag of the partner: the name above its head and the bar of its
    // life, drawn where the partner is.
    void DrawPartnerTag(void* draw);
    void DrawPvpHitVolumes(void* draw);
    void DrawAdminDebug();
    void DrawHostAdminControls();
    void ApplyHostMatchSettings();
    // The engine's own shot: the partner has to know that there was one.
    void NotifyLocalShot(const Vec3& origin, const Vec3& direction, uint32_t weapon);
    // Capture the game's already-combined local pad and the mouse-look delta.
    // The input/poll and engine threads only write this mailbox; Update drains
    // it on the network thread and never calls engine code from the socket path.
    void CaptureLocalPad(int16_t move_x, int16_t move_y, uint16_t held_buttons);
    void CaptureLocalLook(float dx, float dy);

    bool IsInGame() const;
    // The flags of the local player: firing, aiming, crouching and moving.
    // The pose that the host publishes for itself carries them, so that the
    // body of the partner on the guest is not always standing still.
    uint32_t LocalFlags() const { return local_flags_.load(std::memory_order_acquire); }

    // Admin debug toggle for enemy health tag in PvP (default false)
    bool AdminAlwaysShowEnemyTag() const { return admin_always_show_enemy_tag_.load(std::memory_order_relaxed); }
    void SetAdminAlwaysShowEnemyTag(bool v) { admin_always_show_enemy_tag_.store(v, std::memory_order_relaxed); }
    bool IsEnemySpotted() const { return enemy_spotted_timer_ > 0.0f; }

private:
    // The P2P host/join panel, extracted so DrawImGuiMenu() can show it as one tab
    // alongside "Connect to Server" instead of either screen replacing the other.
    void DrawLegacyPanel();
    std::atomic<bool> admin_always_show_enemy_tag_{false};
    // UI-thread owned; engine shots arrive through shoot_pending_.
    float enemy_spotted_timer_ = 0.0f;
    float enemy_aim_dwell_time_ = 0.0f;
    float firing_suppress_timer_ = 0.0f;
    // The eye and the look of the local player, for WorldToScreen.
    mutable std::mutex view_mutex_;
    Vec3 view_eye_;
    Vec3 view_forward_;
    bool have_view_ = false;
    // The life of the local player, as the transport carries it.
    float local_health_ = 100.0f;
    // How long the last shot still counts as a shot.
    float shot_flash_timer_ = 0.0f;
    float state_send_timer_ = 0.0f;
    // The flags of the local player, for the pose that the host publishes.
    std::atomic<uint32_t> local_flags_{0};
    float coop_input_send_timer_ = 0.0f;
    // The engine fires on its own thread. The flag is the news, and the tick
    // that draws is what tells the partner.
    std::atomic<bool> shoot_pending_{false};
    std::atomic<bool> direct_map_launch_requested_{false};
    std::mutex input_mutex_;
    int16_t local_move_x_ = 0;
    int16_t local_move_y_ = 0;
    uint16_t local_input_buttons_ = 0;
    int32_t pending_look_x_ = 0;
    int32_t pending_look_y_ = 0;
    uint16_t last_sent_input_buttons_ = 0;
    uint32_t next_input_seq_ = 0;
    uint32_t input_epoch_ = 0;
    // The chat of the multiplayer panel and HUD
    char chat_buffer_[128] = "";
    char ingame_chat_buffer_[128] = "";
    bool chat_open_ = false;
    bool chat_team_only_ = false;
    bool chat_focus_requested_ = false;
    int coop_role_ = 0;
#ifdef BLACK_WEB_MULTIPLAYER
    char ip_buffer_[512] = "ws://127.0.0.1:8765/black";
#else
    char ip_buffer_[64] = "127.0.0.1";
#endif
    int port_ = net::kDefaultPort;
    char name_buffer_[32] = "Player";
    char password_buffer_[32] = "";
    char host_name_buffer_[64] = "BLACK TDM Server";
    int host_port_ = int(Opt().host_port);
    int host_starting_grenades_ = 1;
    int host_frag_limit_ = 50;
    int host_time_limit_min_ = 10;
    bool was_in_game_ = false;
    float discovery_refresh_timer_ = 0.0f;
    static constexpr float kJoinTimeout = 8.0f;
    bool direct_join_pending_ = false;
    float direct_join_wait_ = 0.0f;
    std::string direct_join_error_;
    int selected_server_index_ = -1;

    struct DiscoveredServer {
        net::tdm::discovery::Endpoint endpoint;
        net::tdm::discovery::Metadata metadata;
        uint32_t ping_ms = 0;
        bool expired = false;
        std::chrono::steady_clock::time_point last_seen{};
    };
    std::unique_ptr<net::tdm::discovery::Browser> browser_;
    std::vector<DiscoveredServer> discovered_servers_;
#ifdef BLACK_WEB_MULTIPLAYER
    mutable std::mutex web_server_mutex_;
    WebServerInfo web_server_info_;
#endif
};

} // namespace game
