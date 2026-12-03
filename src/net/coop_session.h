#pragma once

// The co-op session: the conversation between the host and the guests.
//
// The host owns the world and the guest reacts to it, so the room, the
// snapshot and the world events travel host to guest, and only the ready and
// the acknowledgement travel the other way.
//
// Nothing here knows about the game. The world layer feeds the session a
// snapshot to send and receives the snapshot and the events the host sent.
//
// The design is in .agents/teamwork/coop/PROTOCOL.md.

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <vector>

#include "net/coop_protocol.h"
#include "net/coop_replication_wire.h"
#include "net/network.h"

namespace net {

// What the transport hands the session when a co-op packet arrives. The
// payload is the bytes after the packet header. The player id is the one the
// transport matched to the address the packet came from, so a guest can
// never speak for another one.
class CoopHandler {
public:
    virtual ~CoopHandler() = default;
    virtual void OnCoopRoom(const uint8_t* data, size_t size) = 0;
    virtual void OnCoopReady(uint8_t player_id, const uint8_t* data, size_t size) = 0;
    virtual void OnCoopSnapshot(const uint8_t* data, size_t size) = 0;
    virtual void OnCoopEvent(const uint8_t* data, size_t size) = 0;
    virtual void OnCoopCommand(uint8_t, const uint8_t*, size_t) {}
    // The pose the host confirmed for the partner. It only travels host to
    // guest, so the default does nothing: a handler that does not know the
    // pose ignores it.
    virtual void OnCoopPose(const uint8_t*, size_t) {}
    // The records of the world v2 (MsgType::CoopWorld), host to guest.
    virtual void OnCoopWorld(const uint8_t*, size_t) {}
    virtual void OnCoopAck(uint8_t player_id, const uint8_t* data, size_t size) = 0;
    virtual void OnCoopInput(uint8_t player_id, const uint8_t* data, size_t size) = 0;
    virtual void OnCoopInputAccepted(const uint8_t* data, size_t size) = 0;
};

class CoopSession : public CoopHandler {
public:
    explicit CoopSession(NetworkManager& network);
    ~CoopSession() override;

    // The session does nothing until it is enabled, so the path before it is
    // untouched when the co-op is off.
    void SetEnabled(bool enabled);
    // Set before enabling on the host. Guests adopt the host's room mode.
    void SetGameMode(coop::GameMode mode) {
        if (!IsEnabled()) game_mode_.store(mode, std::memory_order_release);
    }
    coop::GameMode GetGameMode() const { return game_mode_.load(std::memory_order_acquire); }
    bool IsEnabled() const { return enabled_.load(std::memory_order_acquire); }

    // The tick. The host publishes the room and the snapshot and resends what
    // was not acknowledged; the guest answers and applies what arrived. It
    // ends with a Flush.
    void Update(float dt);
    // The packets the other threads only queued go out: the events, the
    // poses, the answer to the input and the guest's acknowledgement.
    //
    // The engine's thread never sends: it publishes into the queues, under
    // the session's lock alone, and this sends them from the thread that
    // runs the session. It is never called from inside a transport callback
    // (the transport's lock is held there), so the lock of the sending is
    // only ever taken before the transport's, never after it.
    void Flush();

    // What the world layer calls.
    // The host hands over the snapshot of the world; it goes out at 10 Hz.
    void PublishSnapshot(const coop::Snapshot& snapshot);
    // The host hands over an event of the world. The session gives it the
    // next sequence number and keeps it until the guest acknowledges it. It
    // only queues: the packet goes out in the next Flush, so any thread may
    // call it, the engine's included.
    void PublishEvent(const coop::Event& event);
    bool SubmitCommand(const coop::Event& command);
    size_t PendingCommandCount() const {
        std::lock_guard<std::mutex> lock(mutex_); return pending_commands_.size();
    }
    using CommandHandler = std::function<bool(const coop::Event&)>;
    void SetCommandHandler(CommandHandler handler) { command_handler_ = std::move(handler); }
    void OnCoopCommand(uint8_t player_id, const uint8_t* data, size_t size) override;

    // Guest-to-host input intent. The session id and epoch must be the ones
    // most recently published by the host; the packet's player_id remains
    // transport metadata, not an identity claim.
    bool SendPlayerInput(const coop::PlayerInput& input);

    // Host-side mailbox between the network/UI update and engine simulation
    // ticks. Each drain returns zero or one latest-state command: held/move use
    // the newest sample, pressed edges are ORed, and look deltas are accumulated
    // with clamping. Do not call engine code from packet handling or under lock.
    std::vector<coop::PlayerInput> TakeRemoteInputs();
    // Called by the host simulation tick after it consumes the queued input.
    // This confirms sequence/frame only and does not claim a pawn moved.
    bool ConfirmRemoteInput(uint8_t player_id, const coop::PlayerInput& input, uint32_t host_frame);
    bool GetLastAcceptedInput(coop::InputAccepted* out) const;

    // The pose of the partner, as the host confirmed it.
    //
    // The host owns the pose: the guest says what it wants to do and the
    // host says where that became. The host publishes it from the world
    // layer and the guest reads it from there, so neither of them has to
    // know the room, the round or the number of the pose: the session
    // fills those.
    //
    // The pose is a state and not an event: the newest one wins, a lost
    // one is replaced by the next one, and it does not go through the
    // machinery of the events (the number of the events, the list of what
    // was not acknowledged and the holes of the sequence). Nothing is kept
    // for later and nothing is resent: the host publishes the pose again
    // in the next tick.
    //
    // Only the host publishes. The guest only reads. The pose is queued (the
    // newest one of each player wins) and goes out in the next Flush; true
    // when it was queued.
    bool PublishPlayerPose(const coop::PlayerPose& pose);
    // The guest: the last pose the host confirmed. False when no pose has
    // arrived yet. The host has no pose of its own: it publishes them.
    // The last pose the host confirmed for a player: 0 is the host itself
    // and 1 is the guest. The guest reads the pose of the host, which is
    // the body it shows; the host reads the pose of the guest, which is
    // the body it shows.
    bool GetLastPlayerPose(uint8_t player_id, coop::PlayerPose* out) const;
    // The poses that went out and the ones that arrived. They are counted
    // under the lock, because the world layer publishes from its own
    // thread.
    uint32_t GetSentPoseCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return sent_poses_;
    }
    uint32_t GetReceivedPoseCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return received_poses_;
    }

    // The world replication v2 (docs/COOP-REPLICACAO-V2.md). The host's
    // engine thread hands over the encoded parts of one snapshot of the
    // world (WorldHeader + records each); the session stamps the room and
    // the round into the header and only queues them: the next Flush sends.
    // The two newest sets are kept, an older one waiting is dropped
    // (world_sets_dropped). False when not the host or not in a round.
    bool PublishWorldParts(std::vector<std::vector<uint8_t>> parts);
    // The guest: a decoded part of the room and round of this session, on
    // the thread of the network.
    using WorldHandler = std::function<void(const coop::repl::DecodedPart& part)>;
    void SetWorldHandler(WorldHandler handler) { world_handler_ = std::move(handler); }
    uint32_t GetWorldSetsDropped() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return world_sets_dropped_;
    }
    // The bytes of the world that went out (the host) or came in (the guest),
    // the packet header and UDP not counted.
    uint64_t GetWorldBytes() const { return world_bytes_.load(std::memory_order_acquire); }
    uint32_t GetWorldParts() const { return world_parts_.load(std::memory_order_acquire); }
    // The guest: parts refused (decode, room or round).
    uint32_t GetWorldRefused() const { return world_refused_.load(std::memory_order_acquire); }

    // What the world layer listens to.
    using SnapshotHandler = std::function<void(const coop::Snapshot& snapshot)>;
    using EventHandler = std::function<void(const coop::Event& event)>;
    using RoundHandler = std::function<void(uint32_t start_epoch, bool started)>;
    void SetSnapshotHandler(SnapshotHandler handler) { snapshot_handler_ = std::move(handler); }
    void SetEventHandler(EventHandler handler) { event_handler_ = std::move(handler); }
    void SetRoundHandler(RoundHandler handler) { round_handler_ = std::move(handler); }

    // How long a peer may be quiet. A peer that is loading a level does not
    // answer for a while, and a mission has hitches of its own (a level
    // section that streams in, a restart), so the timeout follows the phase.
    // The test needs to be able to shorten it.
    void SetTimeouts(float lobby_seconds, float loading_seconds, float mission_seconds = 15.0f);

    // The host names the mission. The guests load it and answer.
    void HostStartMission(uint8_t mission_id);
    // After a lost round (docs/COOP-PLANO.md, D10): the host restarts the
    // level - the room goes back to loading, the loaded bits are cleared, and
    // the next round starts when both sides have the level again - or the
    // two leave it (the room goes to the lobby).
    void HostRestartMission();
    void HostQuitMission();
    // the host goes to another level (map rotation): everyone loads it, a new round starts
    void HostChangeMission(uint8_t mission_id);
    bool StartRoundWithLoaded(bool wait_for_players = false);  // host: a map change that timed out starts with who loaded
    // The guest's choice on the screen of the failure: the round is over, so
    // it rides on the guest's ready message (ReadyState::reserved) until the
    // room changes. 1 restart, 2 quit. The host takes it once.
    enum : uint8_t { kRequestNone = 0, kRequestRestart = 1, kRequestQuit = 2 };
    void GuestRequest(uint8_t request);
    uint8_t TakeGuestRequest() { return guest_request_.exchange(kRequestNone, std::memory_order_acq_rel); }
    // The guest says it finished loading the level.
    void SetLoaded(bool loaded);
    // The peer is ready: the level is loaded and the round can begin.
    void SetReady(bool ready);
    // The host: the mission is over and the round ends.
    void EndRound();

    coop::Phase GetPhase() const { return phase_.load(std::memory_order_acquire); }
    uint32_t GetStartEpoch() const { return start_epoch_.load(std::memory_order_acquire); }
    // The room as the guest last saw it.
    const coop::Room& GetRoom() const { return room_; }
    uint8_t GetMissionId() const { return mission_id_.load(std::memory_order_acquire); }
    // The host: the players whose level is loaded (bit 0 is the host).
    uint8_t GetLoadedMask() const { return loaded_mask_.load(std::memory_order_acquire); }

    // What went wrong, and how much. A silent divergence is the worst
    // outcome, so these are visible.
    //
    // A hole in the sequence is not a divergence. The host publishes from two
    // threads, so the packet of the sequence 6 can reach the guest before the
    // one of the sequence 5; the guest waits for the 5 and the hole closes.
    // That is a hiccup, and it is counted apart. A hole that is never filled
    // is a divergence: the two sides do not have the same world.
    uint32_t GetDivergenceCount() const { return divergence_count_; }
    // The holes in the sequence, filled or not.
    uint32_t GetHoleCount() const { return hole_count_; }
    uint32_t GetStaleCount() const { return stale_count_; }
    uint32_t GetAppliedEventCount() const { return applied_events_; }
    // The counters that the other threads touch are read under the lock.
    uint32_t GetSentEventCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return sent_events_;
    }
    uint32_t GetUnackedCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<uint32_t>(unacked_.size());
    }
    uint32_t GetDroppedEventCount() const { return dropped_events_; }
    // The input samples the host refused: a wrong round, a wrong room, or a
    // sequence that was not newer than the last one. A guest that keeps
    // sending samples the host refuses is otherwise invisible.
    uint32_t GetDroppedInputCount() const { return dropped_inputs_; }
    // The events that were not published because there was no round. The
    // count is made by the thread that runs the engine, so it is atomic.
    uint32_t GetSkippedEventCount() const { return skipped_events_.load(std::memory_order_acquire); }
    uint32_t GetSentSnapshotCount() const { return sent_snapshots_; }
    // The host: the rooms that went out, forced or not.
    uint32_t GetSentRoomCount() const { return sent_rooms_; }
    uint32_t GetReceivedSnapshotCount() const { return received_snapshots_; }
    // The guest: the snapshots (or parts of one) that were dropped because a
    // newer one had already been applied, and the snapshots of more than one
    // part that never had all their parts.
    uint32_t GetStaleSnapshotCount() const { return stale_snapshots_; }
    uint32_t GetIncompleteSnapshotCount() const { return incomplete_snapshots_; }
    // The guest: the events that arrived too far ahead of the sequence to be
    // kept. The host resends them, so this is a cost and not a divergence.
    uint32_t GetOverflowEventCount() const { return overflow_events_; }
    // The number of the events that crossed to the other side.
    //
    // The guest counts the events it applied, and the host counts the events
    // the guest acknowledged. It is the same number on the two sides, and it
    // is the number that says whether the two sides handled the same events:
    // the host publishes a few events more than the guest applies, because
    // the guest leaves the session a little before the host does, and the
    // event that was on its way is counted by one side only.
    // Whether an event the host published still waits for the guest's
    // acknowledgement.
    bool HasUnacked() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return !unacked_.empty();
    }
    uint32_t GetCrossedEventCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (IsHost()) return crossed_events_;
        return applied_events_;
    }
    // The acknowledgements the guest sent. A repeated event is acknowledged
    // again, so a lost acknowledgement does not become a resend that never
    // ends.
    uint32_t GetAckCount() const { return acks_sent_; }

    // The transport calls these.
    void OnCoopRoom(const uint8_t* data, size_t size) override;
    void OnCoopReady(uint8_t player_id, const uint8_t* data, size_t size) override;
    void OnCoopSnapshot(const uint8_t* data, size_t size) override;
    void OnCoopEvent(const uint8_t* data, size_t size) override;
    void OnCoopPose(const uint8_t* data, size_t size) override;
    void OnCoopWorld(const uint8_t* data, size_t size) override;
    void OnCoopAck(uint8_t player_id, const uint8_t* data, size_t size) override;
    void OnCoopInput(uint8_t player_id, const uint8_t* data, size_t size) override;
    void OnCoopInputAccepted(const uint8_t* data, size_t size) override;

private:
    bool IsHost() const { return network_.GetMode() == NetMode::Host; }
    bool IsGuest() const { return network_.GetMode() == NetMode::Client; }

    void PublishRoom(bool force = false);
    void TryStartRound();
    void SendReady();
    void SendSnapshot();
    // to: a bit per guest slot; 0xFF broadcasts to every client
    void SendEvent(const coop::Event& event, uint8_t to = 0xFF);
    void SendWorldParts(const std::vector<std::vector<uint8_t>>& parts);
    bool SendPose(const coop::PlayerPose& pose, uint8_t target_player_id = 0);
    // The guest: a whole snapshot, in the order of the sequence.
    void DeliverSnapshot(const coop::Snapshot& snapshot);
    float PeerTimeout() const;
    uint32_t ResendIntervalMs() const;
    // The guest tells the host how far it got.
    void SendAck();
    void ResendUnacked();
    void StartRound();
    void ApplyEvent(const coop::Event& event);
    void DrainPending();
    // The guest: does the host know that this process is on it?
    bool NeedsReady() const;
    // The acknowledgement of an input, on the wire. The caller has already
    // checked the round and the room.
    bool SendInputAccepted(uint8_t player_id, const coop::InputAccepted& accepted);

    NetworkManager& network_;

    // The state of the session is read by the thread that publishes the
    // events of the world (the thread that runs the engine) and written by
    // the thread that runs the session (the thread that draws), so the three
    // that both of them touch are atomic.
    std::atomic<bool> enabled_{false};
    std::atomic<coop::GameMode> game_mode_{coop::GameMode::Coop};
    std::atomic<coop::Phase> phase_{coop::Phase::Idle};
    // The id of the room. The world layer reads it from the engine's
    // thread, and the draw thread writes it when the session is set up, so
    // it is atomic.
    std::atomic<uint32_t> session_id_{0};
    uint32_t revision_ = 0;
    std::atomic<uint32_t> start_epoch_{0};
    std::atomic<uint32_t> guest_session_id_{0};
    std::atomic<uint8_t> mission_id_{0};

    // The host's view of the room.
    uint8_t present_mask_ = 0;
    uint8_t ready_mask_ = 0;
    // atomic: the match layer reads it from the engine's thread
    std::atomic<uint8_t> loaded_mask_{0};

    // The room as the host last published it, so the revision only moves
    // when the room really changes.
    coop::RoomState published_{};

    // The guest's view of the room.
    coop::Room room_{};
    uint32_t room_revision_ = 0;
    bool loaded_ = false;
    bool ready_ = false;

    // The snapshot the world layer handed over. It goes out as soon as it
    // arrives: the world layer already decides how often the world is read.
    coop::Snapshot pending_snapshot_{};
    bool has_snapshot_ = false;

    // The events the host sent and the guest has not acknowledged.
    struct PendingEvent {
        coop::Event event{};
        uint32_t seq = 0;
        bool sent = false;  // the packet went out
        uint32_t sent_ms = 0;  // when it last went out
        bool resent = false;   // an acknowledgement of a resent event says nothing of the round trip
        uint16_t resends = 0;  // given up past kMaxResendsPerEvent: a guest that never answers cannot hold it forever
    };
    // The lock of the state that two threads touch: the thread that publishes
    // the events of the world (the engine's thread, inside the damage
    // routine) and the thread that runs the session (the thread that draws).
    // It is never held while a packet goes out, because the transport has its
    // own lock and calls back into the session with it held: the transport's
    // lock can be held when this one is taken, never the other way round.
    mutable std::mutex mutex_;
    std::vector<PendingEvent> unacked_;
    // How far each guest acknowledged. An event leaves unacked_ only once
    // every guest that counts has it: with three or more players, one
    // guest's acknowledgement must not stop the resend another one needs.
    // A guest counts from the start of the round, or (joined later) from
    // its first acknowledgement; a new connection starts uncounted.
    uint32_t acked_seq_[kMaxPlayers]{};
    bool ack_counted_[kMaxPlayers]{};
    uint32_t ack_join_[kMaxPlayers]{};
    // NetworkManager::Update handles datagrams on the UI/render thread while
    // the engine simulation tick drains this mailbox on its own thread.
    // Keep the queue bounded so a slow engine tick cannot grow memory forever.
    static constexpr size_t kMaxRemoteInputQueue = 64;
    std::deque<coop::PlayerInput> remote_inputs_;
    uint32_t last_remote_input_seq_ = 0;
    bool have_remote_input_seq_ = false;
    // The last sequence the host answered. Zero is "none": the sequence of
    // an input is never zero. It is atomic because the world layer can
    // reach the answer from more than one thread, and the answer of a
    // sequence has to happen once.
    std::atomic<uint32_t> last_host_accepted_input_seq_{0};
    uint32_t last_sent_input_seq_ = 0;
    bool have_sent_input_seq_ = false;
    coop::InputAccepted last_accepted_input_{};
    bool have_last_accepted_input_ = false;
    // The pose the host confirmed for the partner. Only the newest one is
    // kept: the pose is a state, so a lost one is replaced by the next one
    // and an old one that arrives late is dropped.
    // The last pose of each player, supporting up to 8 players.
    static constexpr size_t kPosePlayers = net::kMaxPlayers;
    coop::PlayerPose last_player_pose_[kPosePlayers]{};
    bool have_last_player_pose_[kPosePlayers]{};
    // The number of the last pose the guest took. It is what tells a new
    // pose from one that repeats itself, and it belongs to the round.
    uint32_t last_pose_seq_[kPosePlayers]{};
    bool have_last_pose_seq_[kPosePlayers]{};
    // The number the host gives to the poses of the round. It is monotonic
    // inside the round and starts over in the next one.
    uint32_t next_pose_seq_ = 0;
    uint32_t sent_poses_ = 0;
    uint32_t received_poses_ = 0;
    // The host: the newest pose of each player that is waiting for the next
    // Flush, and the newest answer to the input.
    coop::PlayerPose queued_pose_[kPosePlayers]{};
    bool have_queued_pose_[kPosePlayers]{};
    coop::InputAccepted queued_accepted_{};
    uint8_t queued_accepted_player_ = 0;
    bool have_queued_accepted_ = false;
    uint32_t next_event_seq_ = 0;
    float resend_timer_ = 0.0f;
    // The host's estimate of the round trip, from the acknowledgements of
    // the events that went out once. Zero until the first one.
    float srtt_ms_ = 0.0f;

    // The events that have a number but have not gone out yet. The packets go
    // out in the order of this list, so the guest never sees a hole because
    // two threads published at the same time.
    //
    // The lock of the sending is its own, and it is only about the order of
    // the packets. Only Flush takes it, and Flush runs on the thread of the
    // session and never inside a transport callback, so the order is always
    // this lock, then the session's (briefly, to take the queues, and let go
    // before any packet goes out), then the transport's. The engine's
    // thread never takes it: its publishers only queue, under the session's
    // lock. The transport calls back into the session with its own lock held
    // and never reaches this one, so the two orders cannot cross.
    std::mutex send_mutex_;
    std::vector<coop::Event> to_send_;

    // The guest's view of the events: the last one applied, and the ones
    // that arrived early and wait for their turn.
    uint32_t last_applied_seq_ = 0;
    // A guest that joins a round already in progress (it never saw the round
    // load) has missed the events before it: the first event it receives
    // sets where its sequence starts, instead of waiting for event 1 forever.
    bool adopt_event_base_ = false;
    std::map<uint32_t, coop::Event> pending_events_;
    // How far ahead of the sequence an event is kept. One further ahead is
    // dropped: the host resends it once the hole closes.
    static constexpr uint32_t kMaxPendingEvents = 256;
    uint32_t overflow_events_ = 0;
    // The guest acknowledges once per tick, whatever the number of events
    // that arrived in it: the acknowledgement says "up to here".
    std::atomic<bool> ack_due_{false};

    // The host: the number of the snapshots of the round.
    uint32_t next_snapshot_seq_ = 0;
    // The guest: the last snapshot it applied, and the one it is putting
    // together from its parts. Only the thread of the network touches them.
    uint32_t last_snapshot_seq_ = 0;
    bool have_snapshot_seq_ = false;
    struct Assembly {
        bool active = false;
        uint32_t seq = 0;
        uint8_t parts = 0;
        uint16_t total = 0;
        uint32_t received = 0;  // a bit per part
        uint32_t actors = 0;
        coop::Snapshot snapshot{};
    };
    Assembly assembly_{};
    uint32_t stale_snapshots_ = 0;
    uint32_t incomplete_snapshots_ = 0;

    // The holes of the sequence: the numbers that are missing and the ones
    // that turned up. A hole that turns up is a hiccup; a hole that does not
    // is a divergence.
    std::set<uint32_t> open_holes_;
    std::vector<uint32_t> filled_holes_;
    uint32_t hole_count_ = 0;
    uint32_t divergence_count_ = 0;
    uint32_t stale_count_ = 0;
    uint32_t applied_events_ = 0;
    uint32_t sent_events_ = 0;
    // The events the guest acknowledged: the number of the events that
    // crossed, seen from the host.
    uint32_t crossed_events_ = 0;
    // The events that were published outside a round and did not go out. The
    // thread that runs the engine counts them, so the count is atomic.
    std::atomic<uint32_t> skipped_events_{0};
    // The host: the events of the world made while the level is in and the
    // round has not started yet - the level script makes its first soldiers
    // while the host waits for the guest to be ready, and the guest never
    // had them. They go out first, in their order, when the round starts.
    std::vector<coop::Event> early_events_;
    std::atomic<uint8_t> guest_request_{0};  // the host: the guest's choice
    uint8_t request_ = 0;                    // the guest: its choice, until the room moves
    float request_timer_ = 0.0f;
    uint32_t dropped_events_ = 0;
    // The input samples the host refused. The thread of the network counts
    // them, so the count is atomic.
    std::atomic<uint32_t> dropped_inputs_{0};
    uint32_t sent_snapshots_ = 0;
    uint32_t received_snapshots_ = 0;
    uint32_t sent_rooms_ = 0;
    uint32_t last_logged_room_ = 0;
    uint32_t acks_sent_ = 0;
    float room_timer_ = 0.0f;
    // The clock of the guest's "I am on it": the datagram that says it can
    // be lost, and the pair would wait for it for the rest of the session.
    float ready_timer_ = 0.0f;

    float lobby_timeout_ = 5.0f;
    float loading_timeout_ = 30.0f;
    float mission_timeout_ = 15.0f;

    void PumpCommands(float dt);
    CommandHandler command_handler_;
    std::map<uint32_t, coop::Event> commands_[kMaxPlayers];
    std::vector<coop::Event> pending_commands_;
    uint32_t next_command_ = 0;
    uint32_t last_command_[kMaxPlayers]{};
    // The join count of each player when its commands were last numbered:
    // a player who joined again numbers its commands from one.
    uint32_t command_join_[kMaxPlayers]{};
    float command_timer_ = 0.0f;
    uint32_t sent_command_ = 0; // the newest command sent at least once

    // The host: the sets of parts of the world waiting for the next Flush.
    static constexpr size_t kMaxWorldSets = 2;
    std::deque<std::vector<std::vector<uint8_t>>> world_sets_;
    uint32_t world_sets_dropped_ = 0;
    std::atomic<uint64_t> world_bytes_{0};
    std::atomic<uint32_t> world_parts_{0};
    std::atomic<uint32_t> world_refused_{0};
    WorldHandler world_handler_;

    SnapshotHandler snapshot_handler_;
    EventHandler event_handler_;
    RoundHandler round_handler_;
};

}  // namespace net
