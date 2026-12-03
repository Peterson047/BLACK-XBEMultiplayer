#include "mp_match.h"
#include "mp_map_registry.h"
#include "net/tdm/map_catalog.h"
#include "mp_adapter.h"
#include "mp_mode_manager.h"
#include "mp_combat.h"
#include "coop_pickups.h"

#include <cstring>

#include "core/log.h"
#include "mp_puppet.h"
#include "coop_mission.h"
#include "coop_replication.h"
#include "mp_world.h"
#include "layout.h"
#include "multiplayer.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include "common/dev_hooks.h"

namespace game {
namespace coop {
namespace {

// The test harness: BLACK_COOP_TEST_KILL=1 makes the host kill an enemy, so
// the replication of the death can be checked by the log gate.
bool TestKillEnabled() {
    static const bool enabled = [] {
        const char* value = dev::Env("BLACK_COOP_TEST_KILL");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

}  // namespace

Adapter& Adapter::Get() {
    static Adapter instance;
    return instance;
}

Adapter::Adapter() {
    session_.SetCommandHandler([](const net::coop::Event& event) {
        if (pvp::Queue(event)) return true;
        if(event.state.event_type==uint8_t(net::coop::EventType::MissionProgress)) {
            Mission::Get().ApplyEvent(event); return true;
        }
        if(event.state.event_type==uint8_t(net::coop::EventType::PickupIntent)) {
            pickups::QueueIntent(event); return true;
        }
        if(event.state.event_type==uint8_t(net::coop::EventType::PushIntent)) {
            combat::QueuePush(event); return true;
        }
        return World::Get().QueueGuestHit(event);
    });
    // The world v2: the parts go into the replication's Reader, on the
    // thread of the network (docs/COOP-REPLICACAO-V2.md, 4). It is the one
    // state of the world the host sends: the legacy snapshot of the actors
    // (MsgType::CoopSnapshot) is still decoded by the session, and nobody
    // here asks for it.
    session_.SetWorldHandler([](const net::coop::repl::DecodedPart& part) { repl::OnWorldPart(part); });
    // The mission layer fires the host's events in the guest's own bus.
    session_.SetEventHandler([](const net::coop::Event& event) {
        if (pvp::Queue(event)) return;
        World::Get().ApplyEvent(event);
        Mission::Get().ApplyEvent(event);
        // The body of the partner: the shot is the state 7 of its record.
        Body::Get().ApplyEvent(event);
    });
    session_.SetRoundHandler([this](uint32_t epoch, bool started) {
        if (!started) return;
        World::Get().ResetRound(epoch);
        Mission::Get().ResetRound(epoch);
        // The round the events of the world belong to.
        Body::Get().SetEpoch(epoch);
        // The test harness kills an enemy, so the replication of the death
        // can be checked without a player at the keyboard.
        if (TestKillEnabled()) test_kill_armed_ = true;
    });
}

void Adapter::SetGameMode(net::coop::GameMode mode) {
    net::NetworkManager::Get().SetTeamBalance(mode == net::coop::GameMode::Tdm);
    if (session_.GetGameMode() == mode) return;
    const bool was_enabled = enabled_;
    if (was_enabled) session_.SetEnabled(false);
    session_.SetGameMode(mode);
    if (was_enabled) session_.SetEnabled(true);
    LOGI("coop: mode updated to %s", mode == net::coop::GameMode::Tdm ? "tdm" :
         mode == net::coop::GameMode::PvpArena ? "pvp_arena" : "coop");
}

void Adapter::Enable(net::coop::GameMode mode) {
    teardown_pending_.store(false, std::memory_order_release);
    SetGameMode(mode);
    if (enabled_) return;
    enabled_ = true;
    session_.SetEnabled(true);
    LOGI("coop: mode requested=%s", session_.GetGameMode() == net::coop::GameMode::Tdm ? "tdm" :
         session_.GetGameMode() == net::coop::GameMode::PvpArena ? "pvp_arena" : "coop");
    LOGI("coop: enabled");
}

void Adapter::Enable() {
    const char* pvp = std::getenv("BLACK_PVP_ARENA");
    const char* tdm = std::getenv("BLACK_TDM_MODE");
    net::coop::GameMode mode = net::coop::GameMode::Tdm;
    if (tdm && (std::strcmp(tdm, "1") == 0 || std::strcmp(tdm, "tdm") == 0)) {
        mode = net::coop::GameMode::Tdm;
    } else if (tdm && (std::strcmp(tdm, "0") == 0 || std::strcmp(tdm, "coop") == 0)) {
        mode = net::coop::GameMode::Coop;
    } else if (pvp && (std::strcmp(pvp, "1") == 0 || std::strcmp(pvp, "2") == 0 || std::strcmp(pvp, "pvp") == 0)) {
        mode = (std::strcmp(pvp, "2") == 0 ? net::coop::GameMode::Tdm : net::coop::GameMode::PvpArena);
    } else {
        mode = net::coop::GameMode::Tdm;
    }
    Enable(mode);
}

void Adapter::Disable() {
    map_change_request_.store(0);
    map_change_started_.store(0);
    map_change_epoch_ = 0;
    enabled_ = false;
    session_.SetEnabled(false);
    session_.SetGameMode(net::coop::GameMode::Coop);
    net::NetworkManager::Get().SetTeamBalance(false);
    net::NetworkManager::Get().SetSelfReportedHealth(false);
    if (auto* mode = game::mp::ActiveMode()) mode->ResetTeams();
    mission_named_ = false;
    launch_requested_ = false;
    level_loaded_ = false;
    summary_logged_ = false;
    ended_seen_ = false;
    reloading_ = false;
    reload_left_gameplay_ = false;
    test_kill_armed_ = false;
    test_choice_done_ = false;
    failed_seen_ = false;
    followed_mission_ = 0xFF;
    last_room_phase_ = 0;
    first_guest_at_ = 0;
    pending_native_.store(0);
    native_running_ = false;
    guest_choice_.store(0, std::memory_order_release);
    guest_choice_asked_ = 0;
    World::Get().SetRole(Role::kOffline);
    World::Get().SetEventPublisher({});
    Body::Get().SetEventPublisher({});
    Mission::Get().SetHost(false);
    teardown_pending_.store(true, std::memory_order_release);
    LOGI("coop: adapter disabled and session reset");
}

void Adapter::ResetSession() {
    map_change_request_.store(0);
    map_change_started_.store(0);
    map_change_epoch_ = 0;
    mission_named_ = false;
    launch_requested_ = false;
    level_loaded_ = false;
    summary_logged_ = false;
    ended_seen_ = false;
    reloading_ = false;
    reload_left_gameplay_ = false;
    test_kill_armed_ = false;
    test_choice_done_ = false;
    failed_seen_ = false;
    followed_mission_ = 0xFF;
    last_room_phase_ = 0;
    first_guest_at_ = 0;
    guest_choice_.store(0, std::memory_order_release);
    guest_choice_asked_ = 0;
    LOGI("coop: session state reset");
}

void Adapter::SetRole() {
    if (!enabled_) return;
    auto& network = net::NetworkManager::Get();
    const net::NetMode mode = network.GetMode();
    if (mode == net::NetMode::Host) {
        if (World::Get().GetRole() != Role::kHost) {
            World::Get().SetRole(Role::kHost);
            Mission::Get().SetHost(true);
            World::Get().SetEventPublisher([](const net::coop::Event& event) {
                Adapter::Get().session_.PublishEvent(event);
            });
            // The host publishes the shots of its own weapon: the guest's
            // body plays the shot clip when the partner fires.
            Body::Get().SetEventPublisher([](const net::coop::Event& event) {
                Adapter::Get().session_.PublishEvent(event);
            });
            LOGI("coop: role host");
        }
    } else if (mode == net::NetMode::Client) {
        if (World::Get().GetRole() != Role::kGuest) {
            World::Get().SetRole(Role::kGuest);
            Mission::Get().SetHost(false);
            LOGI("coop: role guest");
        }
    }
}

void Adapter::OnRoomPhase(net::coop::Phase phase) {
    if (phase != net::coop::Phase::Loading && phase != net::coop::Phase::InMission) return;
    // The mission is named: the level has to load on both sides, and both
    // sides start loading at about the same time, so the two copies of the
    // level script begin together.
    if (!launch_requested_) {
        if (pvp::Enabled() && !World::Get().IsHost()) {
            const auto native_level = session_.GetMissionId();
            const auto* map = net::tdm::FindNativeMap(native_level);
            if (!map || !game::mp::map::MapRegistry::Get().SetActiveMap(map->id)) {
                LOGE("coop: unsupported host map native_level=%u", unsigned(native_level));
                MultiplayerManager::Get().RejectSessionMap();
                return;
            }
            LOGI("coop: guest selected map=%u native_level=%u", unsigned(map->id), unsigned(native_level));
        }
        launch_requested_ = true;
        followed_mission_ = session_.GetRoom().state.mission_id;
        // If the host (e.g. dedicated server) already loaded the active map at boot,
        // do not queue a redundant map reload when the first match starts.
        if (World::Get().IsHost() && !reloading_ && LevelLoaded()) {
            LOGI("coop: mission named (phase=%u), host level already loaded", static_cast<unsigned>(phase));
            return;
        }
        // A guest back from the title screen or already in another mission still has
        // the old world/objective table in memory until the new level loads: wait for
        // the transition and reload to complete before marking the level loaded.
        const uint32_t game = kernel::R32(layout::kGame);
        const bool in_any_level = game && kernel::R32(game + layout::kGameState) == game + 0x20F78;
        if (!World::Get().IsHost() && (in_any_level || LevelLoaded())) {
            BeginReload();
            LOGI("coop: stale level on launch, waiting for the new one");
        }
        MultiplayerManager::Get().RequestDirectMapLaunch();
        LOGI("coop: mission named (phase=%u), loading the level", static_cast<unsigned>(phase));
    }
}

bool Adapter::LevelLoaded() const {
    if (MultiplayerManager::Get().HasDirectMapLaunchRequest()) return false;
    if (!World::Get().IsHost() && !launch_requested_) return false;
    const uint32_t game = kernel::R32(layout::kGame);
    const uint32_t world = kernel::R32(layout::kWorld);
    if (!game || !world || kernel::R32(game + layout::kGameState) != game + 0x20F78 ||
        kernel::R32(game + 0x21074) != 0 || kernel::R32(game + 0x21084) != 0 ||
        kernel::R32(game + 0x20F78 + 4) != 0x1C || kernel::R32(world + 0x5AE0) != 0x1C ||
        kernel::R32(world + 0x5AF0) == 0 ||
        kernel::R32(game + 0x20F80) == game + 0x2103C ||
        kernel::R32(game + 0x20F80) == game + 0x2104C) {
        return false;
    }
    if (pvp::Enabled()) {
        const auto* map = game::mp::map::ActiveMap();
        if (map && kernel::G<int8_t>(world + 0x5AEC) != static_cast<int8_t>(map->native_level_index)) {
            return false;
        }
    }
    return Mission::Get().ReadObjectives().count > 0;
}

void Adapter::StartMission() {
    if (!enabled_) return;
    SetRole();
    if (!World::Get().IsHost()) return;
    if (mission_named_) return;
    mission_named_ = true;
    const auto* map = game::mp::map::ActiveMap();
    session_.HostStartMission(pvp::Enabled() && map ? map->native_level_index : 0);
    if (LevelLoaded()) {
        session_.SetReady(true);
        session_.SetLoaded(true);
    }
}

bool Adapter::RequestHostMapChange(uint8_t map_id) {
    if (!enabled_ || !World::Get().IsHost() || !mission_named_) return false;
    if (!game::mp::map::MapRegistry::Get().Find(map_id)) return false;
    map_change_request_.store(map_id);
    return true;
}

// Tick's thread. The reload begins before the room names the new level, so no
// round can start on the old one meanwhile; the native quit takes this side to
// the title screen and the launch (OnRoomPhase) loads the active map from there.
void Adapter::HostChangeMap(uint8_t map_id) {
    const auto* map = game::mp::map::MapRegistry::Get().Find(map_id);
    if (!map || !game::mp::map::MapRegistry::Get().SetActiveMap(map_id)) return;
    launch_requested_ = false;
    summary_logged_ = false;
    BeginReload();
    map_change_epoch_ = session_.GetStartEpoch();
    map_change_started_ = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch()).count());
    session_.HostChangeMission(map->native_level_index);
    pending_native_.store(net::CoopSession::kRequestQuit);
    LOGI("coop: map change to %u (%s) native_level=%u", unsigned(map_id), map->name, unsigned(map->native_level_index));
}


void Adapter::Tick(float dt) {
    if (!enabled_) return;

    SetRole();
    session_.Update(dt);

    const net::coop::Phase phase = session_.GetPhase();
    if (World::Get().IsHost()) {
        if (!mission_named_) {
            const uint8_t mask = net::NetworkManager::Get().GetPresentMask();
            const bool solo_mode = (std::getenv("BLACK_SOLO_HOST") != nullptr) ||
                                   (std::getenv("BLACK_DIRECT_MAP") != nullptr) ||
                                   game::mp::match::SpawnRecorderActive();
            if (solo_mode && (mask & 1u) != 0) {
                StartMission();
            } else if ((mask & ~1u) != 0) {
                const uint64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                if (first_guest_at_ == 0) first_guest_at_ = now_ms;
                const bool is_tdm = session_.GetGameMode() == net::coop::GameMode::Tdm;
                if (!is_tdm || (now_ms - first_guest_at_ >= 3000) || (std::popcount(mask) >= 4)) {
                    StartMission();
                }
            }
        }
        if (const uint8_t map_id = map_change_request_.exchange(0)) HostChangeMap(map_id);
        // The new round is a new epoch. After two minutes a change still
        // waiting for a player who cannot load starts with the players who
        // loaded; after five minutes the loaded host opens a waiting round even
        // if no guest is ready. Match rules still require both teams to play.
        if (map_change_started_) {
            const uint64_t now_ms = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                 std::chrono::steady_clock::now().time_since_epoch()).count());
            if (session_.GetStartEpoch() != map_change_epoch_) {
                map_change_started_ = 0;
            } else if (now_ms - map_change_started_ > 120000) {
                // the players who loaded play; the rest join when they load
                if (session_.StartRoundWithLoaded(now_ms - map_change_started_ > 300000)) {
                    map_change_started_ = 0;
                }
                // If the host itself is not loaded, keep the watchdog alive.
                // Once loaded, it can enter the normal waiting-for-players state.
            }
        }
        OnRoomPhase(session_.GetPhase());
    } else {
        // The guest follows the room the host publishes.
        const uint8_t room_phase = session_.GetRoom().state.phase;
        // The host went to another level (map rotation): leave this one, the
        // launch below loads the new one from the title screen.
        const uint8_t room_mission = session_.GetRoom().state.mission_id;
        if (pvp::Enabled() && launch_requested_ && followed_mission_ != 0xFF && room_mission != followed_mission_ &&
            (room_phase == uint8_t(net::coop::Phase::Loading) || room_phase == uint8_t(net::coop::Phase::InMission))) {
            LOGI("coop: host changed the map native_level=%u -> %u", unsigned(followed_mission_), unsigned(room_mission));
            pending_native_.store(net::CoopSession::kRequestQuit);
            launch_requested_ = false;
            summary_logged_ = false;
            BeginReload();
        }
        OnRoomPhase(static_cast<net::coop::Phase>(room_phase));
    }

    // The lost round: the choices, the room that moves, the level that
    // comes back (docs/COOP-PLANO.md, D10).
    {
        const uint8_t room_phase = World::Get().IsHost() ? uint8_t(phase) : session_.GetRoom().state.phase;
        if (World::Get().IsHost()) {
            const uint8_t request = session_.TakeGuestRequest();
            if (request == net::CoopSession::kRequestRestart) HostRestart(true);
            if (request == net::CoopSession::kRequestQuit) HostQuit(true);
        } else {
            // The guest's own click, asked once the host lost the round too:
            // before that the session drops the choice, and each click was a
            // new request (five a second while the host played on).
            const uint8_t choice = guest_choice_.load(std::memory_order_acquire);
            if (choice && choice != guest_choice_asked_ && session_.GetPhase() == net::coop::Phase::Ended) {
                guest_choice_asked_ = choice;
                session_.GuestRequest(choice);
            }
        }
        if (!World::Get().IsHost() && last_room_phase_ == uint8_t(net::coop::Phase::Ended) &&
            room_phase != uint8_t(net::coop::Phase::Ended)) {
            guest_choice_.store(0, std::memory_order_release);
            guest_choice_asked_ = 0;
        }
        if (!World::Get().IsHost() && last_room_phase_ == uint8_t(net::coop::Phase::Ended)) {
            if (room_phase == uint8_t(net::coop::Phase::Loading)) {
                pending_native_.store(net::CoopSession::kRequestRestart);
                summary_logged_ = false;
                BeginReload();
            } else if (room_phase == uint8_t(net::coop::Phase::Lobby)) {
                pending_native_.store(net::CoopSession::kRequestQuit);
            }
        }
        last_room_phase_ = room_phase;
        // The test harness (BLACK_COOP_TEST_RESTART=host|guest): that side
        // chooses to restart, four seconds after the round was lost.
        if (Mission::Get().Failed()) {
            const auto now = std::chrono::steady_clock::now();
            if (!failed_seen_) { failed_seen_ = true; failed_at_ = now; }
            // BLACK_COOP_TEST_QUIT=host|guest: that side chooses to leave.
            static const char* who = dev::Env("BLACK_COOP_TEST_RESTART");
            static const char* quitter = dev::Env("BLACK_COOP_TEST_QUIT");
            auto is_me = [&](const char* v) {
                return v && ((World::Get().IsHost() && std::strcmp(v, "host") == 0) ||
                             (World::Get().IsGuest() && std::strcmp(v, "guest") == 0));
            };
            const uint8_t choice = is_me(who) ? net::CoopSession::kRequestRestart
                                 : is_me(quitter) ? net::CoopSession::kRequestQuit : 0;
            if (choice && !test_choice_done_ && now - failed_at_ > std::chrono::seconds(4) &&
                session_.GetPhase() == net::coop::Phase::Ended) {
                test_choice_done_ = true;
                LOGI("coop: test what=%s side=%s", choice == net::CoopSession::kRequestRestart ? "restart" : "quit",
                     World::Get().IsHost() ? "host" : "guest");
                if (World::Get().IsHost()) {
                    if (choice == net::CoopSession::kRequestRestart) HostRestart(true);
                    else HostQuit(true);
                } else {
                    session_.GuestRequest(choice);
                }
            }
        } else {
            failed_seen_ = false;
        }
        // The level came back: the gameplay state is the current one again
        // (the game enters a state only when its entry is done) and the
        // objectives are read.
        if (reloading_) {
            const bool ready = LevelLoaded();
            if (!ready) reload_left_gameplay_ = true;
            if (reload_left_gameplay_ && ready) {
                reloading_ = false;
                test_choice_done_ = false;
                session_.SetReady(true);
                session_.SetLoaded(true);
                LOGI("coop: level reloaded");
            }
        }
    }

    // The level finished loading: the barrier can close.
    if (LevelLoaded() && !reloading_) {
        if (!level_loaded_) {
            level_loaded_ = true;
            // The peer is ready when the level is loaded: that is what the
            // barrier waits for.
            session_.SetReady(true);
            session_.SetLoaded(true);
            LOGI("coop: level loaded");
        } else if (phase == net::coop::Phase::Loading && World::Get().IsHost() &&
                   !(session_.GetRoom().state.loaded_mask & 1)) {
            session_.SetReady(true);
            session_.SetLoaded(true);
        }
    } else {
        level_loaded_ = false;
    }

    if (World::Get().IsHost()) {
        // The events the world layer produced: the host's damage.
        for (const net::coop::Event& event : World::Get().TakePendingEvents()) {
            session_.PublishEvent(event);
        }
    }

    {
        // World events are host-owned; each player reports its own mission progress.
        net::coop::Event event;
        while (Mission::Get().NextEvent(&event)) {
            if (World::Get().IsHost()) session_.PublishEvent(event);
            else session_.SubmitCommand(event);
        }
        // The mission is over: the round ends on both sides.
        // The round ends when the mission is over and when it is lost: the
        // co-op is a failure of one of the two, and the host says so.
        // Only a round in play ends: after a lost round the mission stays
        // failed until the next round starts, and the restart's loading is
        // not a round to end.
        if (!pvp::Enabled() && World::Get().IsHost() && session_.GetPhase() == net::coop::Phase::InMission &&
            (Mission::Get().Ended() || Mission::Get().Failed()))
            session_.EndRound();
    }

    // The test harness's kill, once there is an actor to kill. The level
    // spawns its actors while it comes up, so this may take a moment.
    if (test_kill_armed_ && session_.GetPhase() == net::coop::Phase::InMission) {
        // ArmTestKill says false when there is no living actor yet; the
        // question is asked again the next frame.
        if (World::Get().ArmTestKill()) test_kill_armed_ = false;
    }

    // The mission watches the state of the objectives and the end of the
    // level. It is pumped here, on the thread that draws, the same way the
    // The engine's memory is read from more than one thread. The engine's own frame counter
    // (0x000BE550) is never called, so it is not a place to pump it from.
    //
    // What the mission does to the engine - firing the event of the host in
    // the guest's own bus - happens on the thread that runs the guest, in
    // the tick of the bus.
    Mission::Get().Pump();

    // The phase again: a restart in this tick moved it on.
    const net::coop::Phase now_phase = session_.GetPhase();
    if (now_phase == net::coop::Phase::Ended && !summary_logged_) {
        // The host counts the events the guest acknowledged, and the end of
        // the round is itself an event or two (the end of the mission, the
        // loss of the co-op): the host waits for the last acknowledgements,
        // a second at most, so the two summaries count the same events.
        const auto now = std::chrono::steady_clock::now();
        if (!ended_seen_) {
            ended_seen_ = true;
            ended_at_ = now;
        }
        const bool waiting = net::NetworkManager::Get().GetMode() == net::NetMode::Host && session_.HasUnacked() &&
                             now - ended_at_ < std::chrono::seconds(1);
        if (!waiting) LogSummary();
    } else if (now_phase != net::coop::Phase::Ended) {
        ended_seen_ = false;
    }

    // What this tick queued (the snapshot's events, the mission's) goes out
    // now and not a tick later. The engine's thread only queues; the packets
    // leave from here, outside the transport's callbacks.
    session_.Flush();
}

void Adapter::BeginReload() {
    reloading_ = true;
    reload_left_gameplay_ = false;
    level_loaded_ = false;
    reload_started_ = std::chrono::steady_clock::now();
    session_.SetLoaded(false);
}

void Adapter::HostRestart(bool run_native) {
    if (session_.GetPhase() != net::coop::Phase::Ended) return;
    session_.HostRestartMission();
    summary_logged_ = false;
    BeginReload();
    if (run_native) pending_native_.store(net::CoopSession::kRequestRestart);
}

void Adapter::HostQuit(bool run_native) {
    if (session_.GetPhase() != net::coop::Phase::Ended) return;
    session_.HostQuitMission();
    if (run_native) pending_native_.store(net::CoopSession::kRequestQuit);
}

bool Adapter::OnFailureChoice(uint8_t request) {
    if (World::Get().IsHost()) {
        // The host's own click: its native handler is the one running now.
        if (request == net::CoopSession::kRequestRestart) HostRestart(false);
        else HostQuit(false);
        return true;
    }
    // The engine's thread only holds the choice: the frame asks the host
    // (CoopSession::GuestRequest sends), once.
    if (guest_choice_.exchange(request, std::memory_order_acq_rel) != request)
        LOGI("coop: mission side=guest choice=%s", request == net::CoopSession::kRequestRestart ? "restart" : "quit");
    return false;
}

void Adapter::EngineFrame() {
    if (teardown_pending_.exchange(false, std::memory_order_acq_rel)) {
        if (const uint32_t manager = kernel::R32(layout::coop::kActorManager)) {
            BodyManager::OnLevelTeardown(manager);
        }
    }
    if (!enabled_ || World::Get().GetRole() == Role::kOffline) return;
    // A death of this side's protagonist, every frame: the body's tick also
    // watches it, but the body's tick stops when the body dies (a local
    // explosion), and a native failure with no death seen is one too.
    Body::Get().WatchProtagonist();
    Mission::Get().WatchNativeFailure();
    Mission::Get().EnterFailedScreen();
    const uint8_t pending = pending_native_.exchange(0);
    if (!pending) return;
    X86Context& ctx = kernel::CurrentContext();
    const X86Context saved = ctx;
    native_running_ = true;
    kernel::CallGuest(ctx, pending == net::CoopSession::kRequestRestart ? 0x00124190 : 0x00124750, {});
    native_running_ = false;
    ctx = saved;
    LOGI("coop: mission side=%s native=%s", World::Get().IsHost() ? "host" : "guest",
         pending == net::CoopSession::kRequestRestart ? "restart" : "quit");
}

void Adapter::LogSummary() {
    if (summary_logged_) return;
    summary_logged_ = true;
    // Each layer prints its own line, and then the session prints one line
    // with everything in it. The checker reads the last one, so it is the
    // one that has to be complete.
    World::Get().LogSummary();
    Mission::Get().LogSummaryOnce();
    const uint32_t epoch = session_.GetStartEpoch();
    // The snapshots of the world v2 of this round: the host's sent, the
    // guest's distinct ones received (never more than the host's).
    const uint32_t snapshots = repl::SnapshotCount();
    // The events that crossed: the same number on the two sides, so the two
    // summaries can be compared. The host publishes a few events more than
    // the guest applies, because the guest leaves the session a little
    // before the host does.
    const uint32_t events = session_.GetCrossedEventCount();
    const uint32_t unpaired = World::Get().UnpairedCount() + Mission::Get().Unpaired();
    const uint32_t divergent =
        World::Get().DivergentCount() + Mission::Get().Divergent() + session_.GetDivergenceCount();
    LOGI("coop: summary epoch=%u snapshots=%u events=%u acked=%u unpaired=%u divergent=%u", epoch, snapshots, events,
         events, unpaired, divergent);
}

}  // namespace coop
}  // namespace game
