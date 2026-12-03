#include "mp_match.h"
// Personal native objectives, shared-world notifications, and the two-player
// exit barrier. Progress reports update the partner HUD; they never write the
// local objective table. See docs/COOP_MISSION_IMPLEMENTATION.md for evidence.

#include "coop_mission.h"
#include "tdm_lifecycle_probe.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "core/log.h"
#include "mp_adapter.h"
#include "mp_world.h"
#include "layout.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"

using namespace kernel;
using namespace layout::coop;

namespace {

// The log's vocabulary is "coop: <verb> key=value key=value ...". A strict
// parser reads these, so a value never has a space in it.
std::string Safe(const char* text, size_t max) {
    std::string out;
    for (size_t i = 0; i < max && text[i]; i++) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        out += (std::isalnum(c) || c == '_' || c == '-' || c == '.') ? char(c) : '_';
    }
    return out;
}

// The bus of this process, the one the engine's own events go to. The
// thread that fires the events writes it and the thread that replays them
// reads it, so it is atomic.
std::atomic<uint32_t> g_bus{0};

}  // namespace

namespace game {
namespace coop {

Mission& Mission::Get() {
    static Mission mission;
    return mission;
}

void Mission::SetHost(bool host) { host_.store(host, std::memory_order_release); }

void Mission::ResetRound(uint32_t epoch) {
    std::lock_guard<std::mutex> lock(mutex_);
    epoch_.store(epoch, std::memory_order_release);
    events_ = 0;
    unpaired_ = 0;
    divergent_ = 0;
    has_remote_ = false;
    remote_count_ = 0;
    remote_done_ = 0;
    ended_ = false;
    summary_ = false;
    divergence_logged_ = false;
    divergence_count_ = 0;
    divergence_done_ = 0;
    published_state_ = {};
    remote_state_ = {};
    exit_requested_ = false;
    release_exit_ = false;
    remote_exit_ = false;
    exit_announced_ = false;
    local_dead_ = false;
    failed_ = false;
    failed_entered_ = false;
    local_kill_done_ = false;
    failure_asked_ = false;
    dead_announced_ = false;
    test_exit_done_ = false;
    pending_exit_objective_ = 0;
    pending_exit_text_ = 0;
    // The state of the objectives is published again in the new round: the
    // events of the session only exist inside a round, so the one that was
    // published before the round began did not go out.
    objective_logged_ = false;
    outbox_.clear();
    inbox_.clear();
    // The events of the guest's own engine belong to the round they were
    // fired in. Keeping them would make the next round find twins that do
    // not exist, and the guest would not fire the host's events at all.
    local_events_.clear();
    local_pushed_ = 0;
    local_matched_ = 0;
}

void Mission::BeginFire(uint32_t kind) {
    kind_.store(uint8_t(kind), std::memory_order_relaxed);
    has_kind_.store(true, std::memory_order_release);
}

void Mission::EndFire() { has_kind_.store(false, std::memory_order_release); }

void Mission::OnBusEvent(uint32_t bus, const char* name, const char* text, const float pos[3], uint32_t count) {
    if (bus) g_bus.store(bus, std::memory_order_release);

    NamedEvent event;
    std::snprintf(event.name, sizeof(event.name), "%s", name ? name : "");
    std::snprintf(event.text, sizeof(event.text), "%s", text ? text : "");
    event.count = count;
    event.kind = has_kind_.load(std::memory_order_acquire) ? kind_.load(std::memory_order_relaxed) : 0;
    event.pos[0] = pos[0];
    event.pos[1] = pos[1];
    event.pos[2] = pos[2];
    event.event_id = NameHash(event.name, std::strlen(event.name));
    // FE_* and HUD_* are local notifications emitted AFTER objective matching.
    // Replaying them gives one player credit for the other's personal actions.
    if (std::strncmp(event.name, "FE_", 3) == 0 || std::strncmp(event.name, "HUD_", 4) == 0) return;
    const std::string key = EventKey(event);

    // The guest is firing the event of the host in its own bus, and the
    // engine gives the event back: that one is the answer to the call, not
    // a new event.
    //
    // The window is open only around the call, and only the event that was
    // asked for is the answer to it. An event of the guest's own that
    // happens to arrive while the window is open is NOT lost: it is the
    // twin of a host event that is still to come, and dropping it would
    // make the guest fire that host event too.
    if (replaying_.load(std::memory_order_acquire)) {
        bool ours = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!replay_seen_ && replay_key_ == key) {
                replay_seen_ = true;
                ours = true;
            }
        }
        if (ours) return;
    }

    if (!IsHost()) {
        // The guest's own engine fired the event: it happens here as the
        // engine means it to. The event is remembered so that the copy of
        // the host is not fired a second time: the two would count the same
        // objective twice.
        std::lock_guard<std::mutex> lock(mutex_);
        local_events_.push_back(key);
        while (local_events_.size() > kLocalEventCapacity) local_events_.pop_front();
        local_pushed_++;
        return;
    }

    LOGI("coop: event epoch=%u id=%u kind=%u name=%s count=%u pos=%g,%g,%g", Epoch(), event.event_id, event.kind,
         Safe(event.name, sizeof(event.name)).c_str(), event.count, event.pos[0], event.pos[1], event.pos[2]);
    OnNamedEvent(event);
}

std::string Mission::EventKey(const NamedEvent& event) {
    char key[224];
    std::snprintf(key, sizeof(key), "%s|%s|%u", event.name, event.text, event.count);
    return key;
}

void Mission::OnNamedEvent(const NamedEvent& event) {
    if (!IsHost()) return;  // the guest never publishes anything

    net::coop::Event wire{};
    wire.state.event_type = uint8_t(net::coop::EventType::NamedEvent);
    wire.state.event_id = event.event_id;
    wire.state.value = float(event.kind);
    wire.state.extra = event.count;
    wire.state.pos[0] = event.pos[0];
    wire.state.pos[1] = event.pos[1];
    wire.state.pos[2] = event.pos[2];
    std::snprintf(wire.state.text[0], sizeof(wire.state.text[0]), "%s", event.name);
    std::snprintf(wire.state.text[1], sizeof(wire.state.text[1]), "%s", event.text);

    std::lock_guard<std::mutex> lock(mutex_);
    if (outbox_.size() >= 64) {
        // The network is not draining: the event is lost and the two sides
        // will show it in the divergence.
        LOGE("coop: error epoch=%u what=outbox_full kind=%s", Epoch(), Safe(event.name, sizeof(event.name)).c_str());
        unpaired_++;
        return;
    }
    outbox_.push_back(wire);
    events_++;
}

// The host: the partner died, and the co-op is lost.
//
// The mission is not finished: the native exit is NOT committed and the
// game mode is not called. The round ends, and the guest is told why.
void Mission::Fail() {
    if (!IsHost()) return;
    if (failed_.exchange(true)) return;
    net::coop::Event wire{};
    wire.state.event_type = uint8_t(net::coop::EventType::MissionFailed);
    // The failure comes from the thread of the engine - the body of the
    // partner takes the damage there - and the world publishes it, so that
    // the two sides count the event the same way.
    game::coop::World::Get().PublishWorldEvent(wire);
    LOGI("coop: mission epoch=%u state=failed", Epoch());
}

void Mission::ProtagonistDied() {
    if (local_dead_.exchange(true)) return;
    LOGI("coop: mission epoch=%u player=%s state=dead", Epoch(), IsHost() ? "host" : "guest");
    if (IsHost()) Fail();
}

void Mission::WatchNativeFailure() {
    if (!Epoch() || failed_.load() || local_dead_.load()) return;
    if (!Adapter::Get().IsEnabled() || Adapter::Get().Session().GetPhase() != net::coop::Phase::InMission) return;
    const uint32_t game = R32(0x002D45F0);
    if (!game || R32(game + 0x21070) != game + 0x20F78) return;
    const uint32_t gameplay = game + 0x20F78;
    const bool asked = (R32(gameplay + 0xC) & 1) != 0;
    const bool current = R32(gameplay + 8) == game + 0x2103C;
    if (!asked && !current) return;
    LOGI("coop: mission epoch=%u side=%s state=native_failure asked=%u current=%u", Epoch(), IsHost() ? "host" : "guest",
         asked ? 1u : 0u, current ? 1u : 0u);
    ProtagonistDied();
}

// The game's object ([0x002D45F0]) keeps its states: gameplay at +0x20F78,
// the failure at +0x2103C (entry `sub_0020C630`: the failure is marked at
// +0x210C0 and the page MissionFailed opens), the front end at +0x20220. The
// current one is at +0x21070 and the next one at +0x21074; `sub_0020DCA0`
// (EDI = the game, the state on the stack, `ret 4`) asks for the next one,
// and the game's frame enters it.
void Mission::EnterFailedScreen() {
    if (!failed_.load() || failed_entered_.load()) return;
    const uint32_t game = R32(0x002D45F0);
    const uint32_t world = R32(layout::kWorld);
    if (!game || !world) return;
    // The failure is a state inside the gameplay state (game+0x20F78, its
    // tick `sub_0020EB60`): the current one at +8 (game+0x20F80), the asks at
    // +0xC (bit 0 the failure, game+0x2103C).
    const uint32_t gameplay = game + 0x20F78;
    if (R32(gameplay + 8) == game + 0x2103C) {
        failed_entered_ = true;
        LOGI("coop: mission epoch=%u side=%s state=failed_screen", Epoch(), IsHost() ? "host" : "guest");
        return;
    }
    if (R32(game + 0x21070) != gameplay) return;
    // The protagonist of this side dies through its own damage routine,
    // once: the engine's death sets what the screen of the failure reads
    // (who died, the player's place).
    if (!local_kill_done_.exchange(true)) {
        World::Get().KillLocalProtagonist();
        killed_at_ = std::chrono::steady_clock::now();
        return;
    }
    // Then, after the death's camera, the failure is asked the way the
    // engine asks it (`sub_001F45C0`: `or [ecx+0xC], 1`, ECX the gameplay
    // state), unless the engine already did.
    if (failure_asked_ || std::chrono::steady_clock::now() - killed_at_ < std::chrono::seconds(3)) return;
    failure_asked_ = true;
    // The entry of the failure (`sub_0020C630`) looks for the player who
    // died - world+0x5AF0 against the ids of the two player places
    // (world+0x49D0 + i*0x880, the id at +8) - and reads the place's +0x10.
    uint32_t place = 0;
    for (uint32_t i = 0; i < 2; ++i)
        if (R32(world + 0x49D0 + i * 0x880 + 8) == R32(world + 0x5AF0)) place = world + 0x49D0 + i * 0x880;
    if (!place) {
        place = world + 0x49D0;
        W32(world + 0x5AF0, R32(place + 8));
    }
    if (!R32(place + 0x10)) {
        LOGI("coop: mission epoch=%u side=%s state=failed_screen_refused reason=place", Epoch(), IsHost() ? "host" : "guest");
        return;
    }
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    ctx.ecx = gameplay;
    CallGuest(ctx, 0x001F45C0, {});
    ctx = saved;
    LOGI("coop: mission epoch=%u side=%s state=failure_asked", Epoch(), IsHost() ? "host" : "guest");
}

void Mission::OnMissionEnded() {
    if (!IsHost() || release_exit_.load()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!exit_requested_.load() || !remote_exit_) return;
    release_exit_ = true;
    net::coop::Event wire{};
    wire.state.event_type = uint8_t(net::coop::EventType::MissionEnded);
    outbox_.push_back(wire);
    LOGI("coop: mission epoch=%u state=exit_released", Epoch());
}

bool Mission::DeferExit(uint32_t objective, uint32_t text) {
    if (!Adapter::Get().IsEnabled() || Adapter::Get().Session().GetPhase() != net::coop::Phase::InMission ||
        !Epoch() || release_exit_.load() || !objective) return false;
    const uint32_t descriptor = R32(objective);
    if (!descriptor || !(G<uint8_t>(descriptor + 0x15) & 1)) return false;
    // The native routine only reaches the transition of the game mode when
    // the target count of the descriptor is 1: it sets the state of the
    // record to done and then calls the game mode (`x86_recomp.46.cpp:
    // 001BA44C-001BA578`). A record with a bigger count takes the other
    // path, the one of the counter, and it must not be held back: the
    // counter is a part of the progress of the level, not the exit.
    if (G<uint8_t>(descriptor + 0x14) != 1) return false;
    // Only records in this world's live objective table can stop the level.
    const uint32_t world = R32(layout::kWorld);
    if (!world) return false;
    const uint32_t table = R32(world + kObjectiveTable);
    const uint32_t count = R32(world + kObjectiveCount);
    if (!table || count > kMaxObjectives || objective < table ||
        objective >= table + count * kObjectiveRecord || (objective - table) % kObjectiveRecord) return false;
    // The original routine ignores dormant/already-completed objectives.
    const uint32_t state = R32(objective + kObjectiveState);
    if (!state || state == kObjectiveDone) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    pending_exit_objective_ = objective;
    pending_exit_text_ = text;
    if (!exit_requested_.exchange(true))
        LOGI("coop: mission epoch=%u state=waiting_for_partner objective=%u", Epoch(), (objective - table) / kObjectiveRecord);
    return true;
}

ObjectiveState Mission::RemoteObjectives() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return remote_state_;
}

void Mission::ApplyEvent(const net::coop::Event& event) {
    // The mission only acts on some of the events. The damage of an actor is
    // the world layer's business, and when it took a place in this inbox,
    // sixty four hits were enough to push out the event of a mission.
    std::lock_guard<std::mutex> lock(mutex_);
    const EventQueueing decision = DecideQueueing(event.state.event_type, inbox_.size(), kInboxCapacity);
    if (decision == EventQueueing::kIgnore) return;
    if (decision == EventQueueing::kFull) {
        LOGE("coop: error epoch=%u what=inbox_full type=%u", Epoch(), event.state.event_type);
        unpaired_++;
        return;
    }
    inbox_.push_back(event);
}

bool Mission::NextEvent(net::coop::Event* out) {
    if (!out) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (outbox_.empty()) return false;
    *out = outbox_.front();
    outbox_.pop_front();
    out->state.start_epoch = Epoch();
    // The number of the sequence is the session's: it is the number of the
    // event in the round, and the session gives it when the event goes out.
    // A number of its own here would be written and never read.
    return true;
}

void Mission::SetRemoteState(uint32_t count, uint32_t done) {
    std::lock_guard<std::mutex> lock(mutex_);
    has_remote_ = true;
    remote_count_ = count;
    remote_done_ = done;
}

ObjectiveState Mission::ReadObjectives() const {
    ObjectiveState state;
    // Native hosts have a contiguous base; Wasm uses segmented guest pages.
    if (!mem::IsCommitted(layout::kWorld)) return state;
    auto readable=[](uint32_t address,uint32_t size){
        if(address<0x10000 || !size || uint64_t(address)+size>uint64_t(UINT32_MAX)+1)return false;
        const uint32_t last=address+size-1;
        for(uint32_t page=address>>12;;++page){if(!mem::IsCommitted(page<<12))return false;if(page==(last>>12))break;}
        return true;
    };
    uint32_t world = R32(layout::kWorld);
    if (world>UINT32_MAX-kObjectiveCounters-kObjectiveCounterCount*4 ||
        !readable(world+kObjectiveTable,kObjectiveCounters+kObjectiveCounterCount*4-kObjectiveTable)) return state;
    uint32_t table = R32(world + kObjectiveTable);
    state.count = R32(world + kObjectiveCount);
    if(!state.count || state.count>kMaxObjectives || !readable(table,state.count*kObjectiveRecord))return {};
    for (uint32_t i = 0; i < kObjectiveCounterCount; i++) {
        state.counters[i] = R32(world + kObjectiveCounters + 4 * i);
    }
    for (uint32_t i = 0; i < state.count && i < kMaxObjectives; i++) {
        uint32_t record = table + i * kObjectiveRecord;
        state.states[i] = uint8_t(R32(record + kObjectiveState));
        const uint32_t descriptor = R32(record);
        // During unload/load the engine leaves old counts and sentinel -1
        // descriptors in this table. They are not a loaded objective set.
        if(descriptor>UINT32_MAX-0x15 || !readable(descriptor,0x16))return {};
        state.flags[i] = G<uint8_t>(descriptor + 0x15);
    }
    state.done = CountDone(state);
    state.complete = SumCounters(state);
    return state;
}

bool Mission::CompareState() {
    ObjectiveState state = ReadObjectives();
    uint32_t count = 0;
    bool has = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        has = has_remote_;
        count = remote_count_;
    }
    if (!has) return true;
    // The table of the objectives is only there once the level is loaded, and
    // the host's table is there before the guest's is: the two are only
    // compared when this process has its own table.
    if (!state.count) return true;
    // Progress belongs to each player; differing completion counts are expected.
    return count == state.count;
}

void Mission::NoteDivergence(uint32_t host_count, uint32_t host_done, const ObjectiveState& local) {
    // The same divergence is only counted and logged once: the check runs
    // every frame and the log would be full of the same line.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (divergence_logged_ && divergence_count_ == host_count && divergence_done_ == host_done) return;
        divergence_logged_ = true;
        divergence_count_ = host_count;
        divergence_done_ = host_done;
        divergent_++;
    }
    LOGE("coop: divergence epoch=%u what=objectives host=%u guest=%u objectives=%u done=%u", Epoch(), host_done, local.done,
         local.count, local.done);
}

// The exit of the test (docs/COOP-PLANO.md, F6).
//
// Finishing Veblensk takes a person. BLACK_COOP_TEST_EXIT=<frame> makes
// each side, at that frame, call the engine's own completion of an exit
// objective of its live table - a record whose descriptor has the count 1
// and the flag of the end, the one DeferExit holds - so the barrier of two
// and the native end that follows it can be measured.
void Mission::TestExit() {
    static const uint32_t at = [] {
        const char* value = dev::Env("BLACK_COOP_TEST_EXIT");
        return value ? static_cast<uint32_t>(std::atoi(value)) : 0u;
    }();
    if (!at || test_exit_done_ || !Epoch()) return;
    if (R32(layout::coop::kFrameCount) < at) return;
    test_exit_done_ = true;
    const uint32_t world = R32(layout::kWorld);
    if (!world) return;
    const uint32_t table = R32(world + kObjectiveTable);
    const uint32_t count = R32(world + kObjectiveCount);
    if (!table || count > kMaxObjectives) return;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t objective = table + i * kObjectiveRecord;
        const uint32_t descriptor = R32(objective);
        if (!descriptor || !(G<uint8_t>(descriptor + 0x15) & 1) || G<uint8_t>(descriptor + 0x14) != 1) continue;
        uint32_t state = R32(objective + kObjectiveState);
        LOGI("coop: test what=exit objective=%u state=%u", i, state);
        if (state == kObjectiveDone) continue;
        // The exit is dormant until the level gets there: the test wakes it
        // (the state 1, the one of an objective in play) the way the script
        // of the level would, and then completes it.
        if (!state) {
            state = 1;
            W32(objective + kObjectiveState, state);
        }
        X86Context& ctx = CurrentContext();
        const X86Context saved = ctx;
        ctx.esi = objective;
        ctx.eax = 0;
        CallGuest(ctx, 0x001BA430, {});
        ctx = saved;
        return;
    }
    LOGI("coop: test what=exit reason=no_exit_objective count=%u", count);
}

void Mission::ApplyPending() {
    // The call into the engine is only safe on the thread that runs the
    // guest. On any other thread the events wait for one.
    if (!Current()) return;
    TestExit();

    // What the host sent, applied here.
    bool partner_dead = false;
    for (;;) {
        net::coop::Event event;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (inbox_.empty()) break;
            event = inbox_.front();
            inbox_.pop_front();
        }
        switch (net::coop::EventType(event.state.event_type)) {
            case net::coop::EventType::MissionProgress: {
                if (!event.state.extra || event.state.extra > kMaxObjectives) break;
                std::lock_guard<std::mutex> lock(mutex_);
                remote_state_ = {};
                remote_state_.count = event.state.extra;
                std::memcpy(remote_state_.states, event.state.text[0], kMaxObjectives);
                std::memcpy(remote_state_.flags, event.state.text[1], kMaxObjectives);
                remote_state_.done = CountDone(remote_state_);
                remote_exit_ = (event.state.object_type & 1) != 0;
                has_remote_ = true;
                partner_dead = (event.state.object_type & 2) != 0;
                break;
            }
            case net::coop::EventType::NamedEvent: {
                if (std::strncmp(event.state.text[0], "FE_", 3) == 0 ||
                    std::strncmp(event.state.text[0], "HUD_", 4) == 0) break;
                NamedEvent named;
                named.event_id = event.state.event_id;
                named.kind = uint8_t(event.state.value);
                named.count = event.state.extra;
                named.pos[0] = event.state.pos[0];
                named.pos[1] = event.state.pos[1];
                named.pos[2] = event.state.pos[2];
                // The strings of the wire are not trusted to end: the copy
                // stops at the size of the field.
                std::snprintf(named.name, sizeof(named.name), "%.*s",
                              int(strnlen(event.state.text[0], sizeof(event.state.text[0]))), event.state.text[0]);
                std::snprintf(named.text, sizeof(named.text), "%.*s",
                              int(strnlen(event.state.text[1], sizeof(event.state.text[1]))), event.state.text[1]);
                if (HasTwin(named)) {
                    // The guest's own engine already fired this event: the
                    // copy of the host would count the same objective twice.
                    LOGI("coop: event epoch=%u id=%u kind=%u name=%s count=%u replayed=0", Epoch(), named.event_id,
                         named.kind, Safe(named.name, sizeof(named.name)).c_str(), named.count);
                } else {
                    LOGI("coop: event epoch=%u id=%u kind=%u name=%s count=%u pos=%g,%g,%g replayed=1", Epoch(),
                         named.event_id, named.kind, Safe(named.name, sizeof(named.name)).c_str(), named.count,
                         named.pos[0], named.pos[1], named.pos[2]);
                    FireLocal(named);
                }
                {
                    // The counter is read by the thread that draws the
                    // summary, so it is written under the lock. The event
                    // of the host counts even when the guest had it
                    // already: the two sides have to count the same number
                    // of events of the host.
                    std::lock_guard<std::mutex> lock(mutex_);
                    events_++;
                }
                break;
            }
            case net::coop::EventType::ObjectiveChanged:
                SetRemoteState(event.state.extra, uint32_t(event.state.value));
                CompareState();
                break;
            case net::coop::EventType::MissionFailed:
                // The co-op was lost. The native exit is not committed: the
                // mission was not finished.
                failed_ = true;
                LOGI("coop: mission epoch=%u state=failed objectives=%u done=%u", Epoch(), event.state.extra,
                     uint32_t(event.state.value));
                break;
            case net::coop::EventType::MissionEnded:
                release_exit_ = true;
                LOGI("coop: mission epoch=%u state=ended objectives=%u done=%u", Epoch(), event.state.extra,
                     uint32_t(event.state.value));
                break;
            default:
                break;
        }
    }
    if (partner_dead && IsHost()) {
        LOGI("coop: mission epoch=%u partner=dead", Epoch());
        Fail();
    }
    if (release_exit_.load() && !ended_.load()) {
        uint32_t objective = 0;
        uint32_t text = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            objective = pending_exit_objective_;
            text = pending_exit_text_;
            pending_exit_objective_ = 0;
        }
        if (objective) {
            // Complete the exact objective the engine requested. Its original
            // routine owns counters, save data and the game-mode transition.
            X86Context& ctx = CurrentContext();
            const X86Context saved = ctx;
            ctx.esi = objective;
            ctx.eax = text;
            CallGuest(ctx, 0x001BA430, {});
            ctx = saved;
            ended_ = true;
            LOGI("coop: mission epoch=%u state=native_exit_committed", Epoch());
            LogSummaryOnce();
        }
    }
}

void Mission::Pump() {
    if (!Epoch()) return;
    const ObjectiveState state = ReadObjectives();
    if (!state.count || state.count > kMaxObjectives) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool exit = exit_requested_.load();
        const bool dead = local_dead_.load();
        if (!objective_logged_ || !SameObjectives(state, published_state_) || exit != exit_announced_ ||
            dead != dead_announced_) {
            objective_logged_ = true;
            published_state_ = state;
            exit_announced_ = exit;
            dead_announced_ = dead;
            net::coop::Event wire{};
            wire.state.event_type = uint8_t(net::coop::EventType::MissionProgress);
            wire.state.extra = state.count;
            wire.state.value = float(state.done);
            wire.state.object_type = (exit ? 1 : 0) | (dead ? 2 : 0);
            std::memcpy(wire.state.text[0], state.states, kMaxObjectives);
            std::memcpy(wire.state.text[1], state.flags, kMaxObjectives);
            outbox_.push_back(wire);
            LOGI("coop: objective epoch=%u player=%s count=%u done=%u exit=%u", Epoch(), IsHost() ? "host" : "guest", state.count, state.done, exit);
        }
    }
    if (IsHost()) OnMissionEnded();
}

bool Mission::HasTwin(const NamedEvent& event) {
    // The guest's own engine fires the same events as the host's, one frame
    // or two earlier. The copy of the host that has a twin here is not fired
    // again: the objective would be counted twice.
    //
    // The queue of the guest's own events is searched WHOLE and the element
    // that matches is the one that is erased. The two copies of the level
    // run different scripts, so the two sequences do not match one by one:
    // looking only at the head of the queue gives up at the first
    // difference, and from then on the guest fires the host's copy of every
    // event and keeps its own, which counts every objective twice and ends
    // the round on the guest while the host is still playing.
    const std::string key = EventKey(event);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!MatchTwin(&local_events_, key)) return false;
    local_matched_++;
    return true;
}

uint32_t Mission::Unmatched() const {
    // The events of the guest's own engine that the host's copy never
    // matched. They are the ones that are still in the queue, and the ones
    // that the queue had to throw away to make room.
    std::lock_guard<std::mutex> lock(mutex_);
    return local_pushed_ - local_matched_;
}

void Mission::FireLocal(const NamedEvent& event) {
    // The guest fires the event of the host in its own bus. The queue push is
    // the function the engine uses to put an event in the bus, so the guest's
    // bus gets exactly the event the host's bus got: the same name, the same
    // text, the same position and the same count. The guest's own matcher
    // then advances the guest's own objective.
    //
    // The firing routine (0x0012B8E0) is not the entry point here: it takes
    // the trigger of the event, and the trigger is a runtime object of the
    // host, whose address says nothing in the guest. What the event carries
    // is what the bus takes, and that is what is replicated.
    uint32_t bus = g_bus.load(std::memory_order_acquire);
    if (!bus) bus = R32(kEventBus);
    if (!bus) {
        LOGE("coop: error epoch=%u what=no_bus", Epoch());
        unpaired_++;
        return;
    }

    // The strings and the position have to live in the guest's memory: the
    // engine copies them from there.
    constexpr uint32_t kNameBytes = 128;
    constexpr uint32_t kTextBytes = 128;
    uint32_t block = mem::AllocSystem(kNameBytes + kTextBytes + 16, 16);
    if (!block) {
        LOGE("coop: error epoch=%u what=no_memory", Epoch());
        unpaired_++;
        return;
    }
    scratch_allocs_++;
    uint32_t name = block;
    uint32_t text = block + kNameBytes;
    uint32_t pos = block + kNameBytes + kTextBytes;
    std::memset(HostPtr(name), 0, kNameBytes);
    std::memset(HostPtr(text), 0, kTextBytes);
    std::memcpy(HostPtr(name), event.name, sizeof(event.name));
    std::memcpy(HostPtr(text), event.text, sizeof(event.text));
    std::memcpy(HostPtr(pos), event.pos, sizeof(event.pos));
    std::memset(static_cast<uint8_t*>(HostPtr(pos)) + sizeof(event.pos), 0, 4);

    // The call into the engine has to happen on the thread that runs the
    // guest, the same way the world layer does it.
    X86Context& ctx = CurrentContext();

    // The window of the replay: the event that comes back from the engine
    // is the answer to this call, and not a new event of the guest. The
    // key of the event that is fired is what tells the two apart, because
    // the window is open and another event of the guest can arrive in it.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        replay_key_ = EventKey(event);
        replay_seen_ = false;
    }
    replaying_.store(true, std::memory_order_release);
    ctx.eax = bus;
    CallGuest(ctx, kQueueEvent, {name, text, pos, event.count});
    replaying_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        replay_key_.clear();
    }

    // The block goes back to the guest's heap. The engine copied the name,
    // the text and the position into its own slot of the bus (the copy of
    // the name is at bus+0x10E4, the text at bus+0x1164 and the position at
    // bus+0x940), so nothing points into the block after the call. Without
    // this every replayed event left 272 bytes of the guest's address space
    // behind.
    mem::FreeSystem(block);
    scratch_frees_++;
}

void Mission::LogSummary() const {
    ObjectiveState state = ReadObjectives();
    LOGI("%s", SummaryLine(Epoch(), state.count, state.done, events_.load(std::memory_order_acquire),
                            unpaired_.load(std::memory_order_acquire),
                            divergent_.load(std::memory_order_acquire))
                       .c_str());
    // The events of the guest's own engine and the ones that found their
    // twin. The difference is the number of events the guest fired that the
    // host's copy never matched: a queue that does not drain is visible
    // here instead of being silent.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        LOGI("coop: twin epoch=%u local=%u matched=%u unmatched=%u", Epoch(), local_pushed_, local_matched_,
             local_pushed_ - local_matched_);
    }
    // The guest's memory that the replayed events used. The two numbers have
    // to be the same: a difference is a leak of the guest's address space.
    LOGI("coop: scratch epoch=%u alloc=%u free=%u", Epoch(), scratch_allocs_.load(std::memory_order_acquire),
         scratch_frees_.load(std::memory_order_acquire));
}

void Mission::LogSummaryOnce() {
    // The summary is printed once: the thread that runs the engine and the
    // thread that draws can both reach it, and the exchange says which of
    // them was first.
    if (summary_.exchange(true, std::memory_order_acq_rel)) return;
    LogSummary();
}

}  // namespace coop
}  // namespace game

namespace {

using game::coop::Mission;

// Completion of an objective. The special primary objective (descriptor flag
// 1) calls the active game mode's vtable+0x18 at 001BA578. Keep that native
// transition pending while the partner is still finishing their own mission.
X86_EXTERN_FUNC(__imp__sub_001BA430);
X86_FUNC(sub_001BA430) {
    if (game::coop::pvp::Enabled()) { ctx.esp += 4; return; }
    if (Mission::Get().DeferExit(ctx.esi, ctx.eax)) {
        ctx.esp += 4;  // native routine has no stack arguments
        return;
    }
    __imp__sub_001BA430(ctx, base);
}

// The level script fires a named event. The body of the routine puts the
// event in the bus, so the hook only watches: the kind of the event is the
// one the routine was called with.
X86_EXTERN_FUNC(__imp__sub_0012B8E0);
X86_FUNC(sub_0012B8E0) {
    if (game::coop::pvp::Enabled()) {
        ctx.esp += 8; // ret 4: native objective announcement text
        return;
    }
    Mission::Get().BeginFire(ctx.eax);
    __imp__sub_0012B8E0(ctx, base);
    Mission::Get().EndFire();
}

// The bus takes an event: the name, the text, the position and the count.
// This is where the event is whole, so this is where it is captured.
X86_EXTERN_FUNC(__imp__sub_0012B790);
X86_FUNC(sub_0012B790) {
    uint32_t bus = ctx.eax;
    uint32_t name = R32(ctx.esp + 4);
    uint32_t text = R32(ctx.esp + 8);
    uint32_t pos = R32(ctx.esp + 0xC);
    uint32_t count = R32(ctx.esp + 0x10);

    char name_text[96] = {0};
    char body_text[96] = {0};
    float where[3] = {0, 0, 0};
    if (name) std::snprintf(name_text, sizeof(name_text), "%s", ReadCString(name, sizeof(name_text) - 1).c_str());
    if (text) std::snprintf(body_text, sizeof(body_text), "%s", ReadCString(text, sizeof(body_text) - 1).c_str());
    if (pos) std::memcpy(where, HostPtr(pos), sizeof(where));

    Mission::Get().OnBusEvent(bus, name_text, body_text, where, count);

    // Keep world/script events intact; only omit the campaign's objective
    // announcement records from the presentation bus in arena modes.
    if (game::coop::pvp::Enabled() &&
        (std::strcmp(name_text, "new primary objective") == 0 ||
         std::strcmp(name_text, "new secondary objective") == 0 ||
         std::strcmp(name_text, "new_primary_objective") == 0 ||
         std::strcmp(name_text, "new_secondary_objective") == 0)) {
        LOGI("pvp: campaign_presentation blocked=objective name=%s", name_text);
        ctx.esp += 20; // ret 16
        return;
    }

    // The guest is not the source: it never publishes anything of its own.
    // Its own events do happen, though: the engine's own logic expects them,
    // and dropping them leaves the mission of the guest in a state the engine
    // does not expect. The copy of the host is only fired when the guest did
    // not have the event by itself.
    __imp__sub_0012B790(ctx, base);
}

// The consumer of the bus: the tick of the mission. It runs on the thread
// that runs the guest, so the events of the host are applied here, before the
// engine reads the bus.
X86_EXTERN_FUNC(__imp__sub_001337C0);
X86_FUNC(sub_001337C0) {
    Mission::Get().ApplyPending();
    __imp__sub_001337C0(ctx, base);
}

}  // namespace

// Campaign script speech action (EDI). State 5 is the native finished
// state, reached when its sound stops. Complete silently in arena modes;
// multiplayer voices use their separate VoiceManager playback path.
X86_EXTERN_FUNC(__imp__sub_001CE930);
X86_FUNC(sub_001CE930) {
    if (game::coop::pvp::Enabled()) {
        if (ctx.edi) W32(ctx.edi + 0x38, 5);
        LOGI("pvp: campaign_presentation blocked=speech");
        ctx.esp += 4; // plain ret
        return;
    }
    __imp__sub_001CE930(ctx, base);
}

// Objective completion toast/flash; this is presentation, not the table
// loader that native-session readiness still needs.
X86_EXTERN_FUNC(__imp__sub_0012C250);
X86_FUNC(sub_0012C250) {
    if (game::coop::pvp::Enabled()) {
        ctx.esp += 8; // ret 4
        return;
    }
    __imp__sub_0012C250(ctx, base);
}

// Native speech conversation playback. ESI is a conversation record;
// state 4 is its successful terminal state (001539E8). Report completion
// without starting the stream, so script callers do not wait on dialogue.
X86_EXTERN_FUNC(__imp__sub_001539A0);
X86_FUNC(sub_001539A0) {
    if (game::coop::pvp::Enabled()) {
        if (ctx.esi) W32(ctx.esi + 0x28, 4);
        ctx.eax = (ctx.eax & 0xFFFFFF00u) | 1;
        ctx.esp += 12; // ret 8
        LOGI("pvp: campaign_presentation blocked=conversation");
        return;
    }
    __imp__sub_001539A0(ctx, base);
}

// Per-frame native speech response/conversation scheduler, distinct from
// script sound actions and from the multiplayer VoiceManager. Resource
// initialization (00154010) is left intact.
X86_EXTERN_FUNC(__imp__sub_001548E0);
X86_FUNC(sub_001548E0) {
    if (game::coop::pvp::Enabled()) {
        static bool logged = false;
        if (!logged) { logged = true; LOGI("pvp: campaign_presentation blocked=speech_scheduler"); }
        ctx.esp += 12; // ret 8
        return;
    }
    __imp__sub_001548E0(ctx, base);
}

// The choices of the screen of the failure (`sub_00124810` registers them):
// `sub_00124190` RestartMission (the gameplay state again, a fresh level),
// `sub_001240D0` ContinueMission (back to the state before) and
// `sub_00124750` QuitFromMissionFailed (the front end). All plain `ret`. In
// the co-op the two sides have to do the same thing (docs/COOP-PLANO.md,
// D10): the host's choice is the room's, the guest's is asked of the host,
// and Continue is a restart (a level that goes on from a different place on
// each side is two games).
namespace {
bool CoopChoice(X86Context& ctx, uint8_t request) {
    auto& adapter = game::coop::Adapter::Get();
    if (!adapter.IsEnabled() || adapter.RunningNative()) return true;
    if (game::coop::World::Get().GetRole() == game::coop::Role::kOffline) return true;
    if (adapter.OnFailureChoice(request)) return true;
    ctx.esp += 4;  // held: the return only
    return false;
}
}  // namespace

X86_EXTERN_FUNC(__imp__sub_00124190);
X86_FUNC(black_sub_00124190) {
    if (!CoopChoice(ctx, net::CoopSession::kRequestRestart)) return;
    __imp__sub_00124190(ctx, base);
}

X86_EXTERN_FUNC(__imp__sub_001240D0);
X86_FUNC(black_sub_001240D0) {
    auto& adapter = game::coop::Adapter::Get();
    if (adapter.IsEnabled() && !adapter.RunningNative() &&
        game::coop::World::Get().GetRole() != game::coop::Role::kOffline) {
        // Continue is a restart in the co-op.
        if (!CoopChoice(ctx, net::CoopSession::kRequestRestart)) return;
        __imp__sub_00124190(ctx, base);
        return;
    }
    __imp__sub_001240D0(ctx, base);
}

X86_EXTERN_FUNC(__imp__sub_00124750);
X86_FUNC(sub_00124750) {
    if (!CoopChoice(ctx, net::CoopSession::kRequestQuit)) return;
    __imp__sub_00124750(ctx, base);
}

// The game's frame, in every mode: the co-op's actions on the mode of the
// game run here, on the engine's thread.
#ifdef BLACK_WEB_MULTIPLAYER
void DirectMapLaunchTick(X86Context&,uint8_t*);
#endif
X86_EXTERN_FUNC(__imp__sub_0020F6A0);
X86_FUNC(black_sub_0020F6A0) {
    game::tdm::lifecycle::EngineFrame();
    game::coop::Adapter::Get().EngineFrame();
#ifdef BLACK_WEB_MULTIPLAYER
    // Native builds inject this at the original function entry, after the
    // lifecycle wrappers above. Preserve that order on the browser target.
    DirectMapLaunchTick(ctx,base);
#endif
    __imp__sub_0020F6A0(ctx, base);
}
