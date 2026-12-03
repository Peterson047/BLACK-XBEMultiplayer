#pragma once

// The adapter: the piece that puts the co-op into the game.
//
// The session talks to the network, the world layer talks to the engine and
// the mission layer talks to the level script. The adapter is what connects
// them, and what decides which side of the co-op this process is.
//
// It runs in the frame tick the game already has, behind the same
// clock. It does not add a second one.

#include <atomic>
#include <chrono>
#include <cstdint>

#include "net/coop_session.h"

namespace game {
namespace coop {

class Adapter {
public:
    static Adapter& Get();

    // The co-op is off until the command line or the menu asks for it.
    void Enable();
    void Enable(net::coop::GameMode mode);
    void Disable();
    void ResetSession();
    void SetGameMode(net::coop::GameMode mode);
    bool IsEnabled() const { return enabled_.load(std::memory_order_acquire); }
    bool IsReloading() const { return reloading_.load(std::memory_order_acquire); }
    bool LevelLoaded() const;
    // This connection has had its level loaded (a guest still booting or
    // loading has not): only then does going back to the menu mean leaving.
    bool InLevel() const { return level_loaded_.load(std::memory_order_acquire); }
    void BeginReload();

    // The frame tick. Publishes the events, watches the load barrier and the
    // end of the mission (the world v2 is the engine's thread's, HostFrame).
    void Tick(float dt);

    // The host names the mission. The menu calls it; the tick calls it when
    // a partner shows up and nobody has named it yet.
    void StartMission();
    // Host, between matches, from any thread: everyone leaves this level and
    // loads the map with that id. The change itself runs in Tick (the thread
    // that owns the session and the room). False when the map is unknown.
    bool RequestHostMapChange(uint8_t map_id);
    // the change asked above is still on its way (the room has not moved on)
    bool MapChangePending() const { return map_change_request_.load() != 0 || map_change_started_ != 0; }

    // The mission ended, or the session is over: the summary goes to the log
    // so the gate can read it.
    void LogSummary();

    net::CoopSession& Session() { return session_; }

    // The lost round (docs/COOP-PLANO.md, D10). On the engine's thread, from
    // the game's frame (`sub_0020F6A0`), in any mode of the game: the failure
    // screen is entered, and the host's choice runs its native handler.
    void EngineFrame();
    // A player chose on the screen of the failure (the menu's handler).
    // True when the native handler may run now: on the host it does, and
    // the choice becomes the room's; on the guest the choice is asked of
    // the host and the native handler runs when the room moves.
    bool OnFailureChoice(uint8_t request);
    bool RunningNative() const { return native_running_; }

private:
    Adapter();

    void SetRole();
    void OnRoomPhase(net::coop::Phase phase);

    std::atomic<bool> enabled_{false};
    bool mission_named_ = false;
    bool test_kill_armed_ = false;
    std::atomic<bool> level_loaded_{false};
    bool launch_requested_ = false;
    bool ended_seen_ = false;  // the round ended, and when
    std::chrono::steady_clock::time_point ended_at_{};
    bool summary_logged_ = false;
    // The lost round.
    void HostRestart(bool run_native);
    void HostQuit(bool run_native);
    std::atomic<uint8_t> pending_native_{0};  // the handler the engine's frame runs
    bool native_running_ = false;
    std::atomic<bool> reloading_{false};
    bool reload_left_gameplay_ = false;
    std::chrono::steady_clock::time_point reload_started_{};
    uint8_t last_room_phase_ = 0;
    uint8_t followed_mission_ = 0xFF;  // the guest: the host's level it launched
    std::atomic<uint8_t> map_change_request_{0};  // the map the engine thread asked for
    std::atomic<uint64_t> map_change_started_{0};  // ms; the watchdog's start, 0: none
    uint32_t map_change_epoch_ = 0;               // the round that was playing when it started
    void HostChangeMap(uint8_t map_id);
    bool test_choice_done_ = false;
    // The guest's choice on its screen of the failure. The engine's thread
    // writes it (the native button); the frame sends it once, when the round
    // is over on the host's side too, and the session repeats it.
    std::atomic<uint8_t> guest_choice_{0};
    uint8_t guest_choice_asked_ = 0;
    std::chrono::steady_clock::time_point failed_at_{};
    bool failed_seen_ = false;
    uint64_t first_guest_at_ = 0;
    std::atomic<bool> teardown_pending_{false};
    net::CoopSession session_{net::NetworkManager::Get()};
};

}  // namespace coop
}  // namespace game
