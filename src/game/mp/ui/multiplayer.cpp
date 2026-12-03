#include "tdm_menu.h"
#include "tdm_runtime.h"
#include "tdm_client_runtime.h"
#include "mp_match_pure.h"
#include "mp_jump.h"
#include "mp_match.h"
#include "mp_killmark.h"
#include "mp_adapter.h"
#include "mp_puppet.h"
#include "mp_puppet_stance_pure.h"
#include "coop_mission.h"
#include "mp_world.h"
#include "mp_weapon.h"
#include "multiplayer.h"
#include "mp_support_banner.h"
#include "common/host.h"
#include "mp_mode_manager.h"
#include "mp_map_registry.h"
#include "net/tdm/map_catalog.h"
#include "game/mp/audio/mp_voice_manager.h"
#include "game/mp/audio/mp_footsteps.h"
#include "tdm_native_session.h"
#include "layout.h"
#include "app/app.h"
#include "game/mp/server/mp_server.h"
#include "common/menu.h"
#include "common/translations.h"
#include "common/ui_fonts.h"
#include "common/ui_theme.h"
#ifdef BLACK_WEB_MULTIPLAYER
#include <emscripten.h>
#endif
#include "common/mouse_keyboard.h"
#include "common/aspect.h"
#include "game/seamless/coop.h"
#include "game/seamless/coop_life.h"
#include "core/log.h"
#include "xdk/hle.h"

#include <imgui.h>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <cstdlib>
#include <cstdio>
#include <chrono>
#include "common/dev_hooks.h"

using namespace kernel;
using namespace layout;

namespace coop {
void RequestStop();
}

namespace game {

namespace {

constexpr uint32_t kPlayerForward = 0xF0;
constexpr uint32_t kPlayerEye = 0x100;
constexpr uint32_t kPlayerWeapon = 0x29C;
constexpr uint32_t kPlayerZoom = 0x2A4;
constexpr float kLookWireScale = 64.0f;  // fixed-point mouse delta, 1/64 game-scaled count per wire unit

std::mutex s_teardown_mutex;
std::atomic<bool> s_teardown_requested{false};
std::atomic<bool> s_ui_reset_pending{false};
Vec3 s_last_local_body{};
bool s_have_last_local_body = false;
uint32_t s_last_sent_weapon_id = 0;
net::NetMode s_last_sent_mode = net::NetMode::Offline;
uint32_t s_last_sent_epoch = 0;

}  // namespace

std::atomic<bool> s_return_to_frontend_requested{false};
std::atomic<uint64_t> s_last_direct_launch_ms{0};

void RequestReturnToFrontEnd() {
    s_return_to_frontend_requested.store(true, std::memory_order_release);
}

void RequestTeardownMultiplayerSession() {
    s_teardown_requested.store(true, std::memory_order_release);
}

void TeardownMultiplayerSession() {
    std::lock_guard<std::mutex> teardown_lock(s_teardown_mutex);
    s_teardown_requested.store(false, std::memory_order_release);
    s_last_direct_launch_ms.store(0, std::memory_order_release);
    const bool was_tdm = coop::pvp::Enabled() || net::NetworkManager::Get().GetMode() != net::NetMode::Offline;
    if (was_tdm) ::coop::MarkWorldFromTdm();
    mp::server::Stop();
    auto& net = net::NetworkManager::Get();
    if (net.GetMode() != net::NetMode::Offline || net.IsConnected()) {
        net.Disconnect();
    }
    coop::Adapter::Get().Disable();
    coop::pvp::Reset();
    game::mp::audio::VoiceManager::Get().Shutdown();
    s_ui_reset_pending.store(true, std::memory_order_release);
    MultiplayerManager::Get().ConsumeDirectMapLaunchRequest();
}

namespace {

// A chat line of the server itself (MOTD, joins and leaves, say), not of a player.
bool IsServerLine(const net::ChatMessage& msg) {
    return msg.sender_id == 0 && (net::NetworkManager::Get().HostIsDedicated() || msg.sender_name == "Server");
}

bool TraceCoopInput() {
    static const bool enabled = [] {
        const char* value = std::getenv("BLACK_COOP_TRACE_INPUT");
        return value && value[0] == '1' && value[1] == '\0';
    }();
    return enabled;
}

static uint32_t Player() {
    uint32_t w = R32(kWorld);
    return w ? w + kWorldPlayer : 0;
}

} // namespace

const char* CoopPhaseName(net::coop::Phase phase) {
    switch (phase) {
        case net::coop::Phase::Idle: return "Idle";
        case net::coop::Phase::Lobby: return "Lobby";
        case net::coop::Phase::Loading: return "Loading";
        case net::coop::Phase::InMission: return "In mission";
        case net::coop::Phase::Ended: return "Ended";
    }
    return "Idle";
}

MultiplayerManager& MultiplayerManager::Get() {
    static MultiplayerManager instance;
    return instance;
}

void MultiplayerManager::Init() {
    direct_map_launch_requested_.store(false, std::memory_order_release);
    host_starting_grenades_ = static_cast<int>(mp::ActiveMode()->GetStartingGrenades());
    host_frag_limit_ = static_cast<int>(mp::ActiveMode()->GetFragLimit());
    host_time_limit_min_ = std::max(1, static_cast<int>(mp::ActiveMode()->GetDurationMs() / 60000));
    // --name sets the transport's name before the menu exists: the menu's field
    // starts from it, so joining again from the menu keeps the player's name.
    // Without --name, the name of the last join (black.toml).
    const std::string& launch_name = net::NetworkManager::Get().GetLocalPlayerName();
    const bool launch_named = !launch_name.empty() && launch_name != "Player";
    if (launch_named) std::snprintf(name_buffer_, sizeof(name_buffer_), "%s", launch_name.c_str());
    else if (!Opt().player_name.empty()) {
        std::snprintf(name_buffer_, sizeof(name_buffer_), "%s", Opt().player_name.c_str());
        net::NetworkManager::Get().SetLocalPlayerName(name_buffer_);
    }
    if (const auto colon = Opt().last_server.rfind(':'); colon != std::string::npos && colon > 0) {
        std::snprintf(ip_buffer_, sizeof(ip_buffer_), "%s", Opt().last_server.substr(0, colon).c_str());
        port_ = std::clamp(std::atoi(Opt().last_server.c_str() + colon + 1), 1024, 65535);
    }
    LOGI("MultiplayerManager: transport and server browser ready");
    RefreshServerList();
}

#ifdef BLACK_WEB_MULTIPLAYER
void MultiplayerManager::SetWebPreferences(const char* address,const char* name) {
    if(net::NetworkManager::Get().GetMode()!=net::NetMode::Offline)return;
    if(address&&*address)std::snprintf(ip_buffer_,sizeof(ip_buffer_),"%s",address);
    if(name&&*name)std::snprintf(name_buffer_,sizeof(name_buffer_),"%s",name);
    net::NetworkManager::Get().SetLocalPlayerName(name_buffer_);
    Opt().player_name=name_buffer_;
    Opt().last_server=std::string(ip_buffer_)+":"+std::to_string(port_);
}
void MultiplayerManager::SetWebServerInfo(bool online, const char* name, const char* map,
                                          uint8_t players, uint8_t max_players, uint32_t ping_ms, uint8_t flags) {
    std::lock_guard<std::mutex> lock(web_server_mutex_);
    web_server_info_.probed = true;
    web_server_info_.online = online;
    web_server_info_.name = name ? name : "";
    web_server_info_.map = map ? map : "";
    web_server_info_.players = players;
    web_server_info_.max_players = max_players;
    web_server_info_.ping_ms = ping_ms;
    web_server_info_.flags = flags;
}
MultiplayerManager::WebServerInfo MultiplayerManager::GetWebServerInfo() const {
    std::lock_guard<std::mutex> lock(web_server_mutex_);
    return web_server_info_;
}
#endif

void MultiplayerManager::ApplyHostMatchSettings() {
    host_starting_grenades_ = std::clamp(host_starting_grenades_, 0, 9);
    host_frag_limit_ = std::clamp(host_frag_limit_, 1, 1000);
    host_time_limit_min_ = std::clamp(host_time_limit_min_, 1, 120);

    mp::ActiveMode()->SetStartingGrenades(static_cast<uint32_t>(host_starting_grenades_));
    mp::ActiveMode()->SetFragLimit(static_cast<uint32_t>(host_frag_limit_));
    mp::ActiveMode()->SetTimeLimitSec(static_cast<uint32_t>(host_time_limit_min_ * 60));

    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%d", host_starting_grenades_);
    host::SetEnv("BLACK_PVP_GRENADES", buf);
    std::snprintf(buf, sizeof(buf), "%d", host_frag_limit_);
    host::SetEnv("BLACK_PVP_FRAG_LIMIT", buf);
    std::snprintf(buf, sizeof(buf), "%d", host_time_limit_min_ * 60);
    host::SetEnv("BLACK_PVP_TIME_LIMIT", buf);
}

void MultiplayerManager::DrawHostAdminControls() {
    auto& network = net::NetworkManager::Get();
    if (network.GetMode() != net::NetMode::Host) {
        ImGui::TextDisabled("Host administration requires active hosting session.");
        return;
    }

    ImGui::TextColored(ImVec4(0.86f, 0.69f, 0.34f, 1.0f), "HOST EXECUTIVE ADMIN CONTROLS");
    ImGui::TextDisabled("Real-time match authority & session administration (Port %u)", network.GetPort());
    ImGui::Spacing();

    // 1. Quick Match Action Buttons
    if (ImGui::Button("Reset Match Now", ImVec2(160, 28))) {
        coop::pvp::RequestHostResetMatch();
        network.LogEvent("Host initiated immediate match reset");
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Immediately reset frags, clock and respawn all players at base");
    }
    ImGui::SameLine();
    if (ImGui::Button("Restart Server", ImVec2(150, 28))) {
        network.RestartServer();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Disconnect all clients, reinitialize network slots and restart server");
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // 2. Real-Time Match Rules Sliders
    ImGui::TextColored(ImVec4(0.80f, 0.85f, 0.90f, 1.0f), "LIVE MATCH SETTINGS (REAL-TIME)");
    bool settings_changed = false;

    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::SliderInt("Frag Limit##admin_frags", &host_frag_limit_, 10, 100)) {
        settings_changed = true;
    }

    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::SliderInt("Time Limit (min)##admin_time", &host_time_limit_min_, 5, 30)) {
        settings_changed = true;
    }

    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::SliderInt("Starting Grenades##admin_grenades", &host_starting_grenades_, 0, 9)) {
        settings_changed = true;
    }

    if (settings_changed) {
        ApplyHostMatchSettings();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // 3. Connected Players List with Kick
    ImGui::TextColored(ImVec4(0.80f, 0.85f, 0.90f, 1.0f), "CONNECTED PLAYERS & MODERATION");
    const auto players = network.GetPlayers();
    auto* active_mode = game::mp::ActiveMode();

    if (ImGui::BeginTable("##admin_players_table", 5,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, 35.0f);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Team", ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableSetupColumn("Ping", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 75.0f);
        ImGui::TableHeadersRow();

        // Host Row (P0) - skipped for a dedicated host, which isn't a player
        if (!network.IsDedicated()) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("0");
            ImGui::TableNextColumn();
            ImGui::TextColored(ImVec4(1.0f, 0.90f, 0.40f, 1.0f), "%s (Host)", network.GetLocalPlayerName().c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(ImVec4(0.40f, 0.75f, 1.0f, 1.0f), "%s", active_mode ? active_mode->GetTeamName(0) : "Black Ops");
            ImGui::TableNextColumn();
            ImGui::TextDisabled("0 ms");
            ImGui::TableNextColumn();
            ImGui::TextDisabled("Host");
        }

        // Remote Players
        for (const auto& pl : players) {
            if (pl.id == 0 || !pl.active) continue;
            ImGui::PushID(static_cast<int>(pl.id));
            ImGui::TableNextRow();

            ImGui::TableNextColumn();
            ImGui::Text("%u", pl.id);

            ImGui::TableNextColumn();
            ImGui::Text("%s", pl.name.c_str());

            ImGui::TableNextColumn();
            const uint8_t team = active_mode ? active_mode->GetTeam(pl.id) : (pl.id % 2);
            const ImVec4 team_col = (team == 0) ? ImVec4(0.40f, 0.75f, 1.0f, 1.0f) : ImVec4(1.0f, 0.42f, 0.35f, 1.0f);
            ImGui::TextColored(team_col, "%s", active_mode ? active_mode->GetTeamName(team) : (team == 0 ? "Black Ops" : "Seventh Wave"));

            ImGui::TableNextColumn();
            ImGui::Text("%.0f ms", pl.ping_ms);

            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.15f, 0.15f, 0.85f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.85f, 0.20f, 0.20f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.50f, 0.10f, 0.10f, 1.0f));
            if (ImGui::Button("Kick", ImVec2(60, 20))) {
                network.KickPlayer(pl.id);
            }
            ImGui::PopStyleColor(3);

            ImGui::PopID();
        }

        ImGui::EndTable();
    }
}

void MultiplayerManager::RefreshServerList() {
#ifdef BLACK_WEB_MULTIPLAYER
    return; // Browser clients use an explicit gateway; LAN UDP discovery is unavailable.
#endif

    if (!browser_) {
        std::string err;
        browser_ = std::make_unique<net::tdm::discovery::Browser>();
        if (!browser_->Start(err)) {
            LOGW("MultiplayerManager: Failed to start LAN discovery browser: %s", err.c_str());
            browser_.reset();
            return;
        }
        LOGI("MultiplayerManager: LAN discovery browser started");
    }
    const uint16_t discovery_port = uint16_t(Opt().discovery_port);
    browser_->Query(net::tdm::discovery::Endpoint{"255.255.255.255", discovery_port}, true);
    browser_->Query(net::tdm::discovery::Endpoint{"127.0.0.1", discovery_port}, false);
    browser_->Query(net::tdm::discovery::Endpoint{"127.0.0.1", 15161}, false);
    browser_->Query(net::tdm::discovery::Endpoint{"255.255.255.255", 15161}, true);
}

void MultiplayerManager::PollDiscovery() {
#ifdef BLACK_WEB_MULTIPLAYER
    return; // Browser clients use an explicit gateway; LAN UDP discovery is unavailable.
#endif

    if (!browser_) return;
    const auto now = std::chrono::steady_clock::now();
    while (auto opt = browser_->Poll()) {
        const auto& res = *opt;
        if (res.expired) {
            std::erase_if(discovered_servers_, [&](const DiscoveredServer& s) {
                return s.endpoint.address == res.endpoint.address && s.endpoint.port == res.endpoint.port;
            });
            continue;
        }
        bool found = false;
        for (auto& s : discovered_servers_) {
            if (s.endpoint.address == res.endpoint.address && s.endpoint.port == res.endpoint.port) {
                s.metadata = res.metadata;
                s.ping_ms = res.ping_ms;
                s.expired = false;
                s.last_seen = now;
                found = true;
                break;
            }
        }
        if (!found) {
            DiscoveredServer ds;
            ds.endpoint = res.endpoint;
            ds.metadata = res.metadata;
            ds.ping_ms = res.ping_ms;
            ds.expired = false;
            ds.last_seen = now;
            discovered_servers_.push_back(std::move(ds));
            LOGI("MultiplayerManager: Discovered server '%s' at %s:%u (players: %u/%u)",
                 res.metadata.name.c_str(), res.endpoint.address.c_str(), res.endpoint.port,
                 res.metadata.players, res.metadata.capacity);
        }
    }
    // Prune stale servers older than 8 seconds
    std::erase_if(discovered_servers_, [&](const DiscoveredServer& s) {
        return std::chrono::duration_cast<std::chrono::seconds>(now - s.last_seen).count() > 8;
    });
}

bool MultiplayerManager::ConnectDirect(const std::string& ip, uint16_t port, const std::string& name,
                                       const std::string& password) {
    auto& net = net::NetworkManager::Get();
    if (net.GetMode() != net::NetMode::Offline) return false;
    if (!name.empty()) std::snprintf(name_buffer_, sizeof(name_buffer_), "%s", name.c_str());
    s_have_last_local_body = false;
    s_last_sent_weapon_id = 0;
    s_last_sent_mode = net::NetMode::Offline;
    s_last_sent_epoch = 0;
    s_return_to_frontend_requested.store(false, std::memory_order_release);
    s_last_direct_launch_ms.store(0, std::memory_order_release);
    ::coop::RequestStop();
    coop::Adapter::Get().Enable(net::coop::GameMode::Tdm);
    net.SetLocalPlayerName(name_buffer_);
    direct_join_error_.clear();
    if (!net.ConnectTo(ip, port, password.empty() ? std::string(password_buffer_) : password)) {
        TeardownMultiplayerSession();
        direct_join_error_ = "Invalid address: " + ip;
        return false;
    }
    Opt().player_name = name_buffer_;
    Opt().last_server = ip + ":" + std::to_string(port);
    app::Save();
    // No direct launch here: the guest loads the level when the host names
    // the mission (coop: mission named), as a --connect join does.
    direct_join_pending_ = true;
    direct_join_wait_ = 0.0f;
    return true;
}

std::string MultiplayerManager::DirectJoinStatus() const {
    if (!direct_join_error_.empty()) return direct_join_error_;
    if (direct_join_pending_) return "Waiting for " + net::NetworkManager::Get().GetServerAddress() + "...";
    return {};
}

void MultiplayerManager::RequestDirectMapLaunch() {
    bool already_requested = direct_map_launch_requested_.exchange(true, std::memory_order_acq_rel);
    if (!already_requested) {
        LOGI("MultiplayerManager: Queued direct map launch");
    }
}

void MultiplayerManager::RejectSessionMap() {
    TeardownMultiplayerSession();
    direct_join_pending_ = false;
    direct_join_error_ = "Unsupported server map. Update the client before joining this server.";
}

bool MultiplayerManager::ConsumeDirectMapLaunchRequest() {
    return direct_map_launch_requested_.exchange(false, std::memory_order_acq_rel);
}

bool MultiplayerManager::HasDirectMapLaunchRequest() const {
    return direct_map_launch_requested_.load(std::memory_order_acquire);
}

bool MultiplayerManager::IsInGame() const {
    uint32_t game_obj = R32(kGame);
    uint32_t world = R32(kWorld);
    if (!game_obj || !world) return false;
    uint32_t state = R32(game_obj + kGameState);
    if (!state || state == game_obj + kFrontEnd) return false;
    if (R32(game_obj + 0x21084) != 0) return false;
    if (coop::Adapter::Get().IsEnabled() &&
        (coop::Adapter::Get().IsReloading() || !coop::Adapter::Get().LevelLoaded())) {
        return false;
    }
    return coop::pvp::Enabled() || R32(world + layout::coop::kObjectiveCount) > 0;
}

// The engine's own shot: the magazine went down. The partner is told from
// the tick that draws, so the socket is not touched from the engine's thread.
void MultiplayerManager::NotifyLocalShot(const Vec3&, const Vec3&, uint32_t) {
    if (app::MenuOpen()) return;
    shoot_pending_.store(true, std::memory_order_relaxed);
}

void MultiplayerManager::CaptureLocalPad(int16_t move_x, int16_t move_y, uint16_t held_buttons) {
    if (chat_open_) {
        move_x = 0;
        move_y = 0;
        held_buttons = 0;
    }
    std::lock_guard<std::mutex> lock(input_mutex_);
    local_move_x_ = move_x;
    local_move_y_ = move_y;
    local_input_buttons_ = held_buttons;
}

void MultiplayerManager::CaptureLocalLook(float dx, float dy) {
    if (chat_open_) return;
    if (!std::isfinite(dx) || !std::isfinite(dy)) return;
    const double scaled_x = std::clamp(static_cast<double>(dx) * kLookWireScale, -32767.0, 32767.0);
    const double scaled_y = std::clamp(static_cast<double>(dy) * kLookWireScale, -32767.0, 32767.0);
    const int32_t wire_x = static_cast<int32_t>(std::lround(scaled_x));
    const int32_t wire_y = static_cast<int32_t>(std::lround(scaled_y));
    std::lock_guard<std::mutex> lock(input_mutex_);
    pending_look_x_ = std::clamp(pending_look_x_ + wire_x, -32767, 32767);
    pending_look_y_ = std::clamp(pending_look_y_ + wire_y, -32767, 32767);
}

void MultiplayerManager::Update(float dt) {
    if (s_teardown_requested.exchange(false, std::memory_order_acq_rel)) {
        TeardownMultiplayerSession();
    }
    if (s_ui_reset_pending.exchange(false, std::memory_order_acq_rel)) {
        was_in_game_ = false;
        direct_join_pending_ = false;
        direct_join_wait_ = 0.0f;
        state_send_timer_ = 0.0f;
        shoot_pending_.store(false, std::memory_order_relaxed);
        chat_open_ = false;
        {
            std::lock_guard<std::mutex> lock(input_mutex_);
            local_move_x_ = 0;
            local_move_y_ = 0;
            local_input_buttons_ = 0;
            pending_look_x_ = 0;
            pending_look_y_ = 0;
        }
        local_health_ = 100.0f;
        shot_flash_timer_ = 0.0f;
        enemy_spotted_timer_ = 0.0f;
        firing_suppress_timer_ = 0.0f;
        s_have_last_local_body = false;
        s_last_local_body = {};
        s_last_sent_weapon_id = 0;
        s_last_sent_mode = net::NetMode::Offline;
        s_last_sent_epoch = 0;
    }
    auto& network = net::NetworkManager::Get();
    network.Update(dt);
    mp::server::Tick();
    if (direct_join_pending_) {
        if (network.GetMode() != net::NetMode::Client) {
            direct_join_pending_ = false;
            const auto reject = network.GetJoinReject();
            TeardownMultiplayerSession();
            if (reject != net::JoinReject::None) {
                // the server answered, and said no: say why instead of the generic timeout
                direct_join_error_ = net::NetworkManager::JoinRejectText(reject);
            }
        } else if (network.IsConnected()) {
            direct_join_pending_ = false;
        } else if ((direct_join_wait_ += dt) >= kJoinTimeout) {
            const std::string address = network.GetServerAddress() + ":" + std::to_string(network.GetPort());
            LOGW("MultiplayerManager: no answer from %s in %.0f s, giving up", address.c_str(), kJoinTimeout);
            TeardownMultiplayerSession();
            direct_join_pending_ = false;
            direct_join_error_ = "No answer from " + address + ". Check the address and that the server is running.";
        }
    }
    shot_flash_timer_ = std::max(0.0f, shot_flash_timer_ - dt);
    enemy_spotted_timer_ = std::max(0.0f, enemy_spotted_timer_ - dt);
    firing_suppress_timer_ = std::max(0.0f, firing_suppress_timer_ - dt);
    if (coop::pvp::Enabled()) {
        coop::pvp::UpdateKillFeed(dt);
    }
    game::mp::match::UpdateSpawnRecorder(dt);

    for (const auto& player : network.GetPlayers()) {
        if (player.id == network.GetLocalPlayerId()) {
            local_health_ = player.state.health;
        }
    }

    PollDiscovery();
    discovery_refresh_timer_ += dt;
    if (discovery_refresh_timer_ >= 3.0f) {
        discovery_refresh_timer_ = 0.0f;
        RefreshServerList();
    }

    auto& coop_session = coop::Adapter::Get().Session();
    const net::coop::Phase coop_phase = coop_session.GetPhase();

    const bool in_game = IsInGame();
    if (was_in_game_ && !in_game) {
        // A guest that joins a round in progress while the game is still
        // booting passes through states that look like "in game"; leaving
        // then would load the level with multiplayer off (campaign soldiers
        // spawn unblocked). Only a player whose level was loaded leaves,
        // and never during a map-rotation reload.
        if (!coop::Adapter::Get().IsReloading() &&
            (coop::Adapter::Get().InLevel() || coop_phase == net::coop::Phase::Ended)) {
            LOGI("MultiplayerManager: Detected transition from in-game to menu");
            if (network.IsConnected() || network.GetMode() == net::NetMode::Host) {
                LOGI("MultiplayerManager: Leaving session and resetting connection");
                TeardownMultiplayerSession();
                direct_join_error_.clear();
            }
        }
    }
    was_in_game_ = in_game;

    if (!in_game) return;
    if (!network.IsConnected()) return;
    if (network.GetMode() == net::NetMode::Client && coop_phase == net::coop::Phase::InMission) {
        const uint32_t epoch = coop_session.GetStartEpoch();
        int16_t move_x = 0;
        int16_t move_y = 0;
        uint16_t held = 0;
        int32_t look_x = 0;
        int32_t look_y = 0;
        coop_input_send_timer_ += dt;
        const bool send_due = coop_input_send_timer_ >= 0.033f;
        // subtract, not reset: a reset lost the remainder each time and sent at 20-29 Hz depending on fps
        if (send_due) coop_input_send_timer_ = std::min(coop_input_send_timer_ - 0.033f, 0.033f);
        {
            std::lock_guard<std::mutex> lock(input_mutex_);
            if (input_epoch_ != epoch) {
                input_epoch_ = epoch;
                next_input_seq_ = 0;
                last_sent_input_buttons_ = 0;
            }
            move_x = local_move_x_;
            move_y = local_move_y_;
            held = local_input_buttons_;
            if (send_due) {
                look_x = pending_look_x_;
                look_y = pending_look_y_;
                pending_look_x_ = 0;
                pending_look_y_ = 0;
            }
        }
        if (send_due) {
            net::coop::PlayerInput input{};
            input.state.session_id = coop_session.GetRoom().state.session_id;
            input.state.start_epoch = epoch;
            input.state.input_seq = ++next_input_seq_;
            if (input.state.input_seq == 0) input.state.input_seq = ++next_input_seq_;
            input.state.client_tick = R32(layout::coop::kFrameCount);
            input.state.move_x = move_x;
            input.state.move_y = move_y;
            input.state.look_x = static_cast<int16_t>(look_x);
            input.state.look_y = static_cast<int16_t>(look_y);
            input.state.held_buttons = held;
            input.state.pressed_buttons = held & static_cast<uint16_t>(~last_sent_input_buttons_);
            if (coop_session.SendPlayerInput(input)) {
                last_sent_input_buttons_ = held;
                if (TraceCoopInput() && input.state.input_seq % 30 == 1) {
                    LOGI("coop: input_send epoch=%u input_seq=%u tick=%u move=%d,%d look=%d,%d held=0x%X pressed=0x%X",
                         epoch, input.state.input_seq, input.state.client_tick, input.state.move_x, input.state.move_y,
                         input.state.look_x, input.state.look_y, input.state.held_buttons, input.state.pressed_buttons);
                }
            } else {
                std::lock_guard<std::mutex> lock(input_mutex_);
                pending_look_x_ = std::clamp(pending_look_x_ + look_x, -32767, 32767);
                pending_look_y_ = std::clamp(pending_look_y_ + look_y, -32767, 32767);
            }
        }
    } else {
        coop_input_send_timer_ = 0.0f;
        std::lock_guard<std::mutex> lock(input_mutex_);
        pending_look_x_ = pending_look_y_ = 0;
        last_sent_input_buttons_ = 0;
        if (coop_phase != net::coop::Phase::InMission) input_epoch_ = 0;
    }

    uint32_t p = Player();
    if (!p) return;

    Vec3 eye(
        G<float>(p + kPlayerEye),
        G<float>(p + kPlayerEye + 4),
        G<float>(p + kPlayerEye + 8)
    );

    Vec3 forward(
        G<float>(p + kPlayerForward),
        G<float>(p + kPlayerForward + 4),
        G<float>(p + kPlayerForward + 8)
    );
    // The camera of the local player, for the tag of the partner: the
    // view transform the title leaves in the D3D state is not the camera
    // (the world goes through vertex shaders), so the tag builds its own
    // view out of the eye and the look.
    {
        std::lock_guard<std::mutex> lock(view_mutex_);
        view_eye_ = eye;
        view_forward_ = forward;
        have_view_ = true;
    }

    uint32_t weapon = R32(p + kPlayerWeapon);
    uint32_t weapon_wire_id = coop::WeaponWireId(weapon);
    // Presentation fixture: exercise catalogue changes over the real state
    // transport without changing the protagonist's inventory or damage.
    // Unset in normal sessions. Both IDs must exist in this level's catalogue.
    static uint32_t fixture_ids[2] = {};
    static const bool fixture = [] {
        const char* value = dev::Env("BLACK_COOP_TEST_WEAPON_IDS");
        return value && std::sscanf(value, "%u,%u", &fixture_ids[0], &fixture_ids[1]) == 2;
    }();
    if (fixture && coop::WeaponEntryFromWire(fixture_ids[0]) && coop::WeaponEntryFromWire(fixture_ids[1])) {
        static const auto started = std::chrono::steady_clock::now();
        const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - started).count();
        weapon_wire_id = fixture_ids[(seconds / 6) % 2];
    }
    // BLACK_COOP_TEST_AIM=1: the partner is told this player aims (the
    // body's state 13), as if the zoom were on.
    static const bool test_aim = [] { const char* v = dev::Env("BLACK_COOP_TEST_AIM"); return v && v[0] == '1'; }();
    bool aiming = test_aim || (G<float>(p + kPlayerZoom) > 1.05f);
    // Reloading: the weapon's state (`weapon+0xD8`, the machine in
    // sub_001EEFD0): sub_001BB340 starts a reload with 4 (the magazine) or 5
    // (a round at a time, the shotgun; 6 between rounds), the animation's
    // event fills the magazine and sets 8 (sub_001E8830), and 8 goes to 0.
    // BLACK_COOP_TEST_RELOAD=1: the partner is told this player reloads, for
    // 2 s out of every 6.
    static const bool test_reload = [] { const char* v = dev::Env("BLACK_COOP_TEST_RELOAD"); return v && v[0] == '1'; }();
    const uint32_t weapon_state = weapon ? R32(weapon + 0xD8) : 0;
    bool reloading = weapon_state == 4 || weapon_state == 5 || weapon_state == 6 || weapon_state == 8;
    if (test_reload) {
        static const auto started = std::chrono::steady_clock::now();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
        reloading = (ms % 6000) < 2000;
    }

    // The shot the engine made: the partner is told, and the flag of the
    // state says that there was one.
    if (shoot_pending_.exchange(false, std::memory_order_relaxed)) {
        shot_flash_timer_ = 0.12f;
        firing_suppress_timer_ = 0.25f;
        const float origin[3] = {eye.x, eye.y, eye.z};
        const float dir[3] = {forward.x, forward.y, forward.z};
        network.BroadcastShoot(origin, dir, weapon_wire_id);
    }
    bool trigger_held=false;
    {std::lock_guard lock(input_mutex_);trigger_held=(local_input_buttons_&net::coop::kInputFire)!=0;}
    if (trigger_held) firing_suppress_timer_ = 0.25f;
    const bool firing=coop::presentation::FirePoseActive(coop::pvp::Enabled(),trigger_held,shot_flash_timer_);

    // Local crouch detection (when standing eye height is ~1.70m; when crouching ~1.10m).
    // While airborne, only explicit mid-air ducking counts as crouching so camera sway doesn't crouch.
    float base_feet_y = G<float>(p + 0xA0 + 4);
    float eye_height = (base_feet_y > -100.0f && base_feet_y < 100.0f) ? (eye.y - base_feet_y) : 1.70f;
    bool is_crouching = coop::jump::IsAirborne()
                            ? coop::jump::IsCrouching()
                            : (eye_height < coop::stance::kCrouchEyeHeight);

    // Body translation avoids treating camera sway/recoil as walking.
    const Vec3 body(G<float>(p + 0xA0), G<float>(p + 0xA4), G<float>(p + 0xA8));
    if (!s_have_last_local_body) {
        s_last_local_body = body;
        s_have_last_local_body = true;
    }
    Vec3 move_delta = body - s_last_local_body;
    s_last_local_body = body;
    float horizontal_move = std::sqrt(move_delta.x * move_delta.x + move_delta.z * move_delta.z);
    float local_speed = (dt > 0.0001f) ? (horizontal_move / dt) : 0.0f;
    bool is_moving = (local_speed > 0.35f);

    float local_yaw = std::atan2(forward.x, forward.z);
    float local_pitch = std::asin(std::clamp(forward.y, -1.0f, 1.0f));

    // Send local state at 30Hz (and immediately on equipped weapon changes)
    const uint32_t current_epoch = coop_session.GetStartEpoch();
    if (s_last_sent_mode != network.GetMode() || s_last_sent_epoch != current_epoch) {
        s_last_sent_mode = network.GetMode();
        s_last_sent_epoch = current_epoch;
        s_last_sent_weapon_id = 0;
    }
    const bool weapon_changed = (weapon_wire_id != 0 && weapon_wire_id != s_last_sent_weapon_id);
    state_send_timer_ += dt;
    if (state_send_timer_ >= 0.033f || weapon_changed) {
        state_send_timer_ = weapon_changed ? 0.0f : std::min(state_send_timer_ - 0.033f, 0.033f); // keep the remainder: a steady 30 Hz

        net::PlayerStateData data{};
        // Co-op avatars follow the native protagonist's feet, including
        // stairs and crouching. Camera bob must never move the remote body.
        const Vec3 state_position = coop::Adapter::Get().IsEnabled() ? body : eye;
        data.pos[0] = state_position.x;
        data.pos[1] = state_position.y;
        data.pos[2] = state_position.z;
        data.forward[0] = forward.x;
        data.forward[1] = forward.y;
        data.forward[2] = forward.z;
        data.yaw = local_yaw;
        data.pitch = local_pitch;
        data.weapon_id = weapon_wire_id;
        data.flags = (firing ? 1 : 0) | (aiming ? 2 : 0) | (is_crouching ? (1 << 2) : 0) | (reloading ? (1 << 3) : 0) |
                     (is_moving ? (1 << 4) : 0);
        if (coop::pvp::Enabled()) data.flags |= coop::Body::Get().LocalGaitFlags();
        // In the co-op the health is the protagonist's own, out of a full
        // 1200 (`player+0x2F0`, the player has the layout of an actor), as a
        // percentage: the partner's tag shows it.
        network.SetSelfReportedHealth(coop::Adapter::Get().IsEnabled());
        data.health = coop::Adapter::Get().IsEnabled()
                          ? std::clamp(G<float>(p + 0x2F0) / 12.0f, 0.0f, 100.0f)
                          : local_health_;
        // The flags of the local player, for the pose that the host
        // publishes: the body of the partner on the guest has to know that
        // the player is aiming or firing.
        local_flags_.store(data.flags, std::memory_order_release);

        if (weapon_wire_id != 0) s_last_sent_weapon_id = weapon_wire_id;
        network.SendLocalState(data);
    }
}

void MultiplayerManager::DrawImGuiHUD() {
    mp::support_banner::Draw();
    DrawSpawnRecorderHUD();
    if(tdm::client_runtime::Enabled()){tdm::client_runtime::DrawHUD();return;}
    if (!coop::Adapter::Get().IsEnabled()) return;
    if (!IsInGame() || !net::NetworkManager::Get().IsConnected()) return;

    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    if (!draw) return;

    DrawMultiplayerHUD(draw);
    coop::pvp::DrawLoadoutMenu();
    DrawScoreboard();
    DrawInGameChat();
}

void MultiplayerManager::DrawSpawnRecorderHUD() {
    if (!game::mp::match::SpawnRecorderActive()) return;

    ImDrawList* draw = ImGui::GetForegroundDrawList();
    if (!draw) return;

    const ImGuiIO& io = ImGui::GetIO();
    const float scr_w = io.DisplaySize.x;
    const float scr_h = io.DisplaySize.y;

    const uint8_t active_team = game::mp::match::SpawnRecorderTeam();
    const size_t bo_count = game::mp::match::SpawnRecorderCount(0);
    const size_t sw_count = game::mp::match::SpawnRecorderCount(1);

    // 1. Top banner: Recorder Status & Instructions
    const float banner_w = 640.0f;
    const float banner_h = 80.0f;
    const float banner_x = (scr_w - banner_w) * 0.5f;
    const float banner_y = 12.0f;

    // Background box
    draw->AddRectFilled(ImVec2(banner_x, banner_y),
                        ImVec2(banner_x + banner_w, banner_y + banner_h),
                        IM_COL32(15, 20, 25, 230), 8.0f);
    draw->AddRect(ImVec2(banner_x, banner_y),
                  ImVec2(banner_x + banner_w, banner_y + banner_h),
                  (active_team == 0) ? IM_COL32(60, 160, 255, 240) : IM_COL32(255, 140, 40, 240),
                  8.0f, 0, 2.0f);

    // Title / Instructions
    char title_buf[160];
    std::snprintf(title_buf, sizeof(title_buf), "SPAWN RECORDER | [F5] Record | [F4] Arena corner | [SPACE] Jump/record | [F7] Team | [F6] Return | [F9] Reset");
    draw->AddText(ImVec2(banner_x + 16.0f, banner_y + 8.0f), IM_COL32(240, 240, 240, 255), title_buf);

    // Active Team indicator
    char team_buf[140];
    if (active_team == 0) {
        std::snprintf(team_buf, sizeof(team_buf), "Target team: BLACK OPS (East base / Street) -> %zu recorded", bo_count);
        draw->AddText(ImVec2(banner_x + 16.0f, banner_y + 32.0f), IM_COL32(70, 180, 255, 255), team_buf);
    } else {
        std::snprintf(team_buf, sizeof(team_buf), "Target team: SEVENTH WAVE (West base / Bank) -> %zu recorded", sw_count);
        draw->AddText(ImVec2(banner_x + 16.0f, banner_y + 32.0f), IM_COL32(255, 150, 50, 255), team_buf);
    }

    // Secondary count
    char sub_buf[140];
    std::snprintf(sub_buf, sizeof(sub_buf), "Recorded points: Black Ops (%zu/8)   -   Seventh Wave (%zu/8)", bo_count, sw_count);
    draw->AddText(ImVec2(banner_x + 16.0f, banner_y + 54.0f), IM_COL32(190, 190, 190, 230), sub_buf);

    // 2. Interactive quick-action buttons at bottom left
    ImGui::SetNextWindowPos(ImVec2(16.0f, scr_h - 52.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.65f);
    if (ImGui::Begin("##SpawnRecorderControls", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        if (ImGui::Button("[F7] Switch Team", ImVec2(150, 24))) {
            game::mp::match::ToggleSpawnRecorderTeam();
        }
        ImGui::SameLine();
        if (ImGui::Button("[F6] Return to anchor", ImVec2(160, 24))) {
            game::mp::match::WarpToStreet();
        }
        ImGui::SameLine();
        if (ImGui::Button("[F9] Reiniciar Marcacao", ImVec2(170, 24))) {
            game::mp::match::ResetSpawnRecorder();
        }
        ImGui::End();
    }

    // 2. Center Toast Notification when jump marks a point
    const float msg_timer = game::mp::match::SpawnRecorderMessageTimer();
    if (msg_timer > 0.0f) {
        const char* msg = game::mp::match::SpawnRecorderLastMessage();
        if (msg && msg[0]) {
            const ImVec2 txt_sz = ImGui::CalcTextSize(msg);
            const float toast_w = txt_sz.x + 40.0f;
            const float toast_h = 44.0f;
            const float toast_x = (scr_w - toast_w) * 0.5f;
            const float toast_y = scr_h * 0.30f;

            const float alpha_factor = std::min(1.0f, msg_timer * 1.5f);
            const uint8_t bg_a = static_cast<uint8_t>(235.0f * alpha_factor);
            const uint8_t border_a = static_cast<uint8_t>(255.0f * alpha_factor);

            const ImU32 bg_col = (active_team == 0)
                ? IM_COL32(10, 40, 80, bg_a)
                : IM_COL32(80, 35, 10, bg_a);
            const ImU32 border_col = (active_team == 0)
                ? IM_COL32(50, 180, 255, border_a)
                : IM_COL32(255, 160, 40, border_a);

            draw->AddRectFilled(ImVec2(toast_x, toast_y),
                                ImVec2(toast_x + toast_w, toast_y + toast_h),
                                bg_col, 6.0f);
            draw->AddRect(ImVec2(toast_x, toast_y),
                          ImVec2(toast_x + toast_w, toast_y + toast_h),
                          border_col, 6.0f, 0, 2.0f);

            draw->AddText(ImVec2(toast_x + 21.0f, toast_y + 13.0f),
                          IM_COL32(0, 0, 0, static_cast<uint8_t>(220.0f * alpha_factor)), msg);
            draw->AddText(ImVec2(toast_x + 20.0f, toast_y + 12.0f),
                          IM_COL32(255, 255, 255, border_a), msg);
        }
    }
}

namespace {

void DrawEnemySpotting(ImDrawList* draw, const ImGuiIO& io, uint8_t target_id, const std::string& target_name) {
    const float cx = io.DisplaySize.x * 0.5f;
    const float cy = io.DisplaySize.y * 0.5f;
    const float text_y = cy + 28.0f;

    const uint8_t local_id = net::NetworkManager::Get().GetLocalPlayerId();
    const bool is_teammate = game::mp::ActiveMode()->IsTeamBased() &&
                             game::mp::ActiveMode()->IsTeammate(local_id, target_id);

    // the player's name, in the colour of the side (as in CS): no "Enemy:" label
    char tag[64];
    std::snprintf(tag, sizeof(tag), "%s", target_name.c_str());
    const ImU32 text_col = is_teammate ? IM_COL32(70, 210, 140, 255) : IM_COL32(235, 65, 65, 255);

    const ImVec2 text_sz = ImGui::CalcTextSize(tag);
    const float text_x = std::floor(cx - text_sz.x * 0.5f);

    // CS2 HUD style: clean text with 1px black outline below crosshair
    draw->AddText(ImVec2(text_x + 1.0f, text_y + 1.0f), IM_COL32(0, 0, 0, 220), tag);
    draw->AddText(ImVec2(text_x - 1.0f, text_y + 1.0f), IM_COL32(0, 0, 0, 220), tag);
    draw->AddText(ImVec2(text_x + 1.0f, text_y - 1.0f), IM_COL32(0, 0, 0, 220), tag);
    draw->AddText(ImVec2(text_x - 1.0f, text_y - 1.0f), IM_COL32(0, 0, 0, 220), tag);
    draw->AddText(ImVec2(text_x, text_y), text_col, tag);
}

void DrawEnemySpotting(ImDrawList* draw, const ImGuiIO& io) {
    const uint8_t local_id = net::NetworkManager::Get().GetLocalPlayerId();
    uint8_t target_id = 255;
    std::string target_name;
    for (const auto& pl : net::NetworkManager::Get().GetPlayers()) {
        if (pl.id == local_id || !pl.active) continue;
        if (game::mp::ActiveMode()->IsTeamBased() && game::mp::ActiveMode()->IsTeammate(local_id, pl.id)) continue;
        target_id = pl.id;
        target_name = pl.name;
        break;
    }
    if (target_id == 255) return;
    if (target_name.empty()) {
        target_name = (target_id == 0) ? "Black Ops (Host)" :
                      (target_id == 1) ? "Seventh Wave (Guest)" :
                      (((target_id % 2 == 0) ? "Black Ops " : "Seventh Wave ") + std::to_string(target_id));
    }
    DrawEnemySpotting(draw, io, target_id, target_name);
}

} // namespace

// The co-op panel: the partner, the mission, and whether the two copies of
// the world still agree.
// The tag of the partner: the name above its head and the bar of its life.
//
// This is the way the Deathmatch showed the other players, and it is the
// way the partner is seen here when the body of the partner is in the
// world but the engine draws it small, or far, or not at all: the tag
// follows the pose of the partner, so it is always where the partner is.
//
// The tag is drawn with the camera of the game, so it is on top of
// everything and it is the same on the two sides.
void MultiplayerManager::DrawPartnerTag(void* draw_list) {
    auto* draw = static_cast<ImDrawList*>(draw_list);
    if (!draw) return;

    const uint8_t local_id = net::NetworkManager::Get().GetLocalPlayerId();
    const bool is_pvp = coop::pvp::Enabled();
    const uint8_t present_mask = net::NetworkManager::Get().GetPresentMask();

    bool trigger_held = false;
    {
        std::lock_guard lock(input_mutex_);
        trigger_held = (local_input_buttons_ & net::coop::kInputFire) != 0;
    }
    if (trigger_held) firing_suppress_timer_ = 0.25f;
    const bool is_firing = (firing_suppress_timer_ > 0.0f) || (shot_flash_timer_ > 0.0f) || trigger_held;

    uint8_t spotted_target_id = 255;
    std::string spotted_target_name;

    for (uint8_t id = 0; id < net::kMaxPlayers; ++id) {
        if (id == local_id || !(present_mask & (1u << id))) continue;
        if (is_pvp && coop::pvp::Health(id) <= 0) continue;

        float place[3] = {0.0f, 0.0f, 0.0f};
        float speed = 0.0f;
        uint32_t flags = 0;
        if (!coop::BodyManager::PartnerPlace(id, place, &speed, &flags)) {
            net::PlayerSample sample;
            if (net::NetworkManager::Get().GetPlayerState(id, &sample) && sample.has_state) {
                std::memcpy(place, sample.state.pos, sizeof(place));
            } else {
                continue;
            }
        }

        float top[3];
        const bool has_head = coop::BodyManager::PartnerHead(id, top);
        const Vec3 head = has_head ? Vec3(top[0], top[1] + 0.45f, top[2])
                                   : Vec3(place[0], place[1] + 2.05f, place[2]);
        float sx = 0.0f, sy = 0.0f, dist = 0.0f;
        const bool on_screen = WorldToScreen(head, sx, sy, dist);
        if (!on_screen || dist > 120.0f) continue;

        if (is_pvp) {
            const bool is_teammate = game::mp::ActiveMode()->IsTeamBased() &&
                                     game::mp::ActiveMode()->IsTeammate(local_id, id);
            if (is_teammate) {
                // Subtle visual marker (chevron and close-range name) for teammates
                const float alpha_fade = std::clamp(1.0f - (dist / 110.0f), 0.30f, 0.90f);
                const uint8_t a_fill = static_cast<uint8_t>(175 * alpha_fade);
                const uint8_t a_border = static_cast<uint8_t>(230 * alpha_fade);

                // Inverted triangle / chevron above teammate head
                const ImVec2 p1(sx - 5.0f, sy - 13.0f);
                const ImVec2 p2(sx + 5.0f, sy - 13.0f);
                const ImVec2 p3(sx, sy - 5.0f);

                draw->AddTriangleFilled(p1, p2, p3, IM_COL32(70, 215, 140, a_fill));
                draw->AddTriangle(p1, p2, p3, IM_COL32(15, 55, 30, a_border), 1.0f);

                if (dist < 60.0f) {
                    std::string pl_name;
                    for (const auto& pl : net::NetworkManager::Get().GetPlayers()) {
                        if (pl.id == id && pl.active && !pl.name.empty()) { pl_name = pl.name; break; }
                    }
                    if (pl_name.empty()) pl_name = (id == 0) ? "Host" : ("Player " + std::to_string(id + 1));
                    const ImVec2 txt_sz = ImGui::CalcTextSize(pl_name.c_str());
                    const float txt_x = sx - txt_sz.x * 0.5f;
                    const float txt_y = sy - 18.0f - txt_sz.y;
                    const ImVec2 pill_min(txt_x - 6.0f, txt_y - 2.0f);
                    const ImVec2 pill_max(txt_x + txt_sz.x + 6.0f, txt_y + txt_sz.y + 2.0f);
                    draw->AddRectFilled(pill_min, pill_max, IM_COL32(16, 20, 15, static_cast<uint8_t>(180 * alpha_fade)), 3.0f);
                    draw->AddText(ImVec2(txt_x, txt_y), IM_COL32(148, 228, 215, a_border), pl_name.c_str());
                }
            }
        }

        if (is_pvp && !is_firing) {
            bool aiming_at_this = false;
            float bones[25][3];
            if (coop::BodyManager::HitBones(id, bones)) {
                Vec3 eye, forward;
                bool have_cam = false;
                {
                    std::lock_guard<std::mutex> lock(view_mutex_);
                    if (have_view_) { eye = view_eye_; forward = view_forward_; have_cam = true; }
                }
                if (have_cam) {
                    float eye_f[3] = {eye.x, eye.y, eye.z};
                    float dir_f[3] = {forward.x, forward.y, forward.z};
                    float hit_range = 0.0f;
                    coop::pvp::HitRegion region = coop::pvp::RayBones(eye_f, dir_f, bones, 150.0f, &hit_range);
                    if (region != coop::pvp::HitRegion::None) aiming_at_this = true;
                }
            }

            if (!aiming_at_this) {
                const ImGuiIO& io = ImGui::GetIO();
                const float cx = io.DisplaySize.x * 0.5f;
                const float cy = io.DisplaySize.y * 0.5f;

                float feet_sx = sx, feet_sy = sy + 50.0f, feet_dist = dist;
                WorldToScreen(Vec3(place[0], place[1], place[2]), feet_sx, feet_sy, feet_dist);

                const float dx = feet_sx - sx, dy = feet_sy - sy;
                const float len2 = dx * dx + dy * dy;
                const float t = len2 > 1e-4f ? std::clamp(((cx - sx) * dx + (cy - sy) * dy) / len2, 0.0f, 1.0f) : 0.0f;
                const float proj_x = sx + t * dx, proj_y = sy + t * dy;
                const float body_len = std::sqrt(len2);
                const float tight_radius = std::max(10.0f, body_len * 0.16f);
                if (((cx - proj_x)*(cx - proj_x) + (cy - proj_y)*(cy - proj_y)) <= tight_radius * tight_radius) {
                    aiming_at_this = true;
                }
            }

            // a wall in between: no name (the crosshair over the wall told who was behind it)
            if (aiming_at_this && !mp::match::EnemyVisible(id)) aiming_at_this = false;
            if (aiming_at_this) {
                spotted_target_id = id;
                for (const auto& pl : net::NetworkManager::Get().GetPlayers()) {
                    if (pl.id == id && pl.active) spotted_target_name = pl.name;
                }
                if (spotted_target_name.empty()) {
                    spotted_target_name = (id == 0) ? "Host" : ("Player " + std::to_string(id + 1));
                }
                break;
            }
        }
    }

    if (is_pvp) {
        const ImGuiIO& io = ImGui::GetIO();
        const float dt = (io.DeltaTime > 0.0f && io.DeltaTime < 0.2f) ? io.DeltaTime : (1.0f / 60.0f);

        if (spotted_target_id != 255 && !is_firing) {
            enemy_aim_dwell_time_ += dt;
            constexpr float kSpotDwellThreshold = 0.20f;
            if (enemy_aim_dwell_time_ >= kSpotDwellThreshold) {
                enemy_spotted_timer_ = 0.10f;
            }
        } else {
            enemy_aim_dwell_time_ = 0.0f;
            if (is_firing) enemy_spotted_timer_ = 0.0f;
        }

        if (!AdminAlwaysShowEnemyTag()) {
            if (enemy_spotted_timer_ > 0.0f && spotted_target_id != 255 && !is_firing) {
                DrawEnemySpotting(draw, io, spotted_target_id, spotted_target_name);
            }
            return;
        }
    }

    // Overhead tag fallback for co-op or Admin debug:
    uint8_t target_id = (local_id == 0 ? 1 : 0);
    std::string name = is_pvp ? "INIMIGO" : "PARTNER";
    for (const auto& pl : net::NetworkManager::Get().GetPlayers()) {
        if (pl.id == local_id || !pl.active) continue;
        target_id = pl.id;
        name = pl.name;
        break;
    }

    float place[3] = {0.0f, 0.0f, 0.0f};
    float speed = 0.0f;
    uint32_t flags = 0;
    if (!coop::BodyManager::PartnerPlace(target_id, place, &speed, &flags)) return;
    float top[3];
    const bool has_head = coop::BodyManager::PartnerHead(target_id, top);
    const Vec3 head = has_head ? Vec3(top[0], top[1] + 0.45f, top[2])
                               : Vec3(place[0], place[1] + 2.05f, place[2]);
    float sx = 0.0f, sy = 0.0f, dist = 0.0f;
    const bool on_screen = WorldToScreen(head, sx, sy, dist);
    if (!on_screen || dist > 120.0f) return;

    const bool is_teammate = is_pvp && game::mp::ActiveMode()->IsTeamBased() &&
                             game::mp::ActiveMode()->IsTeammate(local_id, target_id);

    // From the anchor up: the bar of the life, then the name over it.
    const float bar_w = 90.0f;
    const float bar_h = 7.0f;
    const ImVec2 bar_min(sx - bar_w * 0.5f, sy - bar_h);
    const ImVec2 bar_max(sx + bar_w * 0.5f, sy);

    char tag[128];
    if (is_pvp) {
        std::snprintf(tag, sizeof(tag), "%s%s: %s  (%.1fm)",
                      "[ADMIN DEBUG] ", is_teammate ? "Teammate" : "Enemy", name.c_str(), dist);
    } else {
        std::snprintf(tag, sizeof(tag), "%s  (%.1fm)", name.c_str(), dist);
    }
    const ImVec2 text = ImGui::CalcTextSize(tag);
    const float name_bottom = bar_min.y - 3.0f;
    const ImVec2 box_min(sx - text.x * 0.5f - 8.0f, name_bottom - text.y - 8.0f);
    const ImVec2 box_max(sx + text.x * 0.5f + 8.0f, name_bottom);
    draw->AddRectFilled(box_min, box_max, IM_COL32(15, 15, 15, 210), 4.0f);
    const ImU32 border_col = !is_pvp ? IM_COL32(218, 178, 87, 230) :
                             is_teammate ? IM_COL32(70, 210, 140, 230) : IM_COL32(220, 60, 60, 230);
    const ImU32 text_col = !is_pvp ? IM_COL32(255, 255, 255, 255) :
                           is_teammate ? IM_COL32(70, 210, 140, 255) : IM_COL32(255, 80, 80, 255);
    draw->AddRect(box_min, box_max, border_col, 4.0f);
    draw->AddText(ImVec2(sx - text.x * 0.5f, name_bottom - text.y - 4.0f), text_col, tag);

    // The bar of the life of the partner / enemy.
    float life = 100.0f;
    if (is_pvp) {
        life = coop::pvp::Health(target_id);
    } else {
        for (const auto& pl : net::NetworkManager::Get().GetPlayers()) {
            if (pl.id == net::NetworkManager::Get().GetLocalPlayerId() || !pl.active || !pl.has_state) continue;
            life = std::clamp(pl.state.health, 0.0f, 100.0f);
            break;
        }
    }
    draw->AddRectFilled(bar_min, bar_max, IM_COL32(30, 30, 30, 220), 2.0f);
    const ImVec2 life_max(bar_min.x + bar_w * (life / 100.0f), bar_max.y);
    const ImU32 life_col = life > 50.0f ? IM_COL32(40, 210, 40, 240) : IM_COL32(230, 40, 40, 240);
    draw->AddRectFilled(bar_min, life_max, life_col, 2.0f);
    draw->AddRect(bar_min, bar_max, IM_COL32(0, 0, 0, 255), 2.0f);
}

void MultiplayerManager::DrawPvpHitVolumes(void* draw_list) {
    static const bool enabled=[] {const char* s=std::getenv("BLACK_PVP_HITBOXES");return s&&s[0]=='1';}();
    if(!enabled||coop::pvp::Health(net::NetworkManager::Get().GetLocalPlayerId())<=0)return;
    float bones[25][3];
    if(!coop::Body::Get().PartnerHitBones(bones))return;
    auto* draw=static_cast<ImDrawList*>(draw_list);
    // Project the actual capsule surface. Screen-space circles clamped to 60px
    // understated the volume near the camera, especially over the helmet.
    for(const auto& volume:coop::pvp::kHitVolumes){
        float a[3],b[3],axis[3],u[3],v[3];
        coop::pvp::HitVolumeSegment(volume,bones,a,b);
        float length2=0;
        for(int k=0;k<3;++k){axis[k]=b[k]-a[k];length2+=axis[k]*axis[k];}
        const float length=std::sqrt(length2);
        if(length>1e-5f)for(float& x:axis)x/=length;
        else{axis[0]=0;axis[1]=1;axis[2]=0;}
        // A stable perpendicular basis, including vertical and horizontal heads.
        if(std::abs(axis[1])<.9f){u[0]=-axis[2];u[1]=0;u[2]=axis[0];}
        else{u[0]=0;u[1]=axis[2];u[2]=-axis[1];}
        const float norm=std::sqrt(u[0]*u[0]+u[1]*u[1]+u[2]*u[2]);
        for(float& x:u)x/=norm;
        v[0]=axis[1]*u[2]-axis[2]*u[1];
        v[1]=axis[2]*u[0]-axis[0]*u[2];
        v[2]=axis[0]*u[1]-axis[1]*u[0];
        const ImU32 color=volume.region==coop::pvp::HitRegion::Head?IM_COL32(255,70,70,180):
                          volume.region==coop::pvp::HitRegion::Torso?IM_COL32(70,255,100,130):
                          volume.region==coop::pvp::HitRegion::Arm?IM_COL32(70,160,255,130):IM_COL32(255,220,70,130);
        auto point=[&](const float* center,float angle,float cap,float sign){
            float p[3];
            for(int k=0;k<3;++k)p[k]=center[k]+volume.radius*(
                (u[k]*std::cos(angle)+v[k]*std::sin(angle))*std::cos(cap)+sign*axis[k]*std::sin(cap));
            return Vec3(p[0],p[1],p[2]);
        };
        auto line=[&](const Vec3& from,const Vec3& to){
            float x,y,d,xx,yy,dd;
            if(WorldToScreen(from,x,y,d)&&WorldToScreen(to,xx,yy,dd))
                draw->AddLine(ImVec2(x,y),ImVec2(xx,yy),color,1);
        };
        constexpr float pi=3.14159265f;
        for(int i=0;i<8;++i){
            const float angle=i*2*pi/8,next=(i+1)*2*pi/8;
            line(point(a,angle,0,-1),point(a,next,0,-1));
            line(point(b,angle,0,1),point(b,next,0,1));
            line(point(a,angle,0,-1),point(b,angle,0,1));
            for(int j=0;j<3;++j){
                const float phi=j*pi/6,phi_next=(j+1)*pi/6;
                line(point(a,angle,phi,-1),point(a,angle,phi_next,-1));
                line(point(b,angle,phi,1),point(b,angle,phi_next,1));
            }
        }
    }
}

void MultiplayerManager::OpenChat(bool team_only) {
    if (chat_open_) {
        chat_team_only_ = team_only;
        chat_focus_requested_ = true;
        return;
    }
    chat_open_ = true;
    chat_team_only_ = team_only;
    chat_focus_requested_ = true;
    ingame_chat_buffer_[0] = '\0';
    input::TakeJumpPress();
    input::ReleaseCursor();
    input::SetTextEntry(true);
}

void MultiplayerManager::CloseChat() {
    if (!chat_open_) return;
    chat_open_ = false;
    chat_focus_requested_ = false;
    ingame_chat_buffer_[0] = '\0';
    input::TakeJumpPress();
    input::SetTextEntry(false);
}

void MultiplayerManager::DrawInGameChat() {
    if (!IsInGame() || !net::NetworkManager::Get().IsConnected()) {
        if (chat_open_) CloseChat();
        return;
    }

    auto& net = net::NetworkManager::Get();
    const auto messages = net.GetChatMessages();
    const uint32_t now_ms = net::GetTimeMs();

    const ImGuiIO& io = ImGui::GetIO();
    const float screen_w = io.DisplaySize.x;
    const float screen_h = io.DisplaySize.y;
    const float aspect = game::Aspect();
    const float frame_w = (aspect > 0.1f) ? std::min(screen_w, screen_h * aspect) : screen_w;
    const float frame_h = (aspect > 0.1f) ? (frame_w / aspect) : screen_h;
    const float frame_x = (screen_w - frame_w) * 0.5f;
    const float frame_y = (screen_h - frame_h) * 0.5f;

    // Check for hotkeys to open chat if currently closed
    if (!chat_open_) {
        const bool tab_held = input::ActionDown("scoreboard") || ImGui::IsKeyDown(ImGuiKey_GamepadBack);
        const bool armory_open = coop::pvp::Enabled() && coop::pvp::ChoosingLoadout();
        if (!tab_held && !armory_open) {
            if (input::ActionPressed("chat_team")) {
                OpenChat(true); // Team / Group Chat
            } else if (input::ActionPressed("chat_all")) {
                OpenChat(false); // All / General Chat
            }
        }
    }

    const float chat_x = frame_x + std::max(20.0f, frame_w * 0.03f);
    const float chat_w = std::min(500.0f, frame_w * 0.48f);
    const float chat_bottom = frame_y + frame_h - std::max(65.0f, frame_h * 0.14f);

    if (chat_open_) {
        // Interactive chat box
        const float chat_h = 230.0f;
        const float chat_y = chat_bottom - chat_h;

        ImGui::SetNextWindowPos(ImVec2(chat_x, chat_y), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(chat_w, chat_h), ImGuiCond_Always);

        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.06f, 0.08f, 0.11f, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_Border, chat_team_only_ ? ImVec4(0.20f, 0.65f, 0.45f, 0.95f) : ImVec4(0.28f, 0.35f, 0.48f, 0.95f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));

        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoTitleBar |
                                       ImGuiWindowFlags_NoSavedSettings;

        if (ImGui::Begin("##InGameChatWindow", nullptr, flags)) {
            auto* active_mode = game::mp::ActiveMode();
            const uint8_t local_id = net.GetLocalPlayerId();
            const char* team_name = (active_mode && active_mode->IsTeamBased()) ? active_mode->GetTeamName(active_mode->GetTeam(local_id)) : "TEAM";

            if (chat_team_only_) {
                ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.55f, 1.0f), "[TEAM CHAT - %s]", team_name);
            } else {
                ImGui::TextColored(ImVec4(0.92f, 0.80f, 0.38f, 1.0f), "[ALL CHAT]");
            }
            ImGui::SameLine();
            ImGui::TextDisabled("|  [TAB] Switch channel  |  [ESC] Close");
            ImGui::Separator();

            // Toggle team/all chat channel with TAB key while typing
            if (ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
                chat_team_only_ = !chat_team_only_;
            }

            // Message history child window
            const float input_h = ImGui::GetFrameHeightWithSpacing() + 6.0f;
            const float list_h = chat_h - input_h - 44.0f;

            ImGui::BeginChild("##ingame_chat_scroll", ImVec2(0, list_h), false, ImGuiWindowFlags_AlwaysVerticalScrollbar);
            const size_t start_idx = messages.size() > 50 ? messages.size() - 50 : 0;
            for (size_t i = start_idx; i < messages.size(); ++i) {
                const auto& msg = messages[i];
                const bool server = IsServerLine(msg);
                if (server) {
                    ImGui::TextColored(ImVec4(1.0f, 0.86f, 0.35f, 1.0f), "[SERVER]");
                } else if (msg.is_team) {
                    ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.55f, 1.0f), "[TEAM]");
                } else {
                    ImGui::TextColored(ImVec4(0.65f, 0.70f, 0.78f, 1.0f), "[ALL]");
                }
                ImGui::SameLine();
                if (server) {
                    ImGui::TextWrapped("%s", msg.message.c_str());
                    continue;
                }

                const ImVec4 name_col = msg.is_local ? ImVec4(1.0f, 0.85f, 0.35f, 1.0f) :
                                  (coop::pvp::Enabled() && active_mode && active_mode->IsTeamBased() &&
                                   active_mode->IsTeammate(net.GetLocalPlayerId(), msg.sender_id)) ?
                                   ImVec4(0.40f, 0.78f, 1.0f, 1.0f) :
                                   ImVec4(1.0f, 0.45f, 0.40f, 1.0f);
                ImGui::TextColored(name_col, "%s:", msg.sender_name.c_str());
                ImGui::SameLine();
                ImGui::TextWrapped("%s", msg.message.c_str());
            }
            if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
                ImGui::SetScrollHereY(1.0f);
            }
            ImGui::EndChild();

            ImGui::Separator();

            if (chat_focus_requested_) {
                ImGui::SetKeyboardFocusHere();
                chat_focus_requested_ = false;
            }

            ImGui::SetNextItemWidth(chat_w - 75.0f);
            bool enter_pressed = ImGui::InputText(chat_team_only_ ? "##chat_team_in" : "##chat_all_in",
                                                  ingame_chat_buffer_, sizeof(ingame_chat_buffer_),
                                                  ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            if (ImGui::Button("Send", ImVec2(55, 0)) || enter_pressed) {
                if (ingame_chat_buffer_[0] != '\0') {
                    if (chat_team_only_) {
                        net.SendChatMessage(std::string("[TEAM] ") + ingame_chat_buffer_);
                    } else {
                        net.SendChatMessage(ingame_chat_buffer_);
                    }
                    ingame_chat_buffer_[0] = '\0';
                }
                CloseChat();
            }

            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                CloseChat();
            }
        }
        ImGui::End();

        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
    } else {
        // Non-interactive passive message overlay (high-contrast background card + fade-out after 8 seconds)
        auto* draw = ImGui::GetBackgroundDrawList();
        if (!draw || messages.empty()) return;

        float msg_y = chat_bottom;
        const size_t total = messages.size();
        const size_t max_visible = 6;
        size_t shown = 0;

        auto* active_mode = game::mp::ActiveMode();
        const uint8_t local_id = net.GetLocalPlayerId();

        for (int i = static_cast<int>(total) - 1; i >= 0 && shown < max_visible; --i) {
            const auto& msg = messages[i];
            const float age_s = (now_ms >= msg.timestamp_ms) ? (now_ms - msg.timestamp_ms) / 1000.0f : 0.0f;
            if (age_s > 8.0f) break;

            float alpha = 1.0f;
            if (age_s > 6.0f) {
                alpha = std::clamp((8.0f - age_s) / 2.0f, 0.0f, 1.0f);
            }
            if (alpha <= 0.0f) continue;

            const uint8_t a = static_cast<uint8_t>(alpha * 245.0f);
            const uint8_t a_bg = static_cast<uint8_t>(alpha * 225.0f);
            const uint8_t a_border = static_cast<uint8_t>(alpha * 210.0f);

            // a line of the server: no team colour, no name, in its own neutral colour
            const bool server = IsServerLine(msg);
            char full_msg[256];
            const char* tag = msg.is_team ? "[TEAM] " : "[ALL] ";
            if (server) std::snprintf(full_msg, sizeof(full_msg), "[SERVER] %s", msg.message.c_str());
            else std::snprintf(full_msg, sizeof(full_msg), "%s%s: %s", tag, msg.sender_name.c_str(), msg.message.c_str());

            const ImVec2 text_sz = ImGui::CalcTextSize(full_msg);
            const float pad_x = 12.0f;
            const float pad_y = 6.0f;
            const float card_w = std::max(260.0f, text_sz.x + pad_x * 2.0f + 6.0f);
            const float card_h = text_sz.y + pad_y * 2.0f;

            msg_y -= (card_h + 5.0f);

            const ImVec2 card_min(chat_x, msg_y);
            const ImVec2 card_max(chat_x + card_w, msg_y + card_h);

            // High-contrast solid tactical background card
            draw->AddRectFilled(card_min, card_max, IM_COL32(14, 18, 26, a_bg), 4.0f);

            // Border color depending on message type
            const ImU32 border_col = server ? IM_COL32(200, 165, 70, a_border) :
                                     msg.is_team ? IM_COL32(45, 175, 115, a_border) :
                                     msg.is_local ? IM_COL32(230, 185, 75, a_border) :
                                     IM_COL32(55, 70, 92, a_border);
            draw->AddRect(card_min, card_max, border_col, 4.0f);

            // Colored vertical indicator bar on the left edge
            const ImU32 bar_col = server ? IM_COL32(245, 205, 80, a) :
                                  msg.is_team ? IM_COL32(50, 210, 140, a) :
                                  msg.is_local ? IM_COL32(245, 205, 80, a) :
                                  (coop::pvp::Enabled() && active_mode && active_mode->IsTeamBased() &&
                                   active_mode->IsTeammate(local_id, msg.sender_id)) ?
                                  IM_COL32(75, 175, 255, a) :
                                  IM_COL32(255, 95, 85, a);
            draw->AddRectFilled(card_min, ImVec2(card_min.x + 3.5f, card_max.y), bar_col, 2.0f);

            // Text positions with crisp black outline
            const float text_x = card_min.x + pad_x + 3.0f;
            const float text_y = card_min.y + pad_y;

            draw->AddText(ImVec2(text_x + 1.0f, text_y + 1.0f), IM_COL32(0, 0, 0, a_border), full_msg);
            draw->AddText(ImVec2(text_x - 1.0f, text_y + 1.0f), IM_COL32(0, 0, 0, a_border), full_msg);
            draw->AddText(ImVec2(text_x + 1.0f, text_y - 1.0f), IM_COL32(0, 0, 0, a_border), full_msg);
            draw->AddText(ImVec2(text_x - 1.0f, text_y - 1.0f), IM_COL32(0, 0, 0, a_border), full_msg);

            const ImU32 text_col = server ? IM_COL32(250, 225, 140, a) :
                                   msg.is_team ? IM_COL32(115, 235, 165, a) :
                                   msg.is_local ? IM_COL32(245, 215, 110, a) :
                                   (coop::pvp::Enabled() && active_mode && active_mode->IsTeamBased() &&
                                    active_mode->IsTeammate(local_id, msg.sender_id)) ?
                                    IM_COL32(110, 200, 255, a) :
                                    IM_COL32(255, 140, 130, a);
            draw->AddText(ImVec2(text_x, text_y), text_col, full_msg);

            ++shown;
        }
    }
}

void MultiplayerManager::DrawMultiplayerHUD(void* draw_list) {
    auto* draw = static_cast<ImDrawList*>(draw_list);
    if (!draw) return;
    ImGuiIO& io = ImGui::GetIO();

    const float screen_w = io.DisplaySize.x;
    const float screen_h = io.DisplaySize.y;
    if (screen_w <= 0.0f || screen_h <= 0.0f) return;

    const float aspect = game::Aspect();
    const float frame_w = (aspect > 0.1f) ? std::min(screen_w, screen_h * aspect) : screen_w;
    const float frame_h = (aspect > 0.1f) ? (frame_w / aspect) : screen_h;
    const float frame_x = (screen_w - frame_w) * 0.5f;
    const float frame_y = (screen_h - frame_h) * 0.5f;

    if (coop::pvp::Enabled()) {
        const uint8_t me = net::NetworkManager::Get().GetLocalPlayerId();
        const auto state = coop::pvp::MatchStatus();
        const auto phase = coop::pvp::MatchPhase(state.phase);
        const unsigned seconds = (state.remaining_ms + 999) / 1000;
        auto* active_mode = game::mp::ActiveMode();

        // -------------------------------------------------------------
        // Tactical Match Header Bar (BLACK 0.6 dark-olive + gold top stripe)
        // -------------------------------------------------------------
        const float header_w = std::min(540.0f, frame_w * 0.72f);
        const float header_h = 38.0f;
        const float header_x = (screen_w - header_w) * 0.5f;
        const float header_y = frame_y + 12.0f;

        draw->AddRectFilled(ImVec2(header_x, header_y), ImVec2(header_x + header_w, header_y + header_h),
                            app::theme::kPanelU32, 2.0f);
        draw->AddRect(ImVec2(header_x, header_y), ImVec2(header_x + header_w, header_y + header_h),
                      app::theme::kLineU32, 2.0f);
        draw->AddRectFilled(ImVec2(header_x, header_y), ImVec2(header_x + header_w, header_y + 2.0f),
                            app::theme::kGoldU32, 0.0f);

        const std::string limit_word = app::Ui("LIMIT");
        if (active_mode->IsTeamBased()) {
            const float center_w = 126.0f;
            const float section_w = (header_w - center_w) * 0.5f;

            // Left Section: Team 0 (Black Ops — ally cyan)
            draw->AddRectFilled(ImVec2(header_x + 2.0f, header_y + 3.0f),
                                ImVec2(header_x + section_w, header_y + header_h - 2.0f),
                                IM_COL32(28, 42, 46, 150), 1.0f);
            draw->AddText(ImVec2(header_x + 12.0f, header_y + 10.0f),
                          app::theme::kAllyU32, active_mode->GetTeamName(0));

            char score0_str[16];
            std::snprintf(score0_str, sizeof(score0_str), "%d", state.frags[0]);
            const ImVec2 score0_sz = ImGui::CalcTextSize(score0_str);
            draw->AddText(ImVec2(header_x + section_w - score0_sz.x - 12.0f, header_y + 10.0f),
                          app::theme::kGoldU32, score0_str);

            // Center Section: Match Clock & Limit
            const float center_x = header_x + section_w;
            draw->AddRectFilled(ImVec2(center_x, header_y + 3.0f),
                                ImVec2(center_x + center_w, header_y + header_h - 2.0f),
                                IM_COL32(16, 19, 15, 235));

            char time_str[32];
            if (phase == coop::pvp::MatchPhase::Countdown) {
                std::snprintf(time_str, sizeof(time_str), "%02u", seconds);
            } else {
                std::snprintf(time_str, sizeof(time_str), "%02u:%02u", seconds / 60, seconds % 60);
            }
            const ImVec2 time_sz = ImGui::CalcTextSize(time_str);
            draw->AddText(ImVec2(center_x + (center_w - time_sz.x) * 0.5f, header_y + 5.0f),
                          (phase == coop::pvp::MatchPhase::Countdown) ? app::theme::kGoldU32 : IM_COL32(241, 239, 228, 255),
                          time_str);

            char limit_str[48];
            std::snprintf(limit_str, sizeof(limit_str), "%s %u", limit_word.c_str(), state.frag_limit);
            const ImVec2 limit_sz = ImGui::CalcTextSize(limit_str);
            draw->AddText(ImVec2(center_x + (center_w - limit_sz.x) * 0.5f, header_y + 21.0f),
                          IM_COL32(176, 181, 164, 225), limit_str);

            // Right Section: Team 1 (Seventh Wave — danger coral)
            const float right_x = center_x + center_w;
            draw->AddRectFilled(ImVec2(right_x, header_y + 3.0f),
                                ImVec2(header_x + header_w - 2.0f, header_y + header_h - 2.0f),
                                IM_COL32(52, 32, 26, 150), 1.0f);

            char score1_str[16];
            std::snprintf(score1_str, sizeof(score1_str), "%d", state.frags[1]);
            draw->AddText(ImVec2(right_x + 12.0f, header_y + 10.0f),
                          IM_COL32(241, 239, 228, 255), score1_str);

            const char* team1_name = active_mode->GetTeamName(1);
            const ImVec2 name1_sz = ImGui::CalcTextSize(team1_name);
            draw->AddText(ImVec2(header_x + header_w - name1_sz.x - 12.0f, header_y + 10.0f),
                          app::theme::kDangerU32, team1_name);
        } else {
            // FFA Mode Header
            char line[128];
            std::snprintf(line, sizeof(line), "FFA  ·  %s: %d  ·  %02u:%02u  ·  %s %u",
                          app::Ui("YOU").c_str(), state.frags[me], seconds / 60, seconds % 60,
                          limit_word.c_str(), state.frag_limit);
            const ImVec2 sz = ImGui::CalcTextSize(line);
            draw->AddText(ImVec2(header_x + (header_w - sz.x) * 0.5f, header_y + 10.0f),
                          app::theme::kGoldU32, line);
        }

        // -------------------------------------------------------------
        // Tactical Status Banners & Combat Feedback
        // -------------------------------------------------------------
        const uint32_t prot = coop::pvp::ProtectionRemaining(me);
        // when this life ended, so the respawn line counts down (it showed the whole delay all along)
        static std::chrono::steady_clock::time_point died_at{};
        static bool was_dead = false;
        static uint32_t seen_life = 0;
        // a new life (or a new session) starts the watch over
        if (coop::pvp::Generation(me) != seen_life) { seen_life = coop::pvp::Generation(me); was_dead = false; }
        const bool dead_now = coop::pvp::Health(me) <= 0.0f;
        if (dead_now && !was_dead) died_at = std::chrono::steady_clock::now();
        was_dead = dead_now;
        if (dead_now) {
            // Eliminated / Respawning Card (Positioned below crosshair)
            const auto dead_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - died_at).count();
            const int64_t left_ms = int64_t(active_mode->GetRespawnDelayMs(me)) - dead_ms;
            const uint32_t respawn_s = uint32_t(std::max<int64_t>(1, (left_ms + 999) / 1000));
            char respawn_msg[96];
            std::snprintf(respawn_msg, sizeof(respawn_msg), "%s  ·  %s %u s",
                          app::Ui("ELIMINATED").c_str(), app::Ui("RESPAWNING IN").c_str(), respawn_s);

            const ImVec2 msg_sz = ImGui::CalcTextSize(respawn_msg);
            const float card_w = msg_sz.x + 36.0f;
            const float card_h = 34.0f;
            const float card_x = (screen_w - card_w) * 0.5f;
            const float card_y = (screen_h * 0.5f) + 60.0f;
            const ImVec2 cmin(card_x, card_y), cmax(card_x + card_w, card_y + card_h);

            draw->AddRectFilled(cmin, cmax, app::theme::kPanelU32, 2.0f);
            draw->AddRect(cmin, cmax, app::theme::kLineU32, 2.0f);
            draw->AddRectFilled(cmin, ImVec2(cmin.x + 3.0f, cmax.y), app::theme::kDangerU32, 0.0f);
            draw->AddText(ImVec2(card_x + 18.0f, card_y + 8.0f), app::theme::kDangerU32, respawn_msg);
        } else if (prot > 0) {
            // Spawn Protection Shield Indicator
            char shield_msg[96];
            std::snprintf(shield_msg, sizeof(shield_msg), "%s: %.1f s",
                          app::Ui("SPAWN PROTECTION").c_str(), (prot + 99) / 1000.0f);
            const ImVec2 shield_sz = ImGui::CalcTextSize(shield_msg);
            const float shield_x = (screen_w - shield_sz.x) * 0.5f;
            const float shield_y = header_y + header_h + 8.0f;
            const ImVec2 smin(shield_x - 12.0f, shield_y - 3.0f), smax(shield_x + shield_sz.x + 10.0f, shield_y + shield_sz.y + 3.0f);

            draw->AddRectFilled(smin, smax, app::theme::kPanelU32, 2.0f);
            draw->AddRect(smin, smax, app::theme::kLineU32, 2.0f);
            draw->AddRectFilled(smin, ImVec2(smin.x + 3.0f, smax.y), app::theme::kAllyU32, 0.0f);
            draw->AddText(ImVec2(shield_x, shield_y), app::theme::kAllyU32, shield_msg);
        } else if (phase == coop::pvp::MatchPhase::Playing &&
                   game::mp::match::HealthRegenerationEnabled() &&
                   coop::pvp::Health(me) < 100.0f) {
            // Discrete server-authoritative regeneration indicator when active and damaged
            const std::string regen_msg = app::Ui("Health regen ON · 5 s without damage · 10 HP/s", false);
            const ImVec2 rsz = ImGui::CalcTextSize(regen_msg.c_str());
            const float rx = (screen_w - rsz.x) * 0.5f;
            const float ry = header_y + header_h + 8.0f;
            const ImVec2 rmin(rx - 12.0f, ry - 3.0f), rmax(rx + rsz.x + 10.0f, ry + rsz.y + 3.0f);
            draw->AddRectFilled(rmin, rmax, app::theme::kPanelU32, 2.0f);
            draw->AddRect(rmin, rmax, app::theme::kLineU32, 2.0f);
            draw->AddRectFilled(rmin, ImVec2(rmin.x + 3.0f, rmax.y), app::theme::kGoldU32, 0.0f);
            draw->AddText(ImVec2(rx, ry), app::theme::kGoldU32, regen_msg.c_str());
        }

        // Waiting for players: a match starts only with someone on each side.
        // Without this the player stood at the spawn thinking the game broke.
        {
            const uint8_t present = net::NetworkManager::Get().GetPresentMask();
            const bool dedicated_host = net::NetworkManager::Get().HostIsDedicated();
            unsigned team_count[2] = {0, 0}, total = 0;
            for (uint8_t i = 0; i < net::kMaxPlayers; ++i) {
                if (!(present & (1u << i)) || (i == 0 && dedicated_host)) continue;
                ++total;
                ++team_count[active_mode->GetTeam(i) & 1];
            }
            const bool teams = active_mode->IsTeamBased();
            const bool enough = teams ? (team_count[0] && team_count[1]) : total >= 2;
            const bool waiting = !enough && (phase == coop::pvp::MatchPhase::Idle ||
                                             phase == coop::pvp::MatchPhase::Playing);
            if (waiting) {
                const std::string title = app::Ui(phase == coop::pvp::MatchPhase::Idle
                                        ? "WAITING FOR OTHER PLAYERS TO START"
                                        : "WAITING FOR AN OPPONENT");
                char detail[160];
                if (teams) {
                    std::snprintf(detail, sizeof(detail), "%s %u  ·  %u %s  |  %s",
                                  active_mode->GetTeamName(0), team_count[0], team_count[1], active_mode->GetTeamName(1),
                                  app::Ui("the match starts with a player on each team", false).c_str());
                } else {
                    std::snprintf(detail, sizeof(detail), "%u / 2", total);
                }
                ImFont* font = ImGui::GetFont();
                const float title_size = ImGui::GetFontSize() * 1.15f;
                const ImVec2 title_sz = font->CalcTextSizeA(title_size, FLT_MAX, 0.0f, title.c_str());
                const ImVec2 detail_sz = ImGui::CalcTextSize(detail);
                // how to play, while there is time to read it
                char tips[224];
                std::snprintf(tips, sizeof(tips), "[%s] %s  ·  [%s] %s  ·  [%s] %s  ·  [%s] %s",
                              input::ActionKeys("armory").c_str(), app::Ui("ARMORY", false).c_str(),
                              input::ActionKeys("sprint").c_str(), app::Ui("Sprint", false).c_str(),
                              input::ActionKeys("scoreboard").c_str(), app::Ui("SCOREBOARD", false).c_str(),
                              input::ActionKeys("chat_all").c_str(), app::Ui("Chat", false).c_str());
                const ImVec2 tips_sz = ImGui::CalcTextSize(tips);
                const float box_w = std::max({title_sz.x, detail_sz.x, tips_sz.x}) + 36.0f;
                const float box_h = title_sz.y + detail_sz.y + tips_sz.y + 26.0f;
                const float box_x = (screen_w - box_w) * 0.5f;
                const float box_y = header_y + header_h + 36.0f; // under the score bar, clear of the crosshair
                const ImVec2 wmin(box_x, box_y), wmax(box_x + box_w, box_y + box_h);
                draw->AddRectFilled(wmin, wmax, app::theme::kPanelU32, 2.0f);
                draw->AddRect(wmin, wmax, app::theme::kLineU32, 2.0f);
                draw->AddRectFilled(wmin, ImVec2(wmin.x + 3.0f, wmax.y), app::theme::kGoldU32, 0.0f);
                draw->AddText(font, title_size, ImVec2((screen_w - title_sz.x) * 0.5f, box_y + 7.0f),
                              app::theme::kGoldU32, title.c_str());
                draw->AddText(ImVec2((screen_w - detail_sz.x) * 0.5f, box_y + 11.0f + title_sz.y),
                              IM_COL32(241, 239, 228, 240), detail);
                draw->AddText(ImVec2((screen_w - tips_sz.x) * 0.5f, box_y + 17.0f + title_sz.y + detail_sz.y),
                              IM_COL32(176, 181, 164, 225), tips);
            }
        }

        if (phase == coop::pvp::MatchPhase::Finished) {
            // Match Finished Card
            const bool abandoned = state.end == uint32_t(coop::pvp::MatchEnd::Abandoned);
            const std::string winner_str = active_mode->FormatWinnerText(state.winner, me);
            const std::string result = abandoned ? app::Ui("MATCH INTERRUPTED")
                                                 : state.winner == 0 ? app::Ui("MATCH DRAW")
                                                 : winner_str;

            const uint8_t pmask = net::NetworkManager::Get().GetPresentMask();
            const unsigned total_players = std::max(1, std::popcount(pmask));
            const unsigned ready_count = std::popcount(static_cast<uint8_t>(state.ready & pmask));
            const bool my_ready = (me < 8) && ((state.ready & (1u << me)) != 0);

            char banner_line[256];
            std::snprintf(banner_line, sizeof(banner_line), "%s  ·  [%s] %s (%u/%u%s)",
                          result.c_str(), input::ActionKeys("rematch").c_str(),
                          app::Ui("Ready for Rematch", false).c_str(),
                          ready_count, total_players,
                          my_ready ? (std::string(" · ") + app::Ui("YOU READY")).c_str() : "");

            const ImVec2 banner_sz = ImGui::CalcTextSize(banner_line);
            const float banner_x = (screen_w - banner_sz.x) * 0.5f;
            const float banner_y = header_y + header_h + 10.0f;
            const ImVec2 bmin(banner_x - 16.0f, banner_y - 5.0f), bmax(banner_x + banner_sz.x + 14.0f, banner_y + banner_sz.y + 5.0f);

            draw->AddRectFilled(bmin, bmax, app::theme::kPanelU32, 2.0f);
            draw->AddRect(bmin, bmax, app::theme::kLineU32, 2.0f);
            draw->AddRectFilled(bmin, ImVec2(bmin.x + 3.0f, bmax.y), app::theme::kGoldU32, 0.0f);
            draw->AddText(ImVec2(banner_x, banner_y), app::theme::kGoldU32, banner_line);

            if (input::ActionPressed("rematch")) coop::pvp::RequestRematch();
        }

        // Discrete Tactical Key Hints (Top Left)
        // the keys as bound in the settings, not the defaults
        char hints[224];
        const std::string score_key = input::ActionKeys("scoreboard"), armory_key = input::ActionKeys("armory");
        const std::string chat_key = input::ActionKeys("chat_all"), team_key = input::ActionKeys("chat_team");
        if (const uint32_t left = coop::pvp::ArmoryRemaining()) {
            std::snprintf(hints, sizeof(hints), "[%s] %s (%u s)  ·  [%s] %s  ·  [%s] %s  ·  [%s] %s",
                          armory_key.c_str(), app::Ui("ARMORY", false).c_str(), (left + 999) / 1000,
                          score_key.c_str(), app::Ui("SCOREBOARD", false).c_str(),
                          chat_key.c_str(), app::Ui("Chat", false).c_str(),
                          team_key.c_str(), app::Ui("Team chat", false).c_str());
        } else {
            std::snprintf(hints, sizeof(hints), "[%s] %s  ·  [%s] %s  ·  [%s] %s  ·  [%s] %s",
                          score_key.c_str(), app::Ui("SCOREBOARD", false).c_str(),
                          armory_key.c_str(), app::Ui("ARMORY", false).c_str(),
                          chat_key.c_str(), app::Ui("Chat", false).c_str(),
                          team_key.c_str(), app::Ui("Team chat", false).c_str());
        }
        const float hint_width=std::max(1.f,frame_w-32.f);
        const ImVec2 hint_size=ImGui::CalcTextSize(hints,nullptr,false,hint_width);
        const bool beside_header=hint_size.x+24.f<=header_x-frame_x;
        const float hint_y=beside_header?header_y+10.f:frame_y+frame_h-hint_size.y-12.f;
        draw->AddText(ImGui::GetFont(),ImGui::GetFontSize(),ImVec2(frame_x+16.f,hint_y),
                      IM_COL32(176,181,164,210),hints,nullptr,hint_width);

        // The armory prompt at the spawn, under the crosshair: players did not know
        // the shop is only open there and closes once they move.
        if (const uint32_t left = coop::pvp::ArmoryRemaining(); left && !coop::pvp::ChoosingLoadout() &&
                                                                 coop::pvp::Health(me) > 0) {
            char buy[160];
            std::snprintf(buy, sizeof(buy), "[%s] %s (%u s)",
                          armory_key.c_str(), app::Ui("Buy a weapon at spawn · closes when you move", false).c_str(),
                          (left + 999) / 1000);
            const ImVec2 buy_sz = ImGui::CalcTextSize(buy);
            const float buy_x = (screen_w - buy_sz.x) * 0.5f, buy_y = screen_h * 0.62f;
            const ImVec2 pmin(buy_x - 14.0f, buy_y - 5.0f), pmax(buy_x + buy_sz.x + 12.0f, buy_y + buy_sz.y + 5.0f);
            draw->AddRectFilled(pmin, pmax, app::theme::kPanelU32, 2.0f);
            draw->AddRect(pmin, pmax, app::theme::kLineU32, 2.0f);
            draw->AddRectFilled(pmin, ImVec2(pmin.x + 3.0f, pmax.y), app::theme::kGoldU32, 0.0f);
            draw->AddText(ImVec2(buy_x, buy_y), app::theme::kGoldU32, buy);
        }

        DrawPartnerTag(draw);
        DrawPvpHitVolumes(draw);
        coop::pvp::DrawKillFeed(draw);
        mp::killmark::Draw(draw);
        mp::match::DrawArenaWarning(draw);
        mp::audio::footsteps::Tick(ImGui::GetIO().DeltaTime);  // the other players' steps
        // Hit marker: four short strokes around the crosshair for each confirmed
        // hit, red for the head (HitFeedback had the data and nothing drew it).
        {
            bool headshot = false;
            uint32_t age = 0;
            constexpr uint32_t kMarkerMs = 260;
            if (mp::match::LastHit(&headshot, &age) && age < kMarkerMs) {
                const ImGuiIO& io = ImGui::GetIO();
                const float cx = io.DisplaySize.x * 0.5f, cy = io.DisplaySize.y * 0.5f;
                const float s = std::max(1.0f, io.DisplaySize.y / 720.0f);
                const uint8_t a = uint8_t(255.0f * (1.0f - float(age) / float(kMarkerMs)));
                const ImU32 col = headshot ? IM_COL32(255, 70, 60, a) : IM_COL32(255, 255, 255, a);
                const float r1 = 6.0f * s, r2 = 13.0f * s;
                for (int k = 0; k < 4; ++k) {
                    const float dx = (k & 1) ? 1.0f : -1.0f, dy = (k & 2) ? 1.0f : -1.0f;
                    draw->AddLine(ImVec2(cx + dx * r1, cy + dy * r1), ImVec2(cx + dx * r2, cy + dy * r2),
                                  IM_COL32(0, 0, 0, a), 3.5f * s);
                    draw->AddLine(ImVec2(cx + dx * r1, cy + dy * r1), ImVec2(cx + dx * r2, cy + dy * r2), col, 2.0f * s);
                }
            }
        }
        return;
    }

    auto& session = coop::Adapter::Get().Session();
    auto& world = coop::World::Get();
    auto& mission = coop::Mission::Get();

    const auto& objectives = mission.ReadObjectives();
    const char* phase = CoopPhaseName(session.GetPhase());

    // Co-op Campaign HUD Overlay (Cleanly anchored at top-left)
    float partner_y = frame_y + 16.0f;
    for (const auto& pl : net::NetworkManager::Get().GetPlayers()) {
        if (pl.id == net::NetworkManager::Get().GetLocalPlayerId() || !pl.active) continue;
        char line[128];
        std::snprintf(line, sizeof(line), "TEAMMATE: %s   %.0f HP", pl.name.c_str(), pl.state.health);
        draw->AddText(ImVec2(frame_x + 20.0f, partner_y), IM_COL32(120, 200, 255, 230), line);
        partner_y += 20.0f;
    }
    DrawPartnerTag(draw);

    const auto partner_objectives = mission.RemoteObjectives();
    char mission_line[160];
    std::snprintf(mission_line, sizeof(mission_line), "CO-OP %s   YOU %u/%u   PARTNER %u/%u%s", phase,
                  objectives.done, objectives.count, partner_objectives.done, partner_objectives.count,
                  mission.WaitingForPartner() ? "   [WAITING AT EXTRACTION]" : "");
    draw->AddText(ImVec2(frame_x + 20.0f, partner_y), IM_COL32(230, 210, 140, 230), mission_line);
    partner_y += 20.0f;

    const uint32_t unpaired = world.UnpairedCount() + mission.Unpaired();
    const uint32_t divergent = world.DivergentCount() + mission.Divergent() + session.GetDivergenceCount();
    if (unpaired || divergent) {
        char warn[128];
        std::snprintf(warn, sizeof(warn), "SYNC ALERT: UNPAIRED %u | DIVERGENT %u", unpaired, divergent);
        draw->AddText(ImVec2(frame_x + 20.0f, partner_y), IM_COL32(255, 120, 120, 240), warn);
    }
}

void MultiplayerManager::DrawScoreboard() {
    if (!coop::Adapter::Get().IsEnabled()) return;
    if (!IsInGame() || !net::NetworkManager::Get().IsConnected()) return;

    auto& net = net::NetworkManager::Get();
    const bool is_pvp = coop::pvp::Enabled();
    auto* active_mode = game::mp::ActiveMode();
    const bool is_tdm = is_pvp && active_mode->IsTeamBased();
    const auto state = is_pvp ? coop::pvp::MatchStatus() : coop::pvp::MatchState{};
    const auto phase = is_pvp ? coop::pvp::MatchPhase(state.phase) : coop::pvp::MatchPhase::Idle;
    const bool match_finished = is_pvp && (phase == coop::pvp::MatchPhase::Finished);

    // Show when TAB or Gamepad Back is held, or automatically when match ends
    // TAB in an open chat switches its channel: it does not open the scoreboard too
    const bool tab_held = !chat_open_ && (input::ActionDown("scoreboard") || ImGui::IsKeyDown(ImGuiKey_GamepadBack));
    if (!tab_held && !match_finished) return;

    // Do not obstruct the armory loadout menu if active unless TAB is explicitly held
    if (is_pvp && coop::pvp::ChoosingLoadout() && !tab_held) return;

    const auto* viewport = ImGui::GetMainViewport();
    if (!viewport) return;
    const ImVec2 center = viewport->GetWorkCenter();
    const float max_width = std::min(840.0f, viewport->WorkSize.x - 32.0f);

    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(max_width, 0.0f), ImGuiCond_Always);

    ImGui::PushStyleColor(ImGuiCol_WindowBg, app::theme::kPanel);
    ImGui::PushStyleColor(ImGuiCol_Border, app::theme::kLine);
    ImGui::PushStyleColor(ImGuiCol_Separator, app::theme::kLine);
    ImGui::PushStyleColor(ImGuiCol_Text, app::theme::kText);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f, 16.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 6.0f));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                                   ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_NoNav;

    if (ImGui::Begin("##ScoreboardOverlay", nullptr, flags)) {
        // Header line: Mode name, real active map name, server regen rule, and match timer
        const unsigned remaining_s = (state.remaining_ms + 999) / 1000;
        const std::string mode_title = is_pvp ? app::Ui(active_mode->DisplayName()) : app::Ui("CAMPAIGN CO-OP");
        const auto* active_map = game::mp::map::ActiveMap();
        const char* map_name = active_map ? active_map->name : "Veblensk City Street";

        ImGui::TextColored(app::theme::kGold, "%s", mode_title.c_str());
        ImGui::SameLine();
        ImGui::TextColored(app::theme::kMuted, "·  %s", map_name);
        if (is_tdm) {
            const bool regen = game::mp::match::HealthRegenerationEnabled();
            ImGui::SameLine();
            ImGui::TextColored(regen ? app::theme::kGold : app::theme::kMuted, "  ·  %s",
                               app::Ui(regen ? "REGEN ON" : "REGEN OFF").c_str());
        }

        if (is_pvp) {
            char time_str[80];
            if (phase == coop::pvp::MatchPhase::Finished) {
                std::snprintf(time_str, sizeof(time_str), "%s", app::Ui("MATCH FINISHED").c_str());
                ImGui::SameLine(std::max(0.0f, ImGui::GetWindowWidth() - ImGui::CalcTextSize(time_str).x - 24.0f));
                ImGui::TextColored(app::theme::kDanger, "%s", time_str);
            } else if (phase == coop::pvp::MatchPhase::Countdown) {
                std::snprintf(time_str, sizeof(time_str), "%s %u s", app::Ui("STARTING IN").c_str(), remaining_s);
                ImGui::SameLine(std::max(0.0f, ImGui::GetWindowWidth() - ImGui::CalcTextSize(time_str).x - 24.0f));
                ImGui::TextColored(app::theme::kGold, "%s", time_str);
            } else {
                std::snprintf(time_str, sizeof(time_str), "%s %02u:%02u  ·  %s %u",
                              app::Ui("TIME").c_str(), remaining_s / 60, remaining_s % 60,
                              app::Ui("LIMIT").c_str(), state.frag_limit);
                ImGui::SameLine(std::max(0.0f, ImGui::GetWindowWidth() - ImGui::CalcTextSize(time_str).x - 24.0f));
                ImGui::TextColored(app::theme::kText, "%s", time_str);
            }
        }

        ImGui::Separator();
        ImGui::Spacing();

        struct ScoreEntry {
            uint8_t id = 0;
            std::string name;
            bool is_local = false;
            bool active = false;
            float health = 100.0f;
            uint32_t kills = 0;
            uint32_t deaths = 0;
            float ping_ms = 0.0f;
            uint8_t team = 0; // 0: Black Ops, 1: Seventh Wave
        };

        const uint8_t local_id = net.GetLocalPlayerId();
        const std::string local_name = net.GetLocalPlayerName();
        const auto remote_players = net.GetPlayers();
        const uint8_t present_mask = net.GetPresentMask();

        std::vector<ScoreEntry> all_players;

        for (uint8_t slot = 0; slot < 8; ++slot) {
            const bool is_local = (slot == local_id);
            const bool in_mask = (present_mask & (1u << slot)) != 0;

            const net::RemotePlayer* remote_ptr = nullptr;
            for (const auto& rp : remote_players) {
                if (rp.id == slot && rp.active) {
                    remote_ptr = &rp;
                    break;
                }
            }

            // Player is present if it's the local player, in present mask, or in remote players
            if (!is_local && !in_mask && !remote_ptr) {
                continue;
            }
            // a dedicated host's slot 0 is nobody, on the host and on the guests
            if (slot == 0 && net.HostIsDedicated()) continue;

            ScoreEntry p;
            p.id = slot;
            p.is_local = is_local;
            p.active = true;
            p.team = is_pvp ? active_mode->GetTeam(slot) : 0;

            // Name
            const char* team_name = is_pvp ? active_mode->GetTeamName(p.team) : "Player";
            if (is_local) {
                if (!local_name.empty()) {
                    p.name = local_name;
                } else {
                    p.name = (slot == 0) ? (std::string(team_name) + " (Host)") :
                             (slot == 1) ? (std::string(team_name) + " (Guest)") :
                             (std::string(team_name) + " " + std::to_string(slot));
                }
            } else if (remote_ptr && !remote_ptr->name.empty()) {
                p.name = remote_ptr->name;
            } else {
                p.name = (slot == 0) ? (std::string(team_name) + " (Host)") :
                         (slot == 1) ? (std::string(team_name) + " (Guest)") :
                         (std::string(team_name) + " " + std::to_string(slot));
            }

            // Ping
            if (is_local) {
                p.ping_ms = (slot == 0 && net.GetMode() == net::NetMode::Host) ? 0.0f : net.GetPing();
            } else if (remote_ptr) {
                p.ping_ms = remote_ptr->ping_ms;
            } else {
                p.ping_ms = 0.0f;
            }

            // Health, Kills, Deaths
            if (is_pvp) {
                p.kills = coop::pvp::Kills(slot);
                p.deaths = coop::pvp::Deaths(slot);
                p.health = coop::pvp::Health(slot);
                if (is_local && p.health <= 0.0f && !coop::pvp::LocalDeathActive()) {
                    p.health = local_health_;
                }
            } else {
                p.kills = 0;
                p.deaths = 0;
                if (is_local) {
                    p.health = local_health_;
                } else if (remote_ptr && remote_ptr->has_state) {
                    p.health = std::clamp(remote_ptr->state.health, 0.0f, 100.0f);
                } else {
                    p.health = 100.0f;
                }
            }

            all_players.push_back(p);
        }

        // Catch any remote player whose slot might be outside 0..7
        for (const auto& rp : remote_players) {
            if (!rp.active || (rp.id == 0 && net.HostIsDedicated())) continue;
            bool already_added = false;
            for (const auto& existing : all_players) {
                if (existing.id == rp.id) {
                    already_added = true;
                    break;
                }
            }
            if (!already_added) {
                ScoreEntry p;
                p.id = rp.id;
                p.is_local = (rp.id == local_id);
                p.active = true;
                p.team = is_pvp ? active_mode->GetTeam(rp.id) : 0;
                p.name = !rp.name.empty() ? rp.name : ("Player " + std::to_string(rp.id));
                p.ping_ms = rp.ping_ms;
                p.kills = is_pvp ? coop::pvp::Kills(rp.id) : 0;
                p.deaths = is_pvp ? coop::pvp::Deaths(rp.id) : 0;
                p.health = is_pvp ? coop::pvp::Health(rp.id) : (rp.has_state ? std::clamp(rp.state.health, 0.0f, 100.0f) : 100.0f);
                all_players.push_back(p);
            }
        }

        if (is_tdm) {
            // Clean centered team score banner (Heading font, zero duplicate text)
            uint32_t sum0 = 0, sum1 = 0;
            for (const auto& p : all_players) {
                if (p.team == 0) sum0 += p.kills;
                else if (p.team == 1) sum1 += p.kills;
            }
            const int team0_score = std::max(state.frags[0], static_cast<int32_t>(sum0));
            const int team1_score = std::max(state.frags[1], static_cast<int32_t>(sum1));

            const float content_w = ImGui::GetContentRegionAvail().x;
            char score_center[32];
            std::snprintf(score_center, sizeof(score_center), "%d  :  %d", team0_score, team1_score);
            ImGui::PushFont(app::fonts::Heading());
            const float score_w = ImGui::CalcTextSize(score_center).x;
            const float center_x = ImGui::GetCursorPosX() + (content_w - score_w) * 0.5f;
            const char* name0 = active_mode->GetTeamName(0);
            const char* name1 = active_mode->GetTeamName(1);
            const float n0_w = ImGui::CalcTextSize(name0).x;

            ImGui::SetCursorPosX(std::max(0.0f, center_x - n0_w - 18.0f));
            ImGui::TextColored(app::theme::kAlly, "%s", name0);
            ImGui::SameLine(std::max(0.0f, center_x));
            ImGui::TextColored(app::theme::kGold, "%d", team0_score);
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::TextColored(app::theme::kMuted, "  :  ");
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::TextColored(app::theme::kText, "%d", team1_score);
            ImGui::SameLine(0.0f, 18.0f);
            ImGui::TextColored(app::theme::kDanger, "%s", name1);
            ImGui::PopFont();

            ImGui::Spacing();

            const std::string col_player = app::Ui("PLAYER");
            const std::string col_kills = app::Ui("KILLS");
            const std::string col_deaths = app::Ui("DEATHS");
            const std::string col_status = app::Ui("STATUS");
            const std::string col_ping = app::Ui("PING");
            const std::string str_dead = app::Ui("DEAD");
            const std::string str_alive = app::Ui("ALIVE");
            const std::string str_you = app::Ui("YOU");
            const std::string str_host = app::Ui("HOST");

            auto draw_team_table = [&](int team_index, const char* team_name, const ImVec4& team_color) {
                std::vector<ScoreEntry> team_players;
                for (const auto& p : all_players) {
                    if (p.team == team_index) {
                        team_players.push_back(p);
                    }
                }

                ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(team_color.x * 0.22f, team_color.y * 0.22f, team_color.z * 0.22f, 0.55f));
                ImGui::TextColored(team_color, "%s", team_name);
                ImGui::SameLine();
                ImGui::TextColored(app::theme::kMuted, "· %zu", team_players.size());

                if (team_players.empty()) {
                    ImGui::TextColored(app::theme::kMuted, "  %s", app::Ui("Empty", false).c_str());
                    ImGui::PopStyleColor();
                    ImGui::Spacing();
                    return;
                }

                std::sort(team_players.begin(), team_players.end(), [](const ScoreEntry& a, const ScoreEntry& b) {
                    if (a.kills != b.kills) return a.kills > b.kills;
                    return a.deaths < b.deaths;
                });

                if (ImGui::BeginTable(team_index == 0 ? "##team0_table" : "##team1_table", 6,
                                      ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn(col_player.c_str(), ImGuiTableColumnFlags_WidthStretch, 2.2f);
                    ImGui::TableSetupColumn(col_kills.c_str(), ImGuiTableColumnFlags_WidthFixed, 78.0f);
                    ImGui::TableSetupColumn(col_deaths.c_str(), ImGuiTableColumnFlags_WidthFixed, 68.0f);
                    ImGui::TableSetupColumn("K/D", ImGuiTableColumnFlags_WidthFixed, 60.0f);
                    ImGui::TableSetupColumn(col_status.c_str(), ImGuiTableColumnFlags_WidthFixed, 95.0f);
                    ImGui::TableSetupColumn(col_ping.c_str(), ImGuiTableColumnFlags_WidthFixed, 65.0f);
                    ImGui::TableHeadersRow();

                    for (const auto& player : team_players) {
                        ImGui::TableNextRow();
                        if (player.is_local) {
                            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(52, 60, 44, 150));
                        }

                        // Column 0: Player (nicknames are never translated)
                        ImGui::TableNextColumn();
                        if (player.is_local) {
                            ImGui::TextColored(app::theme::kGold, "> %s (%s)", player.name.c_str(), str_you.c_str());
                        } else {
                            ImGui::Text("%s", player.name.c_str());
                        }

                        // Column 1: Kills
                        ImGui::TableNextColumn();
                        ImGui::Text("%u", player.kills);

                        // Column 2: Deaths
                        ImGui::TableNextColumn();
                        ImGui::Text("%u", player.deaths);

                        // Column 3: K/D
                        ImGui::TableNextColumn();
                        const float kd = player.deaths == 0 ? static_cast<float>(player.kills) : (static_cast<float>(player.kills) / static_cast<float>(player.deaths));
                        ImGui::Text("%.2f", kd);

                        // Column 4: Status
                        ImGui::TableNextColumn();
                        // an enemy's health is not shown: on TAB it told everyone who to finish
                        if (player.health <= 0.0f) {
                            ImGui::TextColored(app::theme::kDanger, "%s", str_dead.c_str());
                        } else if (player.is_local || active_mode->IsTeammate(local_id, player.id)) {
                            ImGui::TextColored(app::theme::kAlly, "%.0f HP", player.health);
                        } else {
                            ImGui::TextColored(app::theme::kMuted, "%s", str_alive.c_str());
                        }

                        // Column 5: Ping
                        ImGui::TableNextColumn();
                        if (player.id == 0 && net.GetMode() == net::NetMode::Host) {
                            ImGui::TextColored(app::theme::kMuted, "%s", str_host.c_str());
                        } else {
                            ImGui::Text("%.0f ms", player.ping_ms);
                        }
                    }
                    ImGui::EndTable();
                }
                ImGui::PopStyleColor();
                ImGui::Spacing();
            };

            draw_team_table(0, active_mode->GetTeamName(0), app::theme::kAlly);
            draw_team_table(1, active_mode->GetTeamName(1), app::theme::kDanger);
        } else if (is_pvp) {
            // FFA Deathmatch Table
            const std::string col_player = app::Ui("PLAYER");
            const std::string col_kills = app::Ui("KILLS");
            const std::string col_deaths = app::Ui("DEATHS");
            const std::string col_status = app::Ui("STATUS");
            const std::string col_ping = app::Ui("PING");
            if (ImGui::BeginTable("##ffa_table", 6,
                                  ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn(col_player.c_str(), ImGuiTableColumnFlags_WidthStretch, 2.2f);
                ImGui::TableSetupColumn(col_kills.c_str(), ImGuiTableColumnFlags_WidthFixed, 78.0f);
                ImGui::TableSetupColumn(col_deaths.c_str(), ImGuiTableColumnFlags_WidthFixed, 68.0f);
                ImGui::TableSetupColumn("K/D", ImGuiTableColumnFlags_WidthFixed, 60.0f);
                ImGui::TableSetupColumn(col_status.c_str(), ImGuiTableColumnFlags_WidthFixed, 95.0f);
                ImGui::TableSetupColumn(col_ping.c_str(), ImGuiTableColumnFlags_WidthFixed, 65.0f);
                ImGui::TableHeadersRow();

                auto ffa_players = all_players;
                std::sort(ffa_players.begin(), ffa_players.end(), [](const ScoreEntry& a, const ScoreEntry& b) {
                    if (a.kills != b.kills) return a.kills > b.kills;
                    return a.deaths < b.deaths;
                });

                for (const auto& player : ffa_players) {
                    ImGui::TableNextRow();
                    if (player.is_local) {
                        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(52, 60, 44, 150));
                    }
                    ImGui::TableNextColumn();
                    if (player.is_local) {
                        ImGui::TextColored(app::theme::kGold, "> %s (%s)", player.name.c_str(), app::Ui("YOU").c_str());
                    } else {
                        ImGui::Text("%s", player.name.c_str());
                    }
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", player.kills);
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", player.deaths);
                    ImGui::TableNextColumn();
                    const float kd = player.deaths == 0 ? static_cast<float>(player.kills) : (static_cast<float>(player.kills) / static_cast<float>(player.deaths));
                    ImGui::Text("%.2f", kd);
                    ImGui::TableNextColumn();
                    if (player.health <= 0.0f) {
                        ImGui::TextColored(app::theme::kDanger, "%s", app::Ui("DEAD").c_str());
                    } else if (player.is_local) {
                        ImGui::TextColored(app::theme::kAlly, "%.0f HP", player.health);
                    } else {
                        ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("ALIVE").c_str());
                    }
                    ImGui::TableNextColumn();
                    if (player.id == 0 && net.GetMode() == net::NetMode::Host) {
                        ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("HOST").c_str());
                    } else {
                        ImGui::Text("%.0f ms", player.ping_ms);
                    }
                }
                ImGui::EndTable();
            }
            ImGui::Spacing();
        } else {
            ImGui::TextColored(app::theme::kGold, "%s", app::Ui("MULTIPLAYER").c_str());
            ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("Waiting for match start...", false).c_str());
            ImGui::Spacing();
        }

        if (match_finished) {
            ImGui::Separator();
            ImGui::Spacing();
            const bool abandoned = state.end == uint32_t(coop::pvp::MatchEnd::Abandoned);
            const std::string winner_text = active_mode->FormatWinnerText(state.winner, net.GetLocalPlayerId());
            const std::string outcome = abandoned ? app::Ui("MATCH INTERRUPTED") :
                                        state.winner == 0 ? app::Ui("MATCH DRAW") :
                                        winner_text;

            const ImVec4 outcome_col = state.winner == 0 ? app::theme::kText :
                                       (is_tdm && state.winner == 1) ? app::theme::kAlly :
                                       (is_tdm && state.winner == 2) ? app::theme::kDanger :
                                       app::theme::kGold;

            ImGui::TextColored(outcome_col, "%s", outcome.c_str());
            ImGui::SameLine();
            ImGui::TextColored(app::theme::kMuted, "(%s)",
                               app::Ui(abandoned ? "connection failure" :
                                       (state.end == uint32_t(coop::pvp::MatchEnd::FragLimit) ? "frag limit reached" : "time expired"), false).c_str());

            const uint8_t me = net.GetLocalPlayerId();
            const bool my_ready = (me < 8) && ((state.ready & (1u << me)) != 0);
            const bool opp_ready = (state.ready & ~(1u << me)) != 0;

            ImGui::TextColored(app::theme::kGold, "[%s] %s",
                               input::ActionKeys("rematch").c_str(), app::Ui("Ready for Rematch", false).c_str());
            ImGui::SameLine();
            ImGui::TextColored(app::theme::kMuted, "(%s: %s · %s: %s)",
                               app::Ui("YOU", false).c_str(), app::Ui(my_ready ? "READY" : "WAITING").c_str(),
                               app::Ui("PARTNER", false).c_str(), app::Ui(opp_ready ? "READY" : "WAITING").c_str());
            if (input::ActionPressed("rematch")) coop::pvp::RequestRematch();
            ImGui::Spacing();
        }

        // Minimal single-line footer (no raw gateway URL clutter)
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::TextColored(app::theme::kMuted, "[%s] %s  ·  [%s] %s  ·  [%s] %s  ·  [F10] Menu",
                           input::ActionKeys("armory").c_str(), app::Ui("ARMORY", false).c_str(),
                           input::ActionKeys("chat_all").c_str(), app::Ui("Chat", false).c_str(),
                           input::ActionKeys("chat_team").c_str(), app::Ui("Team chat", false).c_str());
    }
    ImGui::End();

    ImGui::PopStyleVar(5);
    ImGui::PopStyleColor(4);
}

// The multiplayer / server page of the menu: the player's choice between hosting/joining a
// P2P LAN match (DrawLegacyPanel, below) and connecting to a dedicated TDM server (tdm::menu) -
// both available in the same running game, not an either/or picked at launch. tdm::runtime and
// tdm::native_session are process roles, not player choices: a build launched as the dedicated
// server or its bootstrap probe only ever shows that, never this picker.
void MultiplayerManager::DrawImGuiMenu() {
    if (tdm::runtime::Enabled()) {tdm::runtime::DrawServerMenu();return;}
    if (tdm::native_session::Enabled()) {
        ImGui::TextUnformatted("TDM bootstrap probe: legacy networking disabled");
        return;
    }
    if (tdm::menu::Enabled()) {
        if (ImGui::BeginTabBar("mp_mode_tabs")) {
            // joining comes first: almost everyone plays on a server
            if (ImGui::BeginTabItem("Play online")) {
                tdm::menu::Draw();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Host a game")) {
                DrawLegacyPanel();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        return;
    }
    DrawLegacyPanel();
}

void MultiplayerManager::DrawLegacyPanel() {
    auto& net = net::NetworkManager::Get();
    const bool connected_client = (net.GetMode() == net::NetMode::Client);
    const bool hosting_server = (net.GetMode() == net::NetMode::Host);
    const bool net_active = net.IsConnected() || hosting_server;

#ifdef BLACK_WEB_MULTIPLAYER
    // Clean, scannable web multiplayer screen: live server status card, nickname, one clear action.
    if (connected_client) {
        const auto info = GetWebServerInfo();
        const auto match = mp::match::MatchStatus();
        const auto* map = mp::map::ActiveMap();
        const auto* mode = mp::ActiveMode();
        const auto players = net.GetPlayers();
        const uint8_t local_id = net.GetLocalPlayerId();
        const uint8_t local_team = mode ? mode->GetTeam(local_id) : 0;
        const bool regen = mp::match::HealthRegenerationEnabled();

        int active_count = 0;
        for (const auto& pl : players) {
            if (pl.active && !(net.IsDedicated() && pl.id == 0)) ++active_count;
        }
        const int max_players = info.max_players ? int(info.max_players) : (net.IsDedicated() ? 7 : 8);
        const std::string server_title = !info.name.empty() ? info.name : app::Ui("TEAM DEATHMATCH", false);

        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->ChannelsSplit(2);
        draw->ChannelsSetCurrent(1);
        const ImVec2 card_min = ImGui::GetCursorScreenPos();
        ImGui::BeginGroup();
        ImGui::Indent(16.0f);
        ImGui::Dummy(ImVec2(0, 6.0f));

        const ImVec2 dot_p = ImGui::GetCursorScreenPos();
        app::theme::DrawStatusDot(draw, ImVec2(dot_p.x + 5.0f, dot_p.y + ImGui::GetFontSize() * 0.65f),
                                  4.5f, net.IsConnected() ? app::theme::kOnlineU32 : app::theme::kGoldU32);
        ImGui::Dummy(ImVec2(14.0f, 0.0f));
        ImGui::SameLine();
        ImGui::PushFont(app::fonts::Heading());
        ImGui::TextColored(app::theme::kText, "%s", server_title.c_str());
        ImGui::PopFont();

        const char* status_text = !net.IsConnected() ? "CONNECTING..."
                                : (match.phase == 2) ? "IN MATCH"
                                : (match.phase == 1) ? "PREPARING..."
                                : (match.phase == 3) ? "RESULTS"
                                : "WAITING FOR PLAYERS";
        ImGui::TextColored(net.IsConnected() ? app::theme::kOnline : app::theme::kGold, "%s",
                           app::Ui(status_text, false).c_str());
        ImGui::SameLine();
        ImGui::TextColored(app::theme::kMuted, "  ·  %s  ·  %d / %d %s  ·  %.0f ms  ·  %s",
                           map ? map->name : "TDM",
                           active_count, max_players, app::Ui("PLAYERS", false).c_str(),
                           net.GetPing(),
                           app::Ui(regen ? "REGEN ON" : "REGEN OFF", false).c_str());

        ImGui::Dummy(ImVec2(0, 6.0f));
        ImGui::Unindent(16.0f);
        ImGui::EndGroup();
        const ImVec2 card_max(card_min.x + ImGui::GetContentRegionAvail().x, ImGui::GetItemRectMax().y + 2.0f);
        draw->ChannelsSetCurrent(0);
        app::theme::DrawAccentCardFrame(draw, card_min, card_max,
                                        net.IsConnected() ? app::theme::kOnlineU32 : app::theme::kGoldU32);
        draw->ChannelsMerge();

        ImGui::Dummy(ImVec2(0, 10.0f));

        int t0 = 0, t1 = 0;
        const bool can_switch = mp::match::CanLocalSwitchTeam(&t0, &t1);
        if (ImGui::BeginTable("##mp_live_teams", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV)) {
            ImGui::TableNextRow();
            for (uint8_t team = 0; team < 2; ++team) {
                ImGui::TableNextColumn();
                const ImVec4 col = (team == 0) ? app::theme::kAlly : app::theme::kDanger;
                const char* tname = mode ? mode->GetTeamName(team) : (team == 0 ? "Black Ops" : "Seventh Wave");
                ImGui::TextColored(col, "%s (%d)", tname, team == 0 ? t0 : t1);
                ImGui::Separator();
                int shown = 0;
                for (const auto& pl : players) {
                    if (!pl.active || (net.IsDedicated() && pl.id == 0)) continue;
                    const uint8_t pt = mode ? mode->GetTeam(pl.id) : (pl.id & 1u);
                    if (pt != team) continue;
                    const bool is_me = (pl.id == local_id);
                    ImGui::TextColored(is_me ? app::theme::kGold : app::theme::kText, "%s%s",
                                       pl.name.c_str(), is_me ? " *" : "");
                    ++shown;
                }
                if (!shown) ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("Empty", false).c_str());
            }
            ImGui::EndTable();
        }

        ImGui::Dummy(ImVec2(0, 10.0f));
        const char* switch_label = (local_team == 0) ? "SWITCH TO SEVENTH WAVE" : "SWITCH TO BLACK OPS";
        ImGui::BeginDisabled(!can_switch);
        if (ImGui::Button(app::Ui(switch_label, false).c_str(), ImVec2(0, ImGui::GetFrameHeight() * 1.15f))) {
            mp::match::RequestTeamSwitch();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (app::theme::DangerButton(app::Ui("LEAVE MATCH", false).c_str(), ImVec2(0, ImGui::GetFrameHeight() * 1.15f))) {
            TeardownMultiplayerSession();
            RequestReturnToFrontEnd();
            direct_join_error_.clear();
        }
        if (!can_switch && mode && mode->IsTeamBased() && net.IsConnected()) {
            ImGui::TextColored(app::theme::kMuted, "%s (%d × %d)",
                               app::Ui("Switch blocked to keep teams balanced.", false).c_str(), t0, t1);
        }

        ImGui::Dummy(ImVec2(0, 8.0f));
        if (ImGui::CollapsingHeader(app::Ui("Match chat", false).c_str())) {
            if (ImGui::BeginChild("lobby_chat_history", ImVec2(0, 110.0f), ImGuiChildFlags_Border, ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
                const auto chat_msgs = net.GetChatMessages();
                if (chat_msgs.empty()) {
                    ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("Waiting for players to connect...", false).c_str());
                } else {
                    for (const auto& msg : chat_msgs) {
                        ImGui::TextColored(msg.is_local ? app::theme::kGold : app::theme::kAlly, "%s:", msg.sender_name.c_str());
                        ImGui::SameLine();
                        ImGui::TextWrapped("%s", msg.message.c_str());
                    }
                    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) ImGui::SetScrollHereY(1.0f);
                }
            }
            ImGui::EndChild();
            ImGui::BeginDisabled(!net_active);
            const float send_w = std::max(72.0f, ImGui::CalcTextSize(app::Ui("Send", false).c_str()).x + 24.0f);
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - send_w - ImGui::GetStyle().ItemSpacing.x);
            bool chat_submitted = ImGui::InputText("##chat_text", chat_buffer_, sizeof(chat_buffer_), ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            if (ImGui::Button(app::Ui("Send", false).c_str(), ImVec2(send_w, 0)) || chat_submitted) {
                if (chat_buffer_[0]) {
                    net.SendChatMessage(chat_buffer_);
                    chat_buffer_[0] = '\0';
                }
            }
            ImGui::EndDisabled();
        }
        return;
    }

    // Disconnected web view: clean server status card + nickname + Join button + collapsible advanced.
    const auto info = GetWebServerInfo();
    const ImU32 status_accent = !info.probed ? app::theme::kGoldU32
                              : info.online ? app::theme::kOnlineU32
                              : app::theme::kDangerU32;

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->ChannelsSplit(2);
    draw->ChannelsSetCurrent(1);
    const ImVec2 card_min = ImGui::GetCursorScreenPos();
    const float card_w = ImGui::GetContentRegionAvail().x;
    ImGui::BeginGroup();
    ImGui::Indent(16.0f);
    ImGui::Dummy(ImVec2(0, 8.0f));

    const ImVec2 dot_pos = ImGui::GetCursorScreenPos();
    app::theme::DrawStatusDot(draw, ImVec2(dot_pos.x + 5.0f, dot_pos.y + ImGui::GetFontSize() * 0.65f),
                              4.5f, status_accent);
    ImGui::Dummy(ImVec2(14.0f, 0.0f));
    ImGui::SameLine();
    ImGui::PushFont(app::fonts::Heading());
    const std::string title = (info.online && !info.name.empty()) ? info.name : app::Ui("TEAM DEATHMATCH", false);
    ImGui::TextColored(app::theme::kText, "%s", title.c_str());
    ImGui::PopFont();

    const std::string refresh_label = app::Ui("REFRESH", false);
    const float refresh_w = std::max(84.0f, ImGui::CalcTextSize(refresh_label.c_str()).x + 22.0f);
    const float refresh_x = card_w - refresh_w - 14.0f;
    if (refresh_x > ImGui::GetCursorPosX() + 10.0f) {
        ImGui::SameLine(refresh_x);
        if (ImGui::Button(refresh_label.c_str(), ImVec2(refresh_w, 0))) {
            EM_ASM({self.postMessage({type:'native-probe-server',address:UTF8ToString($0)});}, ip_buffer_);
        }
    }

    ImGui::Dummy(ImVec2(0, 4.0f));
    if (info.online) {
        if (ImGui::BeginTable("##srv_metrics", 4, ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("STATUS", false).c_str());
            ImGui::TextColored(app::theme::kOnline, "%s", app::Ui("ONLINE", false).c_str());

            ImGui::TableNextColumn();
            ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("MAP", false).c_str());
            ImGui::TextColored(app::theme::kText, "%s", info.map.empty() ? "Veblensk" : info.map.c_str());

            ImGui::TableNextColumn();
            ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("PLAYERS", false).c_str());
            ImGui::TextColored(app::theme::kGold, "%u / %u", info.players, info.max_players ? info.max_players : 7u);

            ImGui::TableNextColumn();
            ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("PING", false).c_str());
            ImGui::TextColored(app::theme::kText, "%u ms", info.ping_ms);
            ImGui::EndTable();
        }
        if (info.flags & net::kInfoPassword) {
            ImGui::TextColored(app::theme::kGold, "%s", app::Ui("PASSWORD REQUIRED", false).c_str());
        }
    } else if (!info.probed) {
        ImGui::TextColored(app::theme::kGold, "%s", app::Ui("CHECKING...", false).c_str());
    } else {
        ImGui::TextColored(app::theme::kDanger, "%s", app::Ui("Server offline or unreachable", false).c_str());
    }

    ImGui::Dummy(ImVec2(0, 8.0f));
    ImGui::Unindent(16.0f);
    ImGui::EndGroup();
    const ImVec2 card_max(card_min.x + card_w, ImGui::GetItemRectMax().y + 2.0f);
    draw->ChannelsSetCurrent(0);
    app::theme::DrawAccentCardFrame(draw, card_min, card_max, status_accent);
    draw->ChannelsMerge();

    ImGui::Dummy(ImVec2(0, 12.0f));
    const float full_w = ImGui::GetContentRegionAvail().x;
    const float join_h = std::max(44.0f, ImGui::GetFrameHeight() * 1.35f);
    ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("NICKNAME", false).c_str());
    ImGui::SetNextItemWidth(full_w);
    if (ImGui::InputText("##Player Name", name_buffer_, sizeof(name_buffer_))) {
        net.SetLocalPlayerName(name_buffer_);
        Opt().player_name = name_buffer_;
        app::Save();
    }

    ImGui::Dummy(ImVec2(0, 8.0f));
    if (app::theme::PrimaryButton(app::Ui("JOIN MATCH", false).c_str(), ImVec2(full_w, join_h))) {
        ConnectDirect(ip_buffer_, static_cast<uint16_t>(port_));
    }

    if (!direct_join_error_.empty()) {
        ImGui::Spacing();
        ImGui::TextColored(app::theme::kDanger, "%s", direct_join_error_.c_str());
    }

    ImGui::Dummy(ImVec2(0, 10.0f));
    if (ImGui::CollapsingHeader(app::Ui("ADVANCED CONNECTION", false).c_str())) {
        ImGui::Dummy(ImVec2(0, 4.0f));
        ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("SERVER ADDRESS", false).c_str());
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputText("##bridge", ip_buffer_, sizeof(ip_buffer_))) {
            Opt().last_server = std::string(ip_buffer_) + ":" + std::to_string(port_);
            app::Save();
        }
        ImGui::Spacing();
        ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("PASSWORD (OPTIONAL)", false).c_str());
        ImGui::SetNextItemWidth(std::min(280.0f, ImGui::GetContentRegionAvail().x));
        ImGui::InputText("##PasswordDirect", password_buffer_, sizeof(password_buffer_), ImGuiInputTextFlags_Password);
    }
    return;
#else
    ImGui::PushFont(app::fonts::Heading());
    ImGui::TextColored(app::theme::kText, "%s", app::Ui("MULTIPLAYER", false).c_str());
    ImGui::PopFont();
    ImGui::TextColored(app::theme::kMuted, "Team Deathmatch  ·  %s", mp::map::ActiveMap()->name);
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::InputText(app::Ui("NICKNAME", false).c_str(), name_buffer_, sizeof(name_buffer_))) {
        net.SetLocalPlayerName(name_buffer_);
    }
    ImGui::Spacing();

    // Connection Status Banner
    if (hosting_server) {
        size_t active_clients = 0;
        const auto players = net.GetPlayers();
        for (const auto& pl : players) {
            if (pl.id != 0 && pl.active) ++active_clients;
        }
        ImGui::TextColored(app::theme::kOnline, "STATUS: HOSTING SERVER (Port %u | %zu Client%s)",
                           net.GetPort(), active_clients, active_clients == 1 ? "" : "s");
        ImGui::SameLine();
        if (app::theme::DangerButton("Stop Server", ImVec2(120, 0))) {
            TeardownMultiplayerSession();
            direct_join_error_.clear();
        }
        if (!IsInGame()) {
            ImGui::SameLine();
            if (app::theme::PrimaryButton("Launch Match", ImVec2(160, 0))) {
                ApplyHostMatchSettings();
                coop::Adapter::Get().StartMission();
                RequestDirectMapLaunch();
            }
        }
    } else if (connected_client) {
        if (net.IsConnected()) {
            ImGui::TextColored(app::theme::kOnline, "STATUS: CONNECTED to %s (%.0f ms)",
                               net.GetServerAddress().c_str(), net.GetPing());
        } else {
            ImGui::TextColored(app::theme::kGold, "STATUS: CONNECTING to %s:%d...", ip_buffer_, port_);
        }
        ImGui::SameLine();
        if (app::theme::DangerButton(app::Ui("LEAVE MATCH", false).c_str())) {
            TeardownMultiplayerSession();
            direct_join_error_.clear();
        }
    } else {
        ImGui::TextColored(app::theme::kMuted, "STATUS: %s", app::Ui("OFFLINE", false).c_str());
        if (!direct_join_error_.empty())
            ImGui::TextColored(app::theme::kDanger, "%s", direct_join_error_.c_str());
    }

    if (net_active && mp::ActiveMode() && mp::ActiveMode()->IsTeamBased() && !(net.IsDedicated() && net.GetLocalPlayerId() == 0)) {
        int t0 = 0, t1 = 0;
        const bool can_switch = mp::match::CanLocalSwitchTeam(&t0, &t1);
        const uint8_t local_team = mp::ActiveMode()->GetTeam(net.GetLocalPlayerId());
        const char* switch_label = (local_team == 0) ? "SWITCH TO SEVENTH WAVE" : "SWITCH TO BLACK OPS";
        ImGui::Spacing();
        ImGui::BeginDisabled(!can_switch);
        if (ImGui::Button(app::Ui(switch_label, false).c_str())) {
            mp::match::RequestTeamSwitch();
        }
        ImGui::EndDisabled();
        if (!can_switch) {
            ImGui::SameLine();
            ImGui::TextColored(app::theme::kMuted, "%s (%d × %d)",
                               app::Ui("Switch blocked to keep teams balanced.", false).c_str(), t0, t1);
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const bool host_only = tdm::menu::Enabled();
    if (!host_only) {
        ImGui::TextColored(app::theme::kGold, "LAN SERVER BROWSER");
        ImGui::SameLine();
        if (ImGui::Button(app::Ui("REFRESH", false).c_str())) RefreshServerList();
        ImGui::SameLine();
        ImGui::TextColored(app::theme::kMuted, "(UDP %u)", Opt().discovery_port);
        ImGui::Spacing();

        const float table_height = 140.0f;
        if (ImGui::BeginTable("lan_servers_table", 6,
                              ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY,
                              ImVec2(0, table_height))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Server Name", ImGuiTableColumnFlags_WidthStretch, 2.2f);
            ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthStretch, 1.8f);
            ImGui::TableSetupColumn("Map", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Players", ImGuiTableColumnFlags_WidthStretch, 0.8f);
            ImGui::TableSetupColumn("Ping", ImGuiTableColumnFlags_WidthStretch, 0.7f);
            ImGui::TableHeadersRow();

            for (size_t i = 0; i < discovered_servers_.size(); ++i) {
                const auto& s = discovered_servers_[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const bool selected = (selected_server_index_ == static_cast<int>(i));
                if (ImGui::Selectable(s.metadata.name.c_str(), selected, ImGuiSelectableFlags_SpanAllColumns)) {
                    selected_server_index_ = static_cast<int>(i);
                    std::strncpy(ip_buffer_, s.endpoint.address.c_str(), sizeof(ip_buffer_) - 1);
                    ip_buffer_[sizeof(ip_buffer_) - 1] = '\0';
                    port_ = s.metadata.game_port ? s.metadata.game_port : s.endpoint.port;
                }
                ImGui::TableNextColumn();
                ImGui::Text("%s:%u", s.endpoint.address.c_str(), s.metadata.game_port ? s.metadata.game_port : s.endpoint.port);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(net::tdm::MapName(s.metadata.map));
                ImGui::TableNextColumn();
                ImGui::TextUnformatted("TDM 4v4");
                ImGui::TableNextColumn();
                ImGui::Text("%u / %u", s.metadata.players, s.metadata.capacity);
                ImGui::TableNextColumn();
                if (s.expired) ImGui::TextDisabled("Lost");
                else ImGui::Text("%u ms", s.ping_ms);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        const bool can_join = (selected_server_index_ >= 0 &&
            selected_server_index_ < static_cast<int>(discovered_servers_.size()) &&
            net.GetMode() == net::NetMode::Offline);
        ImGui::BeginDisabled(!can_join);
        if (app::theme::PrimaryButton(app::Ui("JOIN MATCH", false).c_str(), ImVec2(220, 0))) {
            const auto& s = discovered_servers_[selected_server_index_];
            const uint16_t join_port = s.metadata.game_port ? s.metadata.game_port : s.endpoint.port;
            ::coop::RequestStop();
            coop::Adapter::Get().Enable(net::coop::GameMode::Tdm);
            net.SetLocalPlayerName(name_buffer_);
            direct_join_error_.clear();
            if (!net.ConnectTo(s.endpoint.address.c_str(), join_port, password_buffer_)) {
                TeardownMultiplayerSession();
                direct_join_error_ = "Invalid address: " + s.endpoint.address;
            } else {
                RequestDirectMapLaunch();
            }
        }
        ImGui::EndDisabled();
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
    }

    if (ImGui::BeginTable("direct_and_host", host_only ? 1 : 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableNextRow();
        if (!host_only) {
            ImGui::TableNextColumn();
            ImGui::TextColored(app::theme::kGold, "DIRECT CONNECT");
            ImGui::SetNextItemWidth(170.0f);
            ImGui::InputText("Server IP", ip_buffer_, sizeof(ip_buffer_));
            ImGui::SetNextItemWidth(110.0f);
            ImGui::InputInt("Game Port##direct", &port_);
            if (port_ < 1024) port_ = 1024;
            if (port_ > 65535) port_ = 65535;
            ImGui::SetNextItemWidth(170.0f);
            ImGui::InputText("Password##direct", password_buffer_, sizeof(password_buffer_), ImGuiInputTextFlags_Password);
            ImGui::BeginDisabled(net.GetMode() != net::NetMode::Offline);
            if (app::theme::PrimaryButton(app::Ui("JOIN MATCH", false).c_str(), ImVec2(-1, 36))) {
                ConnectDirect(ip_buffer_, static_cast<uint16_t>(port_));
            }
            ImGui::EndDisabled();
        }
        ImGui::TableNextColumn();
        ImGui::TextColored(app::theme::kGold, "HOST SERVER");
        ImGui::SetNextItemWidth(180.0f);
        ImGui::InputText("Server Name", host_name_buffer_, sizeof(host_name_buffer_));
        ImGui::SetNextItemWidth(110.0f);
        ImGui::InputInt("Host Port##host", &host_port_);
        if (host_port_ < 1024) host_port_ = 1024;
        if (host_port_ > 65535) host_port_ = 65535;
        ImGui::BeginDisabled(net.GetMode() == net::NetMode::Client);
        ImGui::SetNextItemWidth(140.0f);
        if (ImGui::SliderInt("Starting Grenades##host_grenades", &host_starting_grenades_, 0, 9)) ApplyHostMatchSettings();
        ImGui::SetNextItemWidth(110.0f);
        if (ImGui::InputInt("Frag Limit##host_frags", &host_frag_limit_, 5, 10)) ApplyHostMatchSettings();
        ImGui::SetNextItemWidth(110.0f);
        if (ImGui::InputInt("Time Limit (min)##host_time", &host_time_limit_min_, 1, 5)) ApplyHostMatchSettings();
        ImGui::EndDisabled();
        ImGui::BeginDisabled(net.GetMode() != net::NetMode::Offline);
        if (app::theme::PrimaryButton("Start Server & Play", ImVec2(190, 0))) {
            ApplyHostMatchSettings();
            ::coop::RequestStop();
            coop::Adapter::Get().Enable(net::coop::GameMode::Tdm);
            net.SetLocalPlayerName(name_buffer_);
            Opt().host_port = uint32_t(host_port_);
            net.StartHost(static_cast<uint16_t>(host_port_));
            coop::Adapter::Get().StartMission();
            RequestDirectMapLaunch();
        }
        ImGui::SameLine();
        if (ImGui::Button("Host in Lobby", ImVec2(140, 0))) {
            ApplyHostMatchSettings();
            ::coop::RequestStop();
            coop::Adapter::Get().Enable(net::coop::GameMode::Tdm);
            net.SetLocalPlayerName(name_buffer_);
            Opt().host_port = uint32_t(host_port_);
            net.StartHost(static_cast<uint16_t>(host_port_));
        }
        ImGui::EndDisabled();
        ImGui::EndTable();
    }

    if (hosting_server) {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        DrawHostAdminControls();
    }

    if (net_active) {
        ImGui::Spacing();
        if (ImGui::CollapsingHeader(app::Ui("Match chat", false).c_str())) {
            if (ImGui::BeginChild("lobby_chat_history", ImVec2(0, 110.0f), ImGuiChildFlags_Border, ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
                for (const auto& msg : net.GetChatMessages()) {
                    ImGui::TextColored(msg.is_local ? app::theme::kGold : app::theme::kAlly, "%s:", msg.sender_name.c_str());
                    ImGui::SameLine();
                    ImGui::TextWrapped("%s", msg.message.c_str());
                }
                if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) ImGui::SetScrollHereY(1.0f);
            }
            ImGui::EndChild();
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 80.0f);
            bool chat_submitted = ImGui::InputText("##chat_text", chat_buffer_, sizeof(chat_buffer_), ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            if (ImGui::Button(app::Ui("Send", false).c_str(), ImVec2(70, 0)) || chat_submitted) {
                if (chat_buffer_[0]) {
                    net.SendChatMessage(chat_buffer_);
                    chat_buffer_[0] = '\0';
                }
            }
        }
    }
#endif
}

} // namespace game

// Runs on the guest thread at the start of the game's frame tick. UI and network
// code only queue a request; all guest memory writes and the transition call stay
// on this thread.
void DirectMapLaunchTick(X86Context& ctx, uint8_t*) {
    uint32_t game_obj = kernel::R32(layout::kGame);
    if (!game_obj) return;
    const uint32_t game_state = kernel::R32(game_obj + layout::kGameState);
    if (!game_state) return;
    constexpr uint32_t kInLevelState = 0x20F78;

    // Cleanly return to Front-End after explicitly leaving a TDM match.
    if (game::s_return_to_frontend_requested.load(std::memory_order_acquire)) {
        if (game_state != game_obj + kInLevelState) {
            game::s_return_to_frontend_requested.store(false, std::memory_order_release);
        } else if (!kernel::R32(game_obj + 0x21084)) {
            game::s_return_to_frontend_requested.store(false, std::memory_order_release);
            kernel::W32(game_obj + 0x21088, 0);
            kernel::W32(game_obj + 0x21098, 0);
            kernel::G<uint8_t>(game_obj + 0x210CB) = 0;
            hle::Call(ctx, 0x20DCA0, hle::Make({hle::edi, hle::stack}), {game_obj, game_obj + layout::kFrontEnd});
            LOGI("DirectMapLaunchTick: Returning cleanly to Front-End after leaving TDM");
            return;
        }
    }

    auto& multiplayer = game::MultiplayerManager::Get();
    if (!multiplayer.HasDirectMapLaunchRequest()) return;
    if (net::NetworkManager::Get().GetMode() == net::NetMode::Client) {
        const auto phase = game::coop::Adapter::Get().Session().GetPhase();
        if (phase != net::coop::Phase::Loading && phase != net::coop::Phase::InMission) return;
        if (game::coop::pvp::Enabled()) {
            const auto* map = net::tdm::FindNativeMap(game::coop::Adapter::Get().Session().GetMissionId());
            if (!map) return; // main-thread adapter reports the unsupported map
            game::mp::map::MapRegistry::Get().SetActiveMap(map->id);
        }
    }

    const bool from_frontend = (game_state == game_obj + layout::kFrontEnd);
    const bool from_in_level = (game_state == game_obj + kInLevelState);
    if (!from_frontend && !from_in_level) {
        // Keep the connection request through boot, logos and intro films.
        return;
    }
    if (from_in_level && kernel::R32(game_obj + 0x21084)) {
        // Wait for an active fade/unload/load transition to settle before launching TDM.
        return;
    }

    const uint64_t now_ms = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    const uint64_t prev_ms = game::s_last_direct_launch_ms.load(std::memory_order_acquire);
    if (prev_ms && now_ms - prev_ms < 10000) {
        if (multiplayer.ConsumeDirectMapLaunchRequest()) LOGI("DirectMapLaunchTick: launch already under way, request dropped");
        return;
    }
    // PressStart normally selects a controller and binds the game's action map.
    // Direct launch bypasses that screen. Port 0 is the keyboard/mouse virtual
    // controller; use its descriptor only after the engine has initialized it.
    if (!kernel::R32(game_obj + 0x21060)) {
        const uint32_t input_manager = kernel::R32(0x002D45E8);
        if (!input_manager) return;
        const uint32_t controller = input_manager + 0x518;
        if (kernel::R32(controller + 0x0C) != input_manager + 0x98) return;
        kernel::W32(game_obj + 0x21060, controller);
        kernel::G<uint8_t>(controller + 0x08) = 1;
        const uint32_t ui = kernel::R32(layout::kUi);
        if (ui) kernel::W32(ui + layout::kWaitsForStart, 0);
        LOGI("DirectMapLaunchTick: Selected initialized controller on port 0");
    }
    if (!kernel::R32(0x002F3BD4)) {
        X86Context bind = ctx;
        bind.eax = game_obj + 0x20174;
        kernel::CallGuest(bind, 0x001F1550, {});
    }
    if (!multiplayer.ConsumeDirectMapLaunchRequest()) return;

    // Match the values written by the game's own Mission 1 launch routine.
    // The selected registry entry is also used by spawns and LAN metadata.
    const auto* active_map = game::mp::map::ActiveMap();
    const uint8_t native_level = active_map ? active_map->native_level_index : 0;
    kernel::G<uint8_t>(game_obj + 0x2020C) = native_level;
    kernel::G<uint8_t>(game_obj + 0x2020D) = 1;
    kernel::G<uint8_t>(game_obj + 0x2020E) = 1;
    kernel::G<uint8_t>(0x002F3BF8) = 0;
    kernel::W32(0x002EC464, 0);
    kernel::W32(0x002A7EDC, ~0u);

    game::s_last_direct_launch_ms.store(now_ms, std::memory_order_release);
    if (app::MenuOpen()) {
        app::ToggleMenu();
    }

    if (from_in_level) {
        // Switching directly from an active Campaign / Co-op mission into TDM:
        // clear any co-op death/pause hold, release puppet actors from the outgoing
        // world, and run the engine's full asynchronous unload+load transition into
        // the clean TDM arena map.
        if (const uint32_t manager = kernel::R32(layout::coop::kActorManager)) {
            game::coop::BodyManager::OnLevelTeardown(manager);
        }
        game::coop::ResetRemoteWeaponBanks();
        game::coop::ResetArenaStartingKit();
        ::coop::life::LevelReset();
        kernel::W32(game_obj + 0x21088, 0);
        kernel::W32(game_obj + 0x21098, 0);
        kernel::G<uint8_t>(game_obj + 0x210CB) = 0;
        game::coop::Adapter::Get().BeginReload();
        LOGI("DirectMapLaunchTick: Reloading directly from active level into TDM level %u", native_level);
        hle::Call(ctx, 0x20DCA0, hle::Make({hle::edi, hle::stack}), {game_obj, game_obj + kInLevelState});
        return;
    }

    kernel::W32(0x002D0D68, game_obj + kInLevelState);
    LOGI("DirectMapLaunchTick: Starting level %u through the engine state transition", native_level);
    kernel::CallGuest(ctx, 0x0020DDD0, {0});
}

// Runs immediately before sub_001513C0 dereferences its resource table. Keep
// this diagnostic conditional so normal loader activity does not flood logs.
// Capture the resource header and the active loader state before the null read.
void TraceNullResourceLookup(X86Context& ctx, uint8_t*) {
    if (ctx.edx != 0) return;

    const uint32_t component = ctx.ecx;
    const uint32_t header = component >= 0x10000 ? kernel::R32(component) : 0;
    const uint32_t component_count = component >= 0x10000 ? kernel::R32(component + 0x54) : 0;
    const uint32_t component_table = component >= 0x10000 ? kernel::R32(component + 0x5C) : 0;
    const uint32_t loader_stage = ctx.ebp >= 0x10000 ? kernel::R32(ctx.ebp + 0x854) : 0;
    const uint32_t state = ctx.esi >= 0x10000 ? kernel::R32(ctx.esi) : 0;

    LOGE("ResourceLookup: null table at guest 00151408 index=%08X component=%08X header=%08X count=%08X table=%08X loader=%08X stage=%08X state=%08X esp=%08X",
         ctx.eax, component, header, component_count, component_table, ctx.ebp, loader_stage, state, ctx.esp);
}
