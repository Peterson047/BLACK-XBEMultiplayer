#pragma once
// Co-op mission progress is personal. Each process keeps its own native
// objective table and publishes a summary for the partner's HUD. FE_* / HUD_*
// messages are derived notifications and must never award remote objectives.
// Shared world notifications retain their event/twin handling.
//
// The special primary objective calls the native level transition. Its native
// completion waits until both players reach it, then each process executes the
// exact original routine; no objective state is synthesized by the network.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <chrono>
#include <deque>
#include <mutex>
#include <string>

#include "net/coop_protocol.h"

namespace game {
namespace coop {

// The table of objectives of a level has a handful of entries; 64 is the most
// the state keeps.
constexpr uint32_t kMaxObjectives = 64;

// How many events of the host the mission keeps while it waits for the
// engine's thread to apply them.
constexpr size_t kInboxCapacity = 64;

// How many of the guest's own events are remembered while the host's events
// come in. The queue is searched whole, so it has to hold the events of the
// guest that are still waiting for their twin.
constexpr size_t kLocalEventCapacity = 256;


// One of the level script's named events, as the host sees it and the guest
// fires it again.
//
// The name and the text are the two strings the engine puts in the queue, the
// position is the 16 byte payload and the count is the dword that goes with
// it. The event id is the CRC-32 the engine hashes a name with, so the two
// sides agree on it without exchanging anything.
struct NamedEvent {
    uint32_t event_id = 0;
    uint8_t kind = 0;          // which of the engine's four shapes the event had
    uint32_t count = 0;        // the event's count
    float pos[3] = {0, 0, 0};  // the payload of the event: where it happened
    char name[96] = {0};       // the name of the event: FE_PRIMARYOBJ_DONE and the like
    char text[96] = {0};       // the event's own text
};

// The state of the mission, read from the world.
//
// The table lives at world+0x930 and the count of the objectives at
// world+0x934. Each objective is a record of 12 bytes: the file record it
// came from, a flag and the live state, which is 3 when the objective is
// done. The counters at world+0x938 .. world+0x94C are the totals of the
// categories and do not change while the level runs.
struct ObjectiveState {
    uint32_t count = 0;         // the number of objectives (world+0x934)
    uint32_t done = 0;          // the objectives with the state 3
    uint32_t complete = 0;      // "Objectives Complete": the sum of the counters
    uint32_t counters[6] = {};  // world+0x938 .. world+0x94C
    uint8_t states[kMaxObjectives] = {};  // the state of each objective
    uint8_t flags[kMaxObjectives] = {};   // descriptor+0x15; 0/1 are primary objectives
};

// The pure part. It is in coop_mission_logic.cpp.

// The id of a name: the hash the engine hashes a name with (the table is at
// 0x2AC908, the polynomial is the usual reflected one). The engine hashes
// every byte of the name, the zero at the end is not part of it, so this is
// the engine's own id of the name.
uint32_t NameHash(const char* name, size_t length);

// The twin check: does the guest's own engine already have this event?
//
// The key of an event is its name, its text and its count. The queue of the
// guest's own events is searched whole and the element that matches is the
// one that is erased: the two copies of the level run different scripts, so
// the two sequences do not match one by one. True when the guest already
// had the event, and then the copy of the host is not fired again, or the
// objective would be counted twice.
bool MatchTwin(std::deque<std::string>* local_events, const std::string& key);

// The objectives with the state 3.
uint32_t CountDone(const ObjectiveState& state);

// "Objectives Complete": the sum of the counters, the way the engine sums
// them (sub_001BE460).
uint32_t SumCounters(const ObjectiveState& state);

// True when the two readings of the mission are the same.
bool SameObjectives(const ObjectiveState& a, const ObjectiveState& b);

// True when all primary objectives are complete; optional categories do not block.
bool MissionFinished(const ObjectiveState& state);

// What the mission does with an event that arrives from the host.
//
// The mission acts on the events of the level script and on the end of the
// mission. The damage of an actor is the world layer's business: when it took
// a place in the mission's inbox, sixty four hits were enough to push out the
// event of a mission, and the mission stopped advancing on the guest.
enum class EventQueueing {
    kQueue,   // the mission acts on it
    kIgnore,  // it is not the mission's business
    kFull,    // the inbox is full: the event is dropped and counted
};
EventQueueing DecideQueueing(uint8_t event_type, size_t inbox_size, size_t capacity);

// The summary line of the session, in the log's vocabulary.
std::string SummaryLine(uint32_t epoch, uint32_t objectives, uint32_t done, uint32_t events, uint32_t unpaired,
                         uint32_t divergent);

// Engine callbacks run on the guest thread. Pump publishes each player's own
// progress, while ApplyPending commits remote events on that engine thread.
// The host releases the exit barrier once both native exit requests arrived.
class Mission {
public:
    static Mission& Get();

    // Which side this process is. The host decides; the guest reacts.
    // The thread that draws sets it and the thread that runs the engine reads
    // it, so it is atomic.
    void SetHost(bool host);
    bool IsHost() const { return host_.load(std::memory_order_acquire); }

    // The round. Everything that crosses the wire carries it. The guest stops
    // letting its own events happen once the round is known: the host's world
    // is the authority.
    // The round is written by the thread that draws and read by the thread
    // that runs the engine, so it is atomic.
    void SetEpoch(uint32_t epoch) { epoch_.store(epoch, std::memory_order_release); }
    uint32_t Epoch() const { return epoch_.load(std::memory_order_acquire); }

    // A new round: the counters start again and nothing of the last one is
    // left waiting.
    void ResetRound(uint32_t epoch);

    // The host: the engine fired a named event. It waits for the network.
    void OnNamedEvent(const NamedEvent& event);

    // The engine's calls into the mission layer. The hooks of the mission
    // call these; nothing else does.
    //
    // The level script is firing a named event: the kind of it, for the log.
    void BeginFire(uint32_t kind);
    void EndFire();
    // The bus took an event: the name, the text, the position and the count.
    void OnBusEvent(uint32_t bus, const char* name, const char* text, const float pos[3], uint32_t count);

    // The host: the level is over.
    void OnMissionEnded();

    // The guest: an event of the host arrived. It waits for the guest thread.
    void ApplyEvent(const net::coop::Event& event);

    // The host: the next event to publish. False when there is none.
    bool NextEvent(net::coop::Event* out);

    // The state of the mission in this process, read from the world.
    ObjectiveState ReadObjectives() const;

    // The guest: what the host says the state of the mission is.
    void SetRemoteState(uint32_t count, uint32_t done);

    // Compares the state of this process with the host's. True when they are
    // the same. A difference is logged and counted.
    bool CompareState();

    // Watches the state of the objectives and the end of the mission, once a
    // frame. It reads the table of the objectives, which is the engine's
    // memory, so it runs on the thread that draws, the same way the
    // The engine's memory is read from more than one thread. The state it keeps is under the
    // lock, because the thread that runs the engine writes part of it.
    void Pump();

    // The guest: the events of the host that arrived, applied in the guest's
    // own bus. It has to run on the thread that runs the engine: the call
    // into the engine is not safe anywhere else. When there is no such
    // thread, the events wait for one.
    void ApplyPending();
    // BLACK_COOP_TEST_EXIT=<frame>: the native completion of an exit
    // objective, on each side, to measure the barrier of two.
    void TestExit();

    // The counters of the session. They are read by the thread that draws,
    // while the thread that runs the engine writes them, so they are read
    // under the lock.
    uint32_t Events() const { return events_.load(std::memory_order_acquire); }
    uint32_t Unpaired() const { return unpaired_.load(std::memory_order_acquire); }
    uint32_t Divergent() const { return divergent_.load(std::memory_order_acquire); }

    // The events of the guest's own engine that the host's copy never
    // matched: the queue of the guest's own events does not drain. It is
    // not an error (the two copies of the level run different scripts), but
    // a queue that grows is a sign that the two sides do not agree, so it
    // is counted and shown.
    uint32_t Unmatched() const;

    // The exit barrier was released and the original native transition ran.
    bool Ended() const { return ended_.load(std::memory_order_acquire); }
    // The co-op was lost: one of the two participants died. The mission is
    // NOT over - it was not finished - but the round is.
    bool Failed() const { return failed_.load(std::memory_order_acquire); }
    // The host: the partner died, and the mission is lost.
    void Fail();
    // The local protagonist died (docs/COOP-PLANO.md, D3): on the host the
    // co-op is lost at once; on the guest the death rides on the summary
    // the guest sends (MissionProgress, bit 1 of object_type) and the host
    // loses the co-op when it reads it.
    void ProtagonistDied();
    // The engine's thread: the engine asked for its own screen of the
    // failure (the bit 0 of the gameplay state's asks, or the failure's
    // state already current) while the co-op was not lost. That is a death
    // of this side that the life did not show: it is the D10 death.
    void WatchNativeFailure();
    // The engine's thread: a lost co-op takes this side to the native screen
    // of the failure (the game mode's state at [0x2D45F0]+0x2103C) through
    // the native death of its protagonist.
    void EnterFailedScreen();
    bool FailedScreen() const { return failed_entered_.load(std::memory_order_acquire); }

    // The engine reached the special primary objective which leaves the level.
    // Defer its native completion until the partner reaches their own exit.
    bool DeferExit(uint32_t objective, uint32_t text);
    ObjectiveState RemoteObjectives() const;
    bool WaitingForPartner() const { return exit_requested_.load() && !release_exit_.load(); }

    // The summary of the session, at the end of it.
    void LogSummary() const;

    // The summary, once. The mission prints it when the level is over; the
    // network adapter can call it when the session ends.
    void LogSummaryOnce();

private:
    Mission() = default;

    // The guest fires the event of the host in its own bus.
    void FireLocal(const NamedEvent& event);

    // The key of an event: the name, the text and the count. Two events with
    // the same key are the same event.
    static std::string EventKey(const NamedEvent& event);

    // True when the guest's own engine already fired this event.
    bool HasTwin(const NamedEvent& event);

    // The two sides do not agree about the state of the mission. The same
    // divergence is only counted and logged once.
    void NoteDivergence(uint32_t host_count, uint32_t host_done, const ObjectiveState& local);

    std::atomic<bool> host_{true};
    std::atomic<uint32_t> epoch_{0};

    // The counters are counted by the thread that runs the engine and read by
    // the thread that draws, so they are atomic.
    std::atomic<uint32_t> events_{0};     // the events the host published or the guest applied
    std::atomic<uint32_t> unpaired_{0};   // the events the host had and the guest did not
    std::atomic<uint32_t> divergent_{0};  // the divergences found

    bool has_remote_ = false;
    uint32_t remote_count_ = 0;
    uint32_t remote_done_ = 0;

    // The kind of the event being fired. The script of the level fires it
    // and the bus takes it, and the two are not the same call, so the bytes
    // are atomic: they are written by one thread and read by another.
    std::atomic<uint8_t> kind_{0};
    std::atomic<bool> has_kind_{false};

    // The guest is firing an event of the host in its own bus. The window
    // is open only around the call into the engine, and the key of the
    // event being fired is under the lock, with the flag that says the
    // engine already gave it back.
    std::atomic<bool> replaying_{false};
    std::string replay_key_;
    bool replay_seen_ = false;
    // The end of the mission and the summary are written by the thread that
    // runs the engine and by the thread that draws, so they are atomic.
    std::atomic<bool> ended_{false};    // the mission was already announced as over
    std::atomic<bool> failed_{false};   // the co-op was lost: a participant died
    std::atomic<bool> failed_entered_{false};  // this side is on the screen of the failure
    std::atomic<bool> local_kill_done_{false};  // this side's protagonist was made to die
    bool failure_asked_ = false;                 // the engine's thread only
    std::chrono::steady_clock::time_point killed_at_{};
    std::atomic<bool> summary_{false};  // the summary of the session was already printed
    bool divergence_logged_ = false;  // the last divergence was already logged
    uint32_t divergence_count_ = 0;   // the state of the host in that divergence
    uint32_t divergence_done_ = 0;
    bool objective_logged_ = false;   // the state of the mission was already logged
    ObjectiveState published_state_{};
    ObjectiveState remote_state_{};
    std::atomic<bool> exit_requested_{false};
    std::atomic<bool> release_exit_{false};
    bool remote_exit_ = false;
    bool exit_announced_ = false;
    std::atomic<bool> local_dead_{false};
    bool dead_announced_ = false;
    bool test_exit_done_ = false;
    uint32_t pending_exit_objective_ = 0;
    uint32_t pending_exit_text_ = 0;

    // The guest's memory that the replayed events needed, and that went back
    // to the guest's heap. The two numbers have to be the same: a difference
    // is a leak of the guest's address space.
    std::atomic<uint32_t> scratch_allocs_{0};
    std::atomic<uint32_t> scratch_frees_{0};

    // The lock of the state that two threads touch: the thread that runs the
    // engine (which fires the events of the level script) and the thread that
    // draws (which reads the counters of the session).
    mutable std::mutex mutex_;
    std::deque<net::coop::Event> outbox_;  // the events the host has to publish
    std::deque<net::coop::Event> inbox_;   // the events the guest has to apply
    // The events the guest's own engine fired, in order. The event of the
    // host that has a twin in here is the one the guest already had: it is
    // not fired again, or the objective would be counted twice.
    //
    // The two counters are the events that came and the ones that found
    // their twin: the difference is the number of events of the guest that
    // the host's copy never matched, and it is what says that the queue is
    // not draining.
    std::deque<std::string> local_events_;
    uint32_t local_pushed_ = 0;  // the events the guest's own engine fired
    uint32_t local_matched_ = 0;  // the ones that found their twin
};
}  // namespace coop
}  // namespace game
