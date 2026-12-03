#include "net/coop_session.h"

#include "core/log.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>

namespace net {
namespace {

// How often the host looks at the events that were not acknowledged. Each
// one goes out again when the round trip says it should have been
// acknowledged by now (ResendIntervalMs), and no more than kMaxResends of
// them in one look, so a guest that stopped answering does not turn every
// tick into a burst of the whole list.
constexpr float kResendTick = 0.05f;
constexpr uint32_t kDefaultResendMs = 200;
constexpr uint32_t kMinResendMs = 100;
constexpr uint32_t kMaxResendMs = 1000;
constexpr size_t kMaxResends = 16;
// Resends of one event before the host gives up on it: about 30 s at the fastest interval.
constexpr uint16_t kMaxResendsPerEvent = 300;
// How often the host's room goes out when it did not change.
constexpr float kRoomInterval = 0.5f;
// A browser on a cold disc cache fetches the level over HTTP while joining.
constexpr float kLateLoadTimeout = 60.0f;
// How often the guest says it is on it. The datagram can be lost, and the
// pair would wait for it for the rest of the session.
constexpr float kReadyInterval = 0.5f;

// The host has one remote peer for now: the guest is the player 1. The
// pose of the partner is the one of that peer.
constexpr uint8_t kGuestPlayerId = 1;

bool TraceCoopInput() {
    static const bool enabled = [] {
        const char* value = std::getenv("BLACK_COOP_TRACE_INPUT");
        return value && value[0] == '1' && value[1] == '\0';
    }();
    return enabled;
}
uint32_t NowMs() {
    return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool IsSequenceAfter(uint32_t candidate, uint32_t previous) {
    const uint32_t distance = candidate - previous;
    return distance != 0 && distance < 0x80000000u;
}

int16_t ClampLookDelta(int32_t value) {
    return static_cast<int16_t>(std::clamp(value, static_cast<int32_t>(coop::kInputAxisMin),
                                           static_cast<int32_t>(coop::kInputAxisMax)));
}

}  // namespace

CoopSession::CoopSession(NetworkManager& network) : network_(network) {
    network_.SetCoopHandler(this);
}

CoopSession::~CoopSession() {
    if (network_.GetMode() != NetMode::Offline) network_.SetCoopHandler(nullptr);
}

void CoopSession::SetEnabled(bool enabled) {
    enabled_.store(enabled, std::memory_order_release);
    if (enabled) {
        network_.SetCoopHandler(this);
        session_id_.store(NowMs(), std::memory_order_release);
        revision_ = 0;
        start_epoch_.store(0, std::memory_order_release);
        guest_session_id_.store(0, std::memory_order_release);
        phase_.store(coop::Phase::Lobby, std::memory_order_release);
        // a level from an earlier session is not this session's
        loaded_ = false;
        present_mask_ = 0;
        ready_mask_ = 0;
        loaded_mask_ = 0;
        room_revision_ = 0;
        divergence_count_ = 0;
        hole_count_ = 0;
        stale_count_ = 0;
        applied_events_ = 0;
        sent_events_ = 0;
        crossed_events_ = 0;
        skipped_events_.store(0, std::memory_order_release);
        early_events_.clear();
        dropped_events_ = 0;
        {
            // The list of what was not acknowledged and the number of the
            // sequence are shared with the thread that publishes the events
            // of the world, so they are cleared under the lock: a push_back
            // that reallocates while the vector is cleared is the heap
            // corruption that shows up in the shader cache.
            std::lock_guard<std::mutex> lock(mutex_);
            last_applied_seq_ = 0;
            next_event_seq_ = 0;
        next_command_ = 0;
        sent_command_ = 0;
        for (size_t p = 0; p < kMaxPlayers; ++p) {
            last_command_[p] = 0;
            commands_[p].clear();
        }
        pending_commands_.clear();
            remote_inputs_.clear();
            last_remote_input_seq_ = 0;
            have_remote_input_seq_ = false;
            last_host_accepted_input_seq_.store(0, std::memory_order_release);
            last_sent_input_seq_ = 0;
            have_sent_input_seq_ = false;
            last_accepted_input_ = {};
            have_last_accepted_input_ = false;
            for (size_t i = 0; i < kPosePlayers; ++i) {
                last_player_pose_[i] = {};
                have_last_player_pose_[i] = false;
                last_pose_seq_[i] = 0;
                have_last_pose_seq_[i] = false;
            }
            next_pose_seq_ = 0;
            sent_poses_ = 0;
            received_poses_ = 0;
            for (size_t i = 0; i < kPosePlayers; ++i) have_queued_pose_[i] = false;
            have_queued_accepted_ = false;
            next_snapshot_seq_ = 0;
            srtt_ms_ = 0.0f;
            unacked_.clear();
            to_send_.clear();
            pending_events_.clear();
            open_holes_.clear();
            filled_holes_.clear();
        }
        has_snapshot_ = false;
        last_snapshot_seq_ = 0;
        have_snapshot_seq_ = false;
        assembly_ = Assembly{};
        stale_snapshots_ = 0;
        incomplete_snapshots_ = 0;
        overflow_events_ = 0;
        ack_due_.store(false, std::memory_order_release);
        if (IsHost()) {
            // The host knows who is in the room from the moment it starts.
            present_mask_ = 1;
            PublishRoom();
        }
    } else {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            remote_inputs_.clear();
            last_remote_input_seq_ = 0;
            have_remote_input_seq_ = false;
            last_host_accepted_input_seq_.store(0, std::memory_order_release);
            last_sent_input_seq_ = 0;
            have_sent_input_seq_ = false;
            last_accepted_input_ = {};
            have_last_accepted_input_ = false;
            // The pose belongs to the round. The session is over, so the
            // pose of the round that was is gone with it.
            for (size_t i = 0; i < kPosePlayers; ++i) {
                last_player_pose_[i] = {};
                have_last_player_pose_[i] = false;
                last_pose_seq_[i] = 0;
                have_last_pose_seq_[i] = false;
            }
            next_pose_seq_ = 0;
            for (size_t i = 0; i < kPosePlayers; ++i) have_queued_pose_[i] = false;
            have_queued_accepted_ = false;
        }
        network_.SetCoopHandler(nullptr);
        phase_.store(coop::Phase::Idle, std::memory_order_release);
    }
}

void CoopSession::Update(float dt) {
    if (!enabled_.load(std::memory_order_acquire)) return;

    PumpCommands(dt);

    // The holes that turned up are hiccups, not divergences: the guest waits
    // for the event that was missing and the sequence closes. The hole is
    // only a divergence when the event never turns up, and that is decided
    // here, when the tick says that the hole is still open.
    if (!filled_holes_.empty()) {
        for (size_t i = 0; i < filled_holes_.size(); i++) {
            if (divergence_count_ > 0) divergence_count_--;
        }
        filled_holes_.clear();
    }

    if (IsHost()) {
        // A peer that is loading the level is not silent because it is
        // broken, it is silent because it is reading a level. The timeout
        // has to follow the phase.
        network_.SetPeerTimeout(PeerTimeout());
        // Per peer: one who joined a running match is loading the level on
        // its own, while the phase says play (late join, map rotation).
        // The lobby has no level: there its short timeout stays.
        const coop::Phase now = phase_.load(std::memory_order_acquire);
        const bool has_level = now == coop::Phase::Loading || now == coop::Phase::InMission || now == coop::Phase::Ended;
        network_.SetLoadingPeers(loaded_mask_.load(std::memory_order_acquire) & network_.GetPresentMask(),
                                 has_level ? kLateLoadTimeout : 0.0f);

        // The room goes out again now and then, in every phase, even when it
        // did not change: the datagram that names the mission can be lost,
        // and so can the one that says the round started - a guest that
        // missed it would wait in the loading for the rest of the session.
        room_timer_ += dt;
        if (room_timer_ >= kRoomInterval) {
            room_timer_ = 0.0f;
            PublishRoom(true);
        }

        resend_timer_ += dt;
        if (resend_timer_ >= kResendTick) {
            resend_timer_ = 0.0f;
            // The list of what was not acknowledged is shared with the thread
            // that publishes the events, so it is read under the lock. The
            // packets go out after the lock is let go.
            bool pending = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                pending = !unacked_.empty();
            }
            if (pending) ResendUnacked();
        }
    } else if (IsGuest()) {
        network_.SetPeerTimeout(PeerTimeout());

        // The guest says it is on it again and again, until the host's room
        // says the host knows: the datagram that says it can be lost, and
        // the pair would wait for it for the rest of the session.
        // The guest's choice on the screen of the failure goes out again
        // until the room moves: the round is over, there is no event to
        // acknowledge it.
        if (request_ != kRequestNone) {
            if (phase_.load(std::memory_order_acquire) != coop::Phase::Ended) {
                request_ = kRequestNone;
            } else {
                request_timer_ += dt;
                if (request_timer_ >= 0.5f) {
                    request_timer_ = 0.0f;
                    SendReady();
                }
            }
        }
        ready_timer_ += dt;
        if (ready_timer_ >= kReadyInterval) {
            ready_timer_ = 0.0f;
            if (NeedsReady()) SendReady();
        }
    }
    Flush();
}

// How long the peer may be quiet in this phase.
float CoopSession::PeerTimeout() const {
    switch (phase_.load(std::memory_order_acquire)) {
    case coop::Phase::Loading: return loading_timeout_;
    case coop::Phase::InMission:
    case coop::Phase::Ended: return mission_timeout_;
    default: return lobby_timeout_;
    }
}

// The packets the other threads queued.
//
// The queues are taken under the session's lock and the lock is let go
// before the first packet: the transport has its own lock, and it calls
// back into the session with it held.
void CoopSession::Flush() {
    if (!enabled_.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> send_lock(send_mutex_);
    std::vector<coop::Event> events;
    coop::PlayerPose poses[kPosePlayers];
    size_t pose_count = 0;
    coop::InputAccepted accepted{};
    uint8_t accepted_player = 0;
    bool have_accepted = false;
    std::deque<std::vector<std::vector<uint8_t>>> world;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        events.swap(to_send_);
        world.swap(world_sets_);
        if (!events.empty()) {
            const uint32_t now = NowMs();
            for (PendingEvent& pending : unacked_) {
                if (pending.sent) continue;
                pending.sent = true;
                pending.sent_ms = now;
            }
        }
        for (size_t i = 0; i < kPosePlayers; ++i) {
            if (!have_queued_pose_[i]) continue;
            poses[pose_count++] = queued_pose_[i];
            have_queued_pose_[i] = false;
        }
        have_accepted = have_queued_accepted_;
        accepted = queued_accepted_;
        accepted_player = queued_accepted_player_;
        have_queued_accepted_ = false;
    }
    // The poses go out in the order of their numbers, so the guest does not
    // see the pose 5 after the pose 6 and count the 5 as stale.
    if (pose_count > 1) {
        std::sort(poses, poses + pose_count, [](const coop::PlayerPose& a, const coop::PlayerPose& b) {
            return IsSequenceAfter(b.state.pose_seq, a.state.pose_seq);
        });
    }
    for (const coop::Event& event : events) SendEvent(event);
    for (size_t i = 0; i < pose_count; ++i) {
        if (!SendPose(poses[i])) continue;
        std::lock_guard<std::mutex> lock(mutex_);
        sent_poses_++;
    }
    if (have_accepted) SendInputAccepted(accepted_player, accepted);
    for (const auto& set : world) SendWorldParts(set);
    if (ack_due_.exchange(false, std::memory_order_acq_rel)) SendAck();
}

// The guest: does the host know that this process is on it?
//
// The answer is the host's own room: the guest's bit in the loaded mask is
// the host saying it heard the guest say it loaded. Without that the guest
// keeps saying it, because the datagram can be lost.
bool CoopSession::NeedsReady() const {
    const coop::Phase phase = phase_.load(std::memory_order_acquire);
    return coop::NeedsLoadedAcknowledgement(phase, network_.GetLocalPlayerId(), room_.state.loaded_mask);
}

void CoopSession::PublishSnapshot(const coop::Snapshot& snapshot) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    if (snapshot.header.actor_count > coop::kMaxSnapshotActors) {
        // A snapshot that does not fit is not sent: the guest would take it
        // for the whole world and the actors that are missing would be
        // missing for good. The world layer refuses to build one.
        LOGE("coop: error reason=snapshot_too_big actors=%u", snapshot.header.actor_count);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_snapshot_ = snapshot;
        pending_snapshot_.header.start_epoch = start_epoch_.load(std::memory_order_acquire);
        // The number is the round's: the guest drops a snapshot that is not
        // newer than the last one it applied. It is never zero.
        pending_snapshot_.header.sequence = ++next_snapshot_seq_;
        if (pending_snapshot_.header.sequence == 0) pending_snapshot_.header.sequence = ++next_snapshot_seq_;
        has_snapshot_ = true;
    }
    // The snapshot goes out now. The world layer built it because the world
    // changed, and it already decided how often that happens: a second clock
    // here would make the rate depend on when the two clocks happen to agree,
    // and the guest would see the actors in steps of two hundred milliseconds
    // instead of a hundred. The world layer publishes from the thread of the
    // session, outside the transport's callbacks, so it can send.
    SendSnapshot();
}

bool CoopSession::SendPlayerInput(const coop::PlayerInput& input) {
    if (!enabled_.load(std::memory_order_acquire) || !IsGuest() ||
        phase_.load(std::memory_order_acquire) != coop::Phase::InMission) return false;
    const uint32_t epoch = start_epoch_.load(std::memory_order_acquire);
    const uint32_t session_id = guest_session_id_.load(std::memory_order_acquire);
    const uint8_t local_player_id = network_.GetLocalPlayerId();
    if (session_id == 0 || local_player_id == 0 || local_player_id == 255 ||
        input.state.start_epoch != epoch || input.state.session_id != session_id) return false;

    uint8_t buffer[sizeof(PacketHeader) + sizeof(coop::PlayerInputState)];
    PacketHeader header{};
    header.magic = kProtocolMagic;
    header.type = static_cast<uint8_t>(MsgType::CoopInput);
    header.player_id = local_player_id;  // metadata only; host derives identity from endpoint
    header.sequence = static_cast<uint16_t>(input.state.input_seq);
    header.timestamp_ms = NowMs();
    std::memcpy(buffer, &header, sizeof(header));
    const size_t written = coop::EncodePlayerInput(input, buffer + sizeof(header), sizeof(buffer) - sizeof(header));
    if (written == 0) return false;
    // The sequence is recorded BEFORE the datagram goes out. The
    // acknowledgement comes back on the thread of the network, and it is
    // refused when the guest does not know yet that it sent that sequence:
    // a record after the send leaves a window in which a legitimate
    // acknowledgement is counted as stale and thrown away.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!have_sent_input_seq_ || IsSequenceAfter(input.state.input_seq, last_sent_input_seq_)) {
            last_sent_input_seq_ = input.state.input_seq;
            have_sent_input_seq_ = true;
        }
    }
    if (!network_.SendCoopToHost(buffer, sizeof(header) + written)) return false;
    return true;
}

std::vector<coop::PlayerInput> CoopSession::TakeRemoteInputs() {
    std::vector<coop::PlayerInput> inputs;
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return inputs;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!enabled_.load(std::memory_order_acquire) || !IsHost() ||
        phase_.load(std::memory_order_acquire) != coop::Phase::InMission) return inputs;
    if (remote_inputs_.empty()) return inputs;

    coop::PlayerInput latest = remote_inputs_.back();
    uint16_t pressed = 0;
    int32_t look_x = 0;
    int32_t look_y = 0;
    for (const coop::PlayerInput& sample : remote_inputs_) {
        pressed |= sample.state.pressed_buttons;
        look_x += sample.state.look_x;
        look_y += sample.state.look_y;
    }
    latest.state.pressed_buttons = pressed;
    latest.state.look_x = ClampLookDelta(look_x);
    latest.state.look_y = ClampLookDelta(look_y);
    inputs.push_back(latest);
    remote_inputs_.clear();
    return inputs;
}

bool CoopSession::ConfirmRemoteInput(uint8_t player_id, const coop::PlayerInput& input, uint32_t host_frame) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost() || player_id != 1 ||
        phase_.load(std::memory_order_acquire) != coop::Phase::InMission) return false;
    if (input.state.session_id != session_id_.load(std::memory_order_acquire) || input.state.start_epoch != start_epoch_.load(std::memory_order_acquire) ||
        input.state.input_seq == 0) return false;

    coop::InputAccepted accepted{};
    accepted.state.session_id = session_id_.load(std::memory_order_acquire);
    accepted.state.start_epoch = input.state.start_epoch;
    accepted.state.accepted_input_seq = input.state.input_seq;
    accepted.state.host_frame = host_frame;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!enabled_.load(std::memory_order_acquire) || !IsHost() ||
            phase_.load(std::memory_order_acquire) != coop::Phase::InMission ||
            accepted.state.session_id != session_id_.load(std::memory_order_acquire) ||
            accepted.state.start_epoch != start_epoch_.load(std::memory_order_acquire)) return false;
    }

    // The sequence is claimed before the datagram leaves, and the claim is
    // what makes the answer of a sequence happen once. The world layer can
    // reach here from more than one thread, and two of them could pass a
    // check and a send that are not one thing: the guest would then get the
    // answer of the same sequence twice, and the second one, the older,
    // would arrive after the newer and be counted as stale.
    uint32_t claimed = last_host_accepted_input_seq_.load(std::memory_order_acquire);
    for (;;) {
        if (claimed != 0 && !IsSequenceAfter(accepted.state.accepted_input_seq, claimed)) return false;
        if (last_host_accepted_input_seq_.compare_exchange_weak(claimed, accepted.state.accepted_input_seq,
                                                                std::memory_order_acq_rel,
                                                                std::memory_order_acquire)) break;
    }

    // The answer is queued and goes out in the next Flush: this is the
    // engine's thread, and the engine's thread does not send. The answer is
    // a state - the newest sequence the host drained - so a newer one that
    // is queued before the Flush replaces this one.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queued_accepted_ = accepted;
        queued_accepted_player_ = player_id;
        have_queued_accepted_ = true;
    }
    if (TraceCoopInput() && accepted.state.accepted_input_seq % 30 == 1) {
        LOGI("coop: input_staged_ack_send epoch=%u input_seq=%u host_frame=%u", accepted.state.start_epoch,
             accepted.state.accepted_input_seq, accepted.state.host_frame);
    }
    return true;
}

bool CoopSession::SendInputAccepted(uint8_t player_id, const coop::InputAccepted& accepted) {
    uint8_t buffer[sizeof(PacketHeader) + sizeof(coop::InputAcceptedState)];
    PacketHeader header{};
    header.magic = kProtocolMagic;
    header.type = static_cast<uint8_t>(MsgType::CoopInputAccepted);
    header.player_id = 0;
    header.sequence = static_cast<uint16_t>(accepted.state.accepted_input_seq);
    header.timestamp_ms = NowMs();
    std::memcpy(buffer, &header, sizeof(header));
    const size_t written = coop::EncodeInputAccepted(accepted, buffer + sizeof(header), sizeof(buffer) - sizeof(header));
    if (written == 0) return false;
    return network_.SendCoopToPlayer(player_id, buffer, sizeof(header) + written);
}

bool CoopSession::GetLastAcceptedInput(coop::InputAccepted* out) const {
    if (!out) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!have_last_accepted_input_) return false;
    *out = last_accepted_input_;
    return true;
}

void CoopSession::PublishEvent(const coop::Event& event) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    coop::Event outgoing = event;
    {
        // The events come from two threads: the damage of an actor is
        // published from the engine's thread, inside the damage routine, and
        // the events of the level script are published from the thread that
        // draws. The number of the sequence and the list of what was not
        // acknowledged are shared, so they are under a lock.
        //
        // The phase and the round are read under the lock too: the round
        // starts under it, and an event that took its number before the
        // round started would carry the number of the round before it.
        //
        // Nothing goes out here: the event is queued and the next Flush, on
        // the thread of the session, sends it. The engine's thread must not
        // reach the transport: the transport calls back into the session
        // with its own lock held, and a sender that held a lock of the
        // session while it waited for the transport's would cross it.
        std::lock_guard<std::mutex> lock(mutex_);
        const uint8_t type = event.state.event_type;
        if (phase_.load(std::memory_order_acquire) == coop::Phase::Loading &&
            (type == uint8_t(coop::EventType::ActorActivated) || type == uint8_t(coop::EventType::ScriptSpawn) ||
             type == uint8_t(coop::EventType::Destruction) || type == uint8_t(coop::EventType::ScriptSignal))) {
            // Who was born and what broke before the round: the world of the
            // guest needs it, so it waits for the round instead of being lost.
            if (early_events_.size() < 256) early_events_.push_back(event);
            return;
        }
        if (phase_.load(std::memory_order_acquire) != coop::Phase::InMission) {
            // An event outside a round has no place: the round counts the
            // events from one, and the guest would count an event that the
            // host does not count, because the guest counts the events it
            // applied and the host counts the ones the guest acknowledged.
            skipped_events_.fetch_add(1, std::memory_order_acq_rel);
            return;
        }
        outgoing.state.start_epoch = start_epoch_.load(std::memory_order_acquire);
        outgoing.state.event_seq = ++next_event_seq_;
        PendingEvent pending;
        pending.event = outgoing;
        pending.seq = outgoing.state.event_seq;
        unacked_.push_back(pending);
        to_send_.push_back(outgoing);
        sent_events_++;
    }
    if (coop::Verbose())
        LOGI("coop: event epoch=%u seq=%u type=%u", outgoing.state.start_epoch, outgoing.state.event_seq,
             outgoing.state.event_type);
}

// The host publishes the pose of the partner.
//
// The host owns the pose: the guest says what it wants to do and the host
// says where that became. The world layer only knows where the partner is,
// so the session fills the room, the round and the number of the pose.
//
// The pose is a state and not an event: the newest one wins, a lost one is
// replaced by the next one, and it does not go through the machinery of the
// events (the number of the events, the list of what was not acknowledged
// and the holes of the sequence). There is nothing to acknowledge and
// nothing to resend: the host publishes the pose again in the next tick and
// the guest keeps the newest one.
//
// True when the pose was queued; it goes out in the next Flush. False when
// there was no round, when this process is not the host or when the pose is
// not one the wire can carry.
bool CoopSession::PublishPlayerPose(const coop::PlayerPose& pose) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return false;
    if (phase_.load(std::memory_order_acquire) != coop::Phase::InMission) return false;
    const size_t player = pose.state.player_id;
    if (player >= kPosePlayers) return false;

    coop::PlayerPose outgoing = pose;
    std::lock_guard<std::mutex> lock(mutex_);
    outgoing.state.session_id = session_id_.load(std::memory_order_acquire);
    outgoing.state.start_epoch = start_epoch_.load(std::memory_order_acquire);
    outgoing.state.pose_seq = ++next_pose_seq_;
    // The number of the pose is never zero: the wire refuses it.
    if (outgoing.state.pose_seq == 0) outgoing.state.pose_seq = ++next_pose_seq_;
    uint8_t check[sizeof(coop::PlayerPoseState)];
    if (coop::EncodePlayerPose(outgoing, check, sizeof(check)) == 0) return false;
    // The newest pose of the player wins: one that was queued and not sent
    // yet is replaced, the way a lost one is.
    queued_pose_[player] = outgoing;
    have_queued_pose_[player] = true;
    return true;
}

bool CoopSession::SendPose(const coop::PlayerPose& pose, uint8_t target_player_id) {
    uint8_t buffer[sizeof(PacketHeader) + sizeof(coop::PlayerPoseState)];
    PacketHeader header{};
    header.magic = kProtocolMagic;
    header.type = static_cast<uint8_t>(MsgType::CoopPose);
    header.player_id = 0;
    header.sequence = static_cast<uint16_t>(pose.state.pose_seq);
    header.timestamp_ms = NowMs();
    std::memcpy(buffer, &header, sizeof(header));
    const size_t written = coop::EncodePlayerPose(pose, buffer + sizeof(header), sizeof(buffer) - sizeof(header));
    if (written == 0) return false;
    if (target_player_id > 0 && target_player_id < kMaxPlayers) {
        return network_.SendCoopToPlayer(target_player_id, buffer, sizeof(header) + written);
    }
    bool sent = false;
    for (uint8_t id = 1; id < kMaxPlayers; ++id) {
        if (network_.SendCoopToPlayer(id, buffer, sizeof(header) + written)) {
            sent = true;
        }
    }
    return sent;
}

// The guest takes the pose the host confirmed.
//
// Only the guest takes a pose. The host never receives one: a guest that
// publishes a pose is a guest that is trying to say where it is, and the
// host ignores it.
//
// The pose belongs to the round. A pose of another round, of another room
// or that is not newer than the one the guest has is refused and counted,
// and the pose the guest has stays: the guest follows the newest pose the
// host confirmed, and an old one that arrives late does not move it back.
void CoopSession::OnCoopPose(const uint8_t* data, size_t size) {
    if (!enabled_.load(std::memory_order_acquire) || !IsGuest()) return;
    if (phase_.load(std::memory_order_acquire) != coop::Phase::InMission) return;

    coop::PlayerPose pose{};
    if (!coop::DecodePlayerPose(data, size, &pose)) return;
    if (pose.state.session_id != guest_session_id_.load(std::memory_order_acquire) ||
        pose.state.start_epoch != start_epoch_.load(std::memory_order_acquire)) {
        // The pose belongs to another round or to another room. It is
        // counted: a pose that is not taken is otherwise invisible.
        stale_count_++;
        return;
    }

    const size_t player = pose.state.player_id;
    if (player >= kPosePlayers) return;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (have_last_pose_seq_[player] && !IsSequenceAfter(pose.state.pose_seq, last_pose_seq_[player])) {
            // A pose that is not newer than the one the guest has of that
            // player. The pose is a state: the newest one wins, so this one
            // is dropped and counted, and it does not replace the one the
            // guest has.
            stale_count_++;
            return;
        }
        last_player_pose_[player] = pose;
        have_last_player_pose_[player] = true;
        last_pose_seq_[player] = pose.state.pose_seq;
        have_last_pose_seq_[player] = true;
        received_poses_++;
    }
}

bool CoopSession::GetLastPlayerPose(uint8_t player_id, coop::PlayerPose* out) const {
    if (!out || player_id >= kPosePlayers) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!have_last_player_pose_[player_id]) return false;
    *out = last_player_pose_[player_id];
    return true;
}

void CoopSession::HostRestartMission() {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (phase_.load(std::memory_order_acquire) != coop::Phase::Ended) return;
        // Both sides load the level again: the round starts when both have it.
        loaded_mask_ = 0;
        early_events_.clear();
        guest_request_.store(kRequestNone, std::memory_order_release);
        phase_.store(coop::Phase::Loading, std::memory_order_release);
    }
    PublishRoom(true);
    LOGI("coop: mission epoch=%u restart", start_epoch_.load(std::memory_order_acquire));
}

void CoopSession::HostQuitMission() {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (phase_.load(std::memory_order_acquire) != coop::Phase::Ended) return;
        loaded_mask_ = 0;
        guest_request_.store(kRequestNone, std::memory_order_release);
        phase_.store(coop::Phase::Lobby, std::memory_order_release);
    }
    PublishRoom(true);
    LOGI("coop: mission epoch=%u quit", start_epoch_.load(std::memory_order_acquire));
}

void CoopSession::HostChangeMission(uint8_t mission_id) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        loaded_mask_ = 0;
        early_events_.clear();
        guest_request_.store(kRequestNone, std::memory_order_release);
        mission_id_ = mission_id;
        phase_.store(coop::Phase::Loading, std::memory_order_release);
    }
    PublishRoom(true);
    LOGI("coop: mission epoch=%u change mission=%u", start_epoch_.load(std::memory_order_acquire), unsigned(mission_id));
}

void CoopSession::GuestRequest(uint8_t request) {
    if (!enabled_.load(std::memory_order_acquire) || !IsGuest()) return;
    request_ = request;
    request_timer_ = 0.0f;
    SendReady();
    LOGI("coop: mission request=%s", request == kRequestRestart ? "restart" : request == kRequestQuit ? "quit" : "none");
}

void CoopSession::SetTimeouts(float lobby_seconds, float loading_seconds, float mission_seconds) {
    lobby_timeout_ = lobby_seconds;
    loading_timeout_ = loading_seconds;
    mission_timeout_ = mission_seconds;
}

void CoopSession::HostStartMission(uint8_t mission_id) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    mission_id_ = mission_id;
    {
        // a new level: what an earlier one made before its round is gone
        std::lock_guard<std::mutex> lock(mutex_);
        early_events_.clear();
    }
    phase_.store(coop::Phase::Loading, std::memory_order_release);
    PublishRoom();
    LOGI("coop: mission epoch=%u mission=%u", start_epoch_.load(std::memory_order_acquire), unsigned(GetMissionId()));
}

void CoopSession::SetLoaded(bool loaded) {
    if (!enabled_.load(std::memory_order_acquire)) return;
    loaded_ = loaded;
    if (IsGuest()) {
        SendReady();
        return;
    }
    if (IsHost()) {
        // The host loads the level too, so its own bit counts.
        const uint8_t bit = 1;
        if (loaded) loaded_mask_ |= bit; else loaded_mask_ &= static_cast<uint8_t>(~bit);
        TryStartRound();
    }
}

void CoopSession::SetReady(bool ready) {
    if (!enabled_.load(std::memory_order_acquire)) return;
    ready_ = ready;
    if (IsGuest()) {
        SendReady();
        return;
    }
    if (IsHost()) {
        // The host is ready when it is: its own bit counts, the same way the
        // bit of the loaded level does.
        const uint8_t bit = 1;
        if (ready) {
            ready_mask_ |= bit;
        } else {
            ready_mask_ &= static_cast<uint8_t>(~bit);
        }
        PublishRoom();
    }
}

// The mission is over: the round ends on both sides.
void CoopSession::EndRound() {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (phase_.load(std::memory_order_acquire) == coop::Phase::Ended) return;
        phase_.store(coop::Phase::Ended, std::memory_order_release);
        remote_inputs_.clear();
        last_remote_input_seq_ = 0;
        have_remote_input_seq_ = false;
        // The pose belongs to the round: the round is over and the pose of
        // it is gone with it.
        for (size_t i = 0; i < kPosePlayers; ++i) {
            last_player_pose_[i] = {};
            have_last_player_pose_[i] = false;
            last_pose_seq_[i] = 0;
            have_last_pose_seq_[i] = false;
        }
        next_pose_seq_ = 0;
    }
    PublishRoom();
    LOGI("coop: round epoch=%u ended", start_epoch_.load(std::memory_order_acquire));
}

void CoopSession::TryStartRound() {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    if (phase_.load(std::memory_order_acquire) != coop::Phase::Loading) return;
    present_mask_ = network_.GetPresentMask();
    if (present_mask_ == 0) return;
    const bool solo_mode = (std::getenv("BLACK_SOLO_HOST") != nullptr) ||
                           (std::getenv("BLACK_DIRECT_MAP") != nullptr);
    if (GetGameMode() == coop::GameMode::PvpArena && present_mask_ != 3 && !solo_mode) return;
    if (GetGameMode() == coop::GameMode::Tdm && std::popcount(present_mask_) < 2 && !solo_mode) return;
    // Every peer that is present has to have loaded before the round starts.
    const uint8_t loaded = loaded_mask_.load(std::memory_order_acquire);
    // A dedicated host is not a player in present_mask_, but must finish its
    // own map load before a new epoch can start.
    if(!(loaded & 1u))return;
    const uint8_t everyone = static_cast<uint8_t>(present_mask_ & loaded);
    if (everyone == present_mask_ || (solo_mode && (loaded & 1u))) StartRound();
}

// A map change that waited too long: start with the players who loaded. One
// who never finishes (stuck on an error screen, a hang) kept the whole server
// in Loading until it left; it joins as a late player if it loads after all.
bool CoopSession::StartRoundWithLoaded(bool wait_for_players) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return false;
    if (phase_.load(std::memory_order_acquire) != coop::Phase::Loading) return false;
    present_mask_ = network_.GetPresentMask();
    const uint8_t loaded = static_cast<uint8_t>(loaded_mask_.load(std::memory_order_acquire) & (present_mask_|1u));
    if (!(loaded & 1u)) return false;  // the host itself has to be in the level
    if (GetGameMode() == coop::GameMode::Tdm && std::popcount(loaded) < 2 && !wait_for_players) return false;
    if (GetGameMode() == coop::GameMode::PvpArena && loaded != 3) return false;
    LOGW("coop: starting the round without the players still loading present=%02X loaded=%02X", present_mask_, loaded);
    StartRound();
    return true;
}

void CoopSession::PublishRoom(bool force) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    present_mask_ = network_.GetPresentMask();
    // A player who left has no level loaded any more: when the slot comes
    // back it is loading again, and the match waits for it.
    loaded_mask_ &= static_cast<uint8_t>(present_mask_ | 1u);
    coop::Room room{};
    room.state.session_id = session_id_.load(std::memory_order_acquire);
    room.state.start_epoch = start_epoch_.load(std::memory_order_acquire);
    room.state.mission_id = mission_id_;
    room.state.phase = static_cast<uint8_t>(phase_.load(std::memory_order_acquire));
    room.state.present_mask = present_mask_;
    room.state.ready_mask = ready_mask_;
    room.state.loaded_mask = loaded_mask_.load(std::memory_order_acquire);
    room.state.reserved = static_cast<uint8_t>(GetGameMode());

    // The revision only moves when the room really changes, so the guest
    // does not have to look at a room that says the same thing. A room that
    // is forced goes out with the number it has: the guest is asking, and
    // the answer is the room as it is.
    if (std::memcmp(&room.state, &published_, sizeof(coop::RoomState)) == 0) {
        if (!force) return;
        room.state.revision = revision_;
    } else {
        std::memcpy(&published_, &room.state, sizeof(coop::RoomState));
        room.state.revision = ++revision_;
    }

    // The room that changed is said; the one that only goes out again (twice
    // a second, in every phase) is said in the verbose log.
    if (room.state.revision != last_logged_room_ || coop::Verbose()) {
        last_logged_room_ = room.state.revision;
        LOGI("coop: publish room revision=%u phase=%u epoch=%u", room.state.revision, room.state.phase,
             room.state.start_epoch);
    }
    uint8_t buffer[sizeof(PacketHeader) + sizeof(coop::RoomState)];
    PacketHeader header{};
    header.magic = kProtocolMagic;
    header.type = static_cast<uint8_t>(MsgType::CoopRoom);
    header.player_id = 0;
    header.sequence = 0;
    header.timestamp_ms = NowMs();
    std::memcpy(buffer, &header, sizeof(header));
    const size_t written = coop::EncodeRoom(room, buffer + sizeof(header), sizeof(buffer) - sizeof(header));
    if (written == 0) return;
    sent_rooms_++;
    network_.BroadcastCoop(buffer, sizeof(header) + written);
}

void CoopSession::SendReady() {
    if (!enabled_.load(std::memory_order_acquire) || !IsGuest()) return;
    coop::Ready ready{};
    ready.state.start_epoch = room_.state.start_epoch;
    ready.state.ready = ready_ ? 1 : 0;
    ready.state.loaded = loaded_ ? 1 : 0;
    ready.state.reserved = request_ | (coop::ReadyModeTag(GetGameMode()) << coop::kReadyModeShift);

    uint8_t buffer[sizeof(PacketHeader) + sizeof(coop::ReadyState)];
    PacketHeader header{};
    header.magic = kProtocolMagic;
    header.type = static_cast<uint8_t>(MsgType::CoopReady);
    header.player_id = network_.GetLocalPlayerId();
    header.sequence = 0;
    header.timestamp_ms = NowMs();
    std::memcpy(buffer, &header, sizeof(header));
    const size_t written = coop::EncodeReady(ready, buffer + sizeof(header), sizeof(buffer) - sizeof(header));
    if (written == 0) return;
    network_.SendCoopToHost(buffer, sizeof(header) + written);
}

// The snapshot goes out in parts of kMaxActorsPerSnapshot actors, all with
// the same number: the guest puts them back together and applies the whole
// world, or nothing (OnCoopSnapshot).
void CoopSession::SendSnapshot() {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    coop::Snapshot whole;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!has_snapshot_) return;
        whole = pending_snapshot_;
    }
    whole.header.start_epoch = start_epoch_.load(std::memory_order_acquire);
    const uint32_t total = std::min<uint32_t>(whole.header.actor_count, coop::kMaxSnapshotActors);
    const uint32_t parts = total == 0 ? 1 : uint32_t((total + coop::kMaxActorsPerSnapshot - 1) / coop::kMaxActorsPerSnapshot);
    const uint32_t now = NowMs();

    coop::Snapshot part;
    uint8_t buffer[sizeof(PacketHeader) + coop::kMaxSnapshotBytes];
    PacketHeader header{};
    header.magic = kProtocolMagic;
    header.type = static_cast<uint8_t>(MsgType::CoopSnapshot);
    header.player_id = 0;
    header.sequence = static_cast<uint16_t>(whole.header.sequence);
    header.timestamp_ms = now;
    std::memcpy(buffer, &header, sizeof(header));
    for (uint32_t index = 0; index < parts; ++index) {
        const uint32_t first = index * uint32_t(coop::kMaxActorsPerSnapshot);
        const uint32_t count = std::min<uint32_t>(uint32_t(coop::kMaxActorsPerSnapshot), total - first);
        part.header = whole.header;
        part.header.actor_count = count;
        part.header.total_actors = static_cast<uint16_t>(total);
        part.header.part_index = static_cast<uint8_t>(index);
        part.header.part_count = static_cast<uint8_t>(parts);
        part.header.host_time_ms = now;
        std::memcpy(part.actors, whole.actors + first, count * sizeof(coop::ActorState));
        const size_t written = coop::EncodeSnapshot(part, buffer + sizeof(header), sizeof(buffer) - sizeof(header));
        if (written == 0) return;
        network_.BroadcastCoop(buffer, sizeof(header) + written);
    }
    // One snapshot, whatever the number of its parts: the guest counts the
    // snapshots it applied, and the two counts are compared.
    sent_snapshots_++;
}

// The host: the world v2. The engine's thread only queues; Flush sends.
bool CoopSession::PublishWorldParts(std::vector<std::vector<uint8_t>> parts) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost() ||
        phase_.load(std::memory_order_acquire) != coop::Phase::InMission || parts.empty())
        return false;
    const uint32_t session_id = session_id_.load(std::memory_order_acquire);
    const uint32_t epoch = start_epoch_.load(std::memory_order_acquire);
    for (auto& part : parts) {
        if (part.size() < sizeof(coop::repl::WorldHeader)) return false;
        coop::repl::WorldHeader header;
        std::memcpy(&header, part.data(), sizeof header);
        header.session_id = session_id;
        header.start_epoch = epoch;
        std::memcpy(part.data(), &header, sizeof header);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    world_sets_.push_back(std::move(parts));
    while (world_sets_.size() > kMaxWorldSets) {
        world_sets_.pop_front();
        world_sets_dropped_++;
    }
    return true;
}

void CoopSession::SendWorldParts(const std::vector<std::vector<uint8_t>>& parts) {
    uint8_t buffer[coop::repl::kDatagram];
    PacketHeader header{};
    header.magic = kProtocolMagic;
    header.type = static_cast<uint8_t>(MsgType::CoopWorld);
    header.player_id = 0;
    header.timestamp_ms = NowMs();
    for (const auto& part : parts) {
        if (part.size() < sizeof(coop::repl::WorldHeader) || sizeof(header) + part.size() > sizeof(buffer)) continue;
        coop::repl::WorldHeader world;
        std::memcpy(&world, part.data(), sizeof world);
        header.sequence = static_cast<uint16_t>(world.snap_seq);
        std::memcpy(buffer, &header, sizeof(header));
        std::memcpy(buffer + sizeof(header), part.data(), part.size());
        network_.BroadcastCoop(buffer, sizeof(header) + part.size());
        world_bytes_.fetch_add(part.size(), std::memory_order_acq_rel);
        world_parts_.fetch_add(1, std::memory_order_acq_rel);
    }
}

// The guest: a part of the world, on the thread of the network. It is
// checked against the room and the round and handed over decoded; the order
// is the world layer's (the newest wins per entity), not the session's.
void CoopSession::OnCoopWorld(const uint8_t* data, size_t size) {
    if (!enabled_.load(std::memory_order_acquire) || !IsGuest()) return;
    coop::repl::DecodedPart part;
    if (!coop::repl::DecodeWorldPart(data, size, &part) ||
        part.header.session_id != guest_session_id_.load(std::memory_order_acquire) ||
        part.header.start_epoch != start_epoch_.load(std::memory_order_acquire) ||
        phase_.load(std::memory_order_acquire) != coop::Phase::InMission) {
        world_refused_.fetch_add(1, std::memory_order_acq_rel);
        return;
    }
    world_bytes_.fetch_add(size, std::memory_order_acq_rel);
    world_parts_.fetch_add(1, std::memory_order_acq_rel);
    if (world_handler_) world_handler_(part);
}

void CoopSession::SendEvent(const coop::Event& event, uint8_t to) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    uint8_t buffer[sizeof(PacketHeader) + sizeof(coop::EventState)];
    PacketHeader header{};
    header.magic = kProtocolMagic;
    header.type = static_cast<uint8_t>(MsgType::CoopEvent);
    header.player_id = 0;
    header.sequence = 0;
    header.timestamp_ms = NowMs();
    std::memcpy(buffer, &header, sizeof(header));
    const size_t written = coop::EncodeEvent(event, buffer + sizeof(header), sizeof(buffer) - sizeof(header));
    if (written == 0) return;
    if (to == 0xFF) {
        network_.BroadcastCoop(buffer, sizeof(header) + written);
        return;
    }
    for (size_t p = 1; p < kMaxPlayers; ++p)
        if (to & (1u << p)) network_.SendCoopToPlayer(static_cast<uint8_t>(p), buffer, sizeof(header) + written);
}

// How long the host waits for the acknowledgement of an event before it
// sends the event again: twice the round trip, with a margin for the tick of
// the guest, and the old fixed 200 ms until the first sample.
uint32_t CoopSession::ResendIntervalMs() const {
    if (srtt_ms_ <= 0.0f) return kDefaultResendMs;
    const uint32_t interval = static_cast<uint32_t>(srtt_ms_ * 2.0f) + 50;
    return std::clamp(interval, kMinResendMs, kMaxResendMs);
}

void CoopSession::ResendUnacked() {
    // The events are taken under the lock: the thread that publishes the
    // events may be adding to the list while the packets go out.
    std::vector<coop::Event> pending;
    uint32_t first = 0;
    uint32_t acked[kMaxPlayers]{};
    uint8_t counted = 0;
    size_t dropped = 0;
    // who is connected now: present_mask_ is the round's start, and once everyone
    // left the host kept resending to them until each event gave up
    const uint8_t present = static_cast<uint8_t>(network_.GetPresentMask() & 0xFE);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!present) {
            unacked_.clear();  // nobody to resend to: a guest who joins is brought up to date by its join
            return;
        }
        for (size_t p = 1; p < kMaxPlayers; ++p) {
            acked[p] = acked_seq_[p];
            // a guest that joined again counts from scratch: the old connection's ack
            // says nothing of what the new one has (it is reset on its first ack)
            if (ack_counted_[p] && network_.GetJoinCount(static_cast<uint8_t>(p)) == ack_join_[p])
                counted |= static_cast<uint8_t>(1u << p);
        }
        const uint32_t now = NowMs();
        const uint32_t interval = ResendIntervalMs();
        for (PendingEvent& item : unacked_) {
            // The event that has a number but has not gone out yet is not
            // resent: it is still in the queue of the sending, and sending
            // it here would put it before the events that came after it.
            if (!item.sent) continue;
            if (now - item.sent_ms < interval) continue;
            // The oldest first: the guest applies in order, so the head of
            // the list is the one it waits for.
            if (pending.size() >= kMaxResends) break;
            if (pending.empty()) first = item.seq;
            item.sent_ms = now;
            item.resent = true;
            ++item.resends;
            pending.push_back(item.event);
        }
        // About 30 s of resends with no answer: the guest is gone or stuck, and a
        // guest that comes back is brought up to date by its rejoin, not by these.
        const auto before = unacked_.size();
        unacked_.erase(std::remove_if(unacked_.begin(), unacked_.end(),
                                      [](const PendingEvent& item) { return item.resends >= kMaxResendsPerEvent; }),
                       unacked_.end());
        dropped = before - unacked_.size();
    }
    if (dropped) LOGW("coop: resend gave up on %zu event(s) nobody acknowledged", dropped);
    // Only to the guests that have not acknowledged it (acks are cumulative:
    // a guest at seq N has everything up to N). Resending to everyone cost
    // every guest a stream of events it already had, behind one slow peer.
    for (const coop::Event& event : pending) {
        uint8_t need = 0;
        for (size_t p = 1; p < kMaxPlayers; ++p) {
            if (!(present & (1u << p))) continue;  // an empty slot never answers: it kept every event resending
            if (!(counted & (1u << p)) || acked[p] < event.state.event_seq) need |= static_cast<uint8_t>(1u << p);
        }
        if (need) SendEvent(event, need);
    }
    if (!pending.empty() && coop::Verbose()) {
        LOGI("coop: resend events=%zu from=%u", pending.size(), first);
    }
}

void CoopSession::StartRound() {
    {
        // The list of what was not acknowledged and the number of the
        // sequence are shared with the thread that publishes the events of
        // the world, so they are cleared under the lock. The phase moves
        // under it too: the window between the phase of the round and the
        // number of the sequence would let an event take a number of the
        // round before it, and the guest would drop it as one it already
        // applied.
        std::lock_guard<std::mutex> lock(mutex_);
        start_epoch_.fetch_add(1, std::memory_order_acq_rel);
        next_event_seq_ = 0;
        // the events that crossed are counted per round, on both sides
        crossed_events_ = 0;
        next_snapshot_seq_ = 0;
        has_snapshot_ = false;
        world_sets_.clear();
        for (size_t i = 0; i < kPosePlayers; ++i) have_queued_pose_[i] = false;
        have_queued_accepted_ = false;
        next_command_ = 0;
        sent_command_ = 0;
        for (size_t p = 0; p < kMaxPlayers; ++p) {
            last_command_[p] = 0;
            commands_[p].clear();
        }
        pending_commands_.clear();
        last_applied_seq_ = 0;
        unacked_.clear();
        // the guests in the room when the round starts count from event one
        for (size_t p = 1; p < kMaxPlayers; ++p) {
            acked_seq_[p] = 0;
            ack_counted_[p] = (present_mask_ & (1u << p)) != 0;
            ack_join_[p] = network_.GetJoinCount(static_cast<uint8_t>(p));
        }
        to_send_.clear();
        pending_events_.clear();
        open_holes_.clear();
        filled_holes_.clear();
        remote_inputs_.clear();
        last_remote_input_seq_ = 0;
        have_remote_input_seq_ = false;
        last_host_accepted_input_seq_.store(0, std::memory_order_release);
        last_sent_input_seq_ = 0;
        have_sent_input_seq_ = false;
        last_accepted_input_ = {};
        have_last_accepted_input_ = false;
        // The pose belongs to the round: the number of the pose starts
        // over with it, and the pose of the round that was is gone.
        for (size_t i = 0; i < kPosePlayers; ++i) {
            last_player_pose_[i] = {};
            have_last_player_pose_[i] = false;
            last_pose_seq_[i] = 0;
            have_last_pose_seq_[i] = false;
        }
        next_pose_seq_ = 0;
        phase_.store(coop::Phase::InMission, std::memory_order_release);
    }
    PublishRoom();
    if (round_handler_) round_handler_(start_epoch_.load(std::memory_order_acquire), true);
    LOGI("coop: round epoch=%u started", start_epoch_.load(std::memory_order_acquire));
    // The world the level made while the round waited: first, in its order.
    std::vector<coop::Event> early;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        early.swap(early_events_);
    }
    if (!early.empty()) LOGI("coop: early events=%zu", early.size());
    // Queued only: this can run inside the transport's callback (the guest's
    // ready started the round), and the next Flush sends them.
    for (const auto& event : early) PublishEvent(event);
}

void CoopSession::ApplyEvent(const coop::Event& event) {
    if (event.state.event_type == uint8_t(coop::EventType::CommandAccepted)) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (event.state.damage_type == 0 || event.state.damage_type == network_.GetLocalPlayerId()) {
            std::erase_if(pending_commands_, [&](const coop::Event& c) { return c.state.event_seq <= event.state.extra; });
        }
    }
    applied_events_++;
    if (event_handler_) event_handler_(event);
}

void CoopSession::DrainPending() {
    // The events that arrived early wait for their turn. The host sends the
    // ones that were not acknowledged again, so the gap fills.
    while (true) {
        auto it = pending_events_.find(last_applied_seq_ + 1);
        if (it == pending_events_.end()) break;
        last_applied_seq_ = it->first;
        ApplyEvent(it->second);
        pending_events_.erase(it);
    }
}

void CoopSession::OnCoopRoom(const uint8_t* data, size_t size) {
    if (!enabled_.load(std::memory_order_acquire)) return;
    coop::Room room{};
    if (!coop::DecodeRoom(data, size, &room)) return;
    if (room.state.reserved > uint8_t(coop::GameMode::Tdm)) return;
    // A room that is not newer than the one we have is not news. The same
    // room sent twice is applied twice, and that is harmless.
    if (room.state.revision <= room_revision_ && room.state.session_id == room_.state.session_id) return;

    const bool was_loading = phase_.load(std::memory_order_acquire) == coop::Phase::Loading;
    // The host restarts the level after a lost round: the level the guest
    // has is the old one, and the guest is loaded again only when its level
    // came back (the adapter says so).
    if ((phase_.load(std::memory_order_acquire) == coop::Phase::Ended || room.state.mission_id != mission_id_.load(std::memory_order_acquire)) &&
        static_cast<coop::Phase>(room.state.phase) == coop::Phase::Loading)
        loaded_ = false;
    game_mode_.store(static_cast<coop::GameMode>(room.state.reserved), std::memory_order_release);
    room_ = room;
    guest_session_id_.store(room.state.session_id, std::memory_order_release);
    room_revision_ = room.state.revision;
    mission_id_ = room.state.mission_id;
    phase_.store(static_cast<coop::Phase>(room.state.phase), std::memory_order_release);

    LOGI("coop: room revision=%u epoch=%u phase=%u", room.state.revision, room.state.start_epoch,
         room.state.phase);

    if (phase_.load(std::memory_order_acquire) == coop::Phase::Loading) {
        // The host named the mission: tell it we are on it.
        //
        // The guest says it on every room that names the mission, and not
        // only on the transition: the datagram that names the mission can be
        // lost, and the guest has to be able to learn the mission from a
        // room it gets at any time.
        SendReady();
    }
    if (phase_.load(std::memory_order_acquire) == coop::Phase::InMission && room.state.start_epoch != start_epoch_.load(std::memory_order_acquire)) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            next_command_ = 0;
            sent_command_ = 0;
            for (size_t p = 0; p < kMaxPlayers; ++p) {
                last_command_[p] = 0;
                commands_[p].clear();
            }
            pending_commands_.clear();
            start_epoch_.store(room.state.start_epoch, std::memory_order_release);
            // the events this side applied are counted per round, as the host counts
            applied_events_ = 0;
        }
        last_applied_seq_ = 0;
        // Late join: the guest never saw this round load, so the round began
        // without it. (The room's loaded mask cannot tell: a guest that comes
        // back may still be counted loaded from its previous connection.)
        adopt_event_base_ = !was_loading;
        pending_events_.clear();
        // The snapshots are numbered per round too.
        last_snapshot_seq_ = 0;
        have_snapshot_seq_ = false;
        assembly_ = Assembly{};
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // The holes of the sequence belong to the round: the sequence
            // of the events starts again at 1, so a hole left over from the
            // old round would hide the hole of the new one (the set would
            // already have the number, and the new hole would not be
            // counted) and a hole of the old round could be closed by an
            // event of the new one, which would forgive a divergence that
            // is still open.
            open_holes_.clear();
            filled_holes_.clear();
            last_sent_input_seq_ = 0;
            have_sent_input_seq_ = false;
            last_accepted_input_ = {};
            have_last_accepted_input_ = false;
            // The pose belongs to the round as well: the pose of the round
            // that is over is not the pose of this one, and the number of
            // the pose starts over with the round.
            for (size_t i = 0; i < kPosePlayers; ++i) {
                last_player_pose_[i] = {};
                have_last_player_pose_[i] = false;
                last_pose_seq_[i] = 0;
                have_last_pose_seq_[i] = false;
            }
            next_pose_seq_ = 0;
        }
        if (round_handler_) round_handler_(start_epoch_.load(std::memory_order_acquire), true);
        LOGI("coop: round epoch=%u started", start_epoch_.load(std::memory_order_acquire));
    }
}

void CoopSession::OnCoopReady(uint8_t player_id, const uint8_t* data, size_t size) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    if (player_id == 0 || player_id >= kMaxPlayers) return;
    coop::Ready ready{};
    if (!coop::DecodeReady(data, size, &ready)) return;
    if (ready.state.start_epoch != start_epoch_.load(std::memory_order_acquire)) {
        // The guest is answering about another round: it missed the room
        // that started this one, and it says so again and again while it
        // waits. The answer is the room as it is now, or the guest would
        // wait in the loading for a round it never heard of.
        stale_count_++;
        PublishRoom(true);
        return;
    }
    const uint8_t bit = static_cast<uint8_t>(1u << player_id);
    if (!coop::ReadyModeMatches(GetGameMode(),ready.state.reserved)) {
        ready_mask_ &= static_cast<uint8_t>(~bit);
        loaded_mask_ &= static_cast<uint8_t>(~bit);
        PublishRoom(true);
        return;
    }
    if (ready.state.ready) ready_mask_ |= bit; else ready_mask_ &= static_cast<uint8_t>(~bit);
    if (ready.state.loaded) loaded_mask_ |= bit; else loaded_mask_ &= static_cast<uint8_t>(~bit);
    // The guest's choice on the screen of the failure counts only when the
    // round is over.
    if ((ready.state.reserved & 0xFF) && phase_.load(std::memory_order_acquire) == coop::Phase::Ended)
        guest_request_.store(uint8_t(ready.state.reserved), std::memory_order_release);
    TryStartRound();
    // The guest is asking: it says it is on it, and it has to learn the
    // mission from a room it gets at any time. The room goes out again, even
    // when it did not change, so a guest that never heard the mission can
    // hear it now.
    PublishRoom(true);
}

// The guest: a part of a snapshot.
//
// A snapshot of one part is the whole world and is applied as it comes. A
// snapshot of more parts is put together first and applied only when every
// part of it arrived: the world layer takes a snapshot for the whole of the
// host's world (an actor that is not in it is counted as missing, and a
// living one that stays out of it is released), so a part alone would read
// as the other actors leaving. A part that is lost costs that snapshot, and
// the next one, 50 ms later, replaces it.
//
// The order is the host's number: a snapshot that is not newer than the last
// one applied is dropped, because UDP can deliver an old world after a new
// one, and a part of a snapshot older than the one being put together is
// dropped too.
void CoopSession::OnCoopSnapshot(const uint8_t* data, size_t size) {
    if (!enabled_.load(std::memory_order_acquire)) return;
    coop::Snapshot part{};
    if (!coop::DecodeSnapshot(data, size, &part)) return;
    if (part.header.start_epoch != start_epoch_.load(std::memory_order_acquire)) {
        stale_count_++;
        return;
    }
    const uint32_t seq = part.header.sequence;
    if (seq == 0 || (have_snapshot_seq_ && !IsSequenceAfter(seq, last_snapshot_seq_))) {
        stale_snapshots_++;
        return;
    }
    if (part.header.part_count == 1) {
        DeliverSnapshot(part);
        return;
    }
    if (!assembly_.active || assembly_.seq != seq) {
        if (assembly_.active && !IsSequenceAfter(seq, assembly_.seq)) {
            stale_snapshots_++;
            return;
        }
        // A newer snapshot started: the one being put together lost a part.
        if (assembly_.active) incomplete_snapshots_++;
        assembly_.active = true;
        assembly_.seq = seq;
        assembly_.parts = part.header.part_count;
        assembly_.total = part.header.total_actors;
        assembly_.received = 0;
        assembly_.actors = 0;
        assembly_.snapshot.header = part.header;
    }
    // Every part of a snapshot says the same thing about the whole of it,
    // and every part but the last one is full.
    if (part.header.part_count != assembly_.parts || part.header.total_actors != assembly_.total) return;
    const uint32_t index = part.header.part_index;
    const uint32_t bit = 1u << index;
    if ((assembly_.received & bit) != 0) return;  // a repeated datagram
    const uint32_t first = index * uint32_t(coop::kMaxActorsPerSnapshot);
    const uint32_t count = part.header.actor_count;
    if (first + count > assembly_.total) return;
    if (index + 1 < assembly_.parts && count != coop::kMaxActorsPerSnapshot) return;
    std::memcpy(assembly_.snapshot.actors + first, part.actors, count * sizeof(coop::ActorState));
    assembly_.received |= bit;
    assembly_.actors += count;
    if (assembly_.received != (1u << assembly_.parts) - 1) return;
    assembly_.active = false;
    if (assembly_.actors != assembly_.total) {
        incomplete_snapshots_++;
        return;
    }
    assembly_.snapshot.header.actor_count = assembly_.total;
    assembly_.snapshot.header.part_index = 0;
    DeliverSnapshot(assembly_.snapshot);
}

void CoopSession::DeliverSnapshot(const coop::Snapshot& snapshot) {
    last_snapshot_seq_ = snapshot.header.sequence;
    have_snapshot_seq_ = true;
    received_snapshots_++;
    if (snapshot_handler_) snapshot_handler_(snapshot);
}

void CoopSession::OnCoopEvent(const uint8_t* data, size_t size) {
    if (!enabled_.load(std::memory_order_acquire)) return;
    coop::Event event{};
    if (!coop::DecodeEvent(data, size, &event)) return;
    if (event.state.start_epoch != start_epoch_.load(std::memory_order_acquire)) {
        // An event from another round belongs to a mission that is over.
        stale_count_++;
        return;
    }
    if (adopt_event_base_) {
        adopt_event_base_ = false;
        if (last_applied_seq_ == 0 && event.state.event_seq > 1) {
            last_applied_seq_ = event.state.event_seq - 1;
            LOGI("coop: late_join event_base=%u epoch=%u", last_applied_seq_, event.state.start_epoch);
        }
    }
    if (event.state.event_seq <= last_applied_seq_) {
        // Already applied. A repeated packet must not kill an actor twice.
        //
        // The acknowledgement goes out anyway. The host resends what it has
        // not seen acknowledged, so if the first acknowledgement was lost the
        // host would resend this event for the rest of the session, and the
        // guest would drop it again and again.
        dropped_events_++;
        ack_due_.store(true, std::memory_order_release);
        return;
    }
    if (event.state.event_seq - last_applied_seq_ > kMaxPendingEvents) {
        // Too far ahead to be kept: the queue of the early events is
        // bounded, and the host resends this one until it is acknowledged.
        overflow_events_++;
        return;
    }
    if (event.state.event_seq > last_applied_seq_ + 1) {
        // A hole in the sequence. The guest waits for the missing one.
        //
        // The hole is not a divergence: the host publishes from two threads,
        // and the packet of the sequence 6 can reach the guest before the
        // one of the sequence 5. The guest waits for the 5, the 5 turns up
        // and the hole closes: that is a hiccup. It is counted apart, and
        // it only becomes a divergence when the event never turns up.
        if (open_holes_.insert(last_applied_seq_ + 1).second) {
            hole_count_++;
            divergence_count_++;
        }
        pending_events_[event.state.event_seq] = event;
        return;
    }
    // The event that was missing turned up: the hole closes. The count of
    // the divergences goes down on the next tick, so a hole that closes is
    // a hiccup and not a divergence.
    if (open_holes_.erase(event.state.event_seq) > 0) {
        filled_holes_.push_back(event.state.event_seq);
    }
    last_applied_seq_ = event.state.event_seq;
    ApplyEvent(event);
    DrainPending();

    // The mission is over: the round ends on the guest too.
    if (event.state.event_type == static_cast<uint8_t>(coop::EventType::MissionEnded)) {
        phase_.store(coop::Phase::Ended, std::memory_order_release);
        LOGI("coop: round epoch=%u ended", start_epoch_.load(std::memory_order_acquire));
    }

    // Tell the host how far we got, so it can stop sending. One
    // acknowledgement per tick says it for every event of the tick.
    ack_due_.store(true, std::memory_order_release);
}

// The guest tells the host how far it got. The acknowledgement is
// idempotent: it says "everything up to this sequence is applied", so the
// guest can send it again without harm.
void CoopSession::SendAck() {
    coop::AckState ack{};
    ack.start_epoch = start_epoch_.load(std::memory_order_acquire);
    ack.event_seq = last_applied_seq_;
    uint8_t buffer[sizeof(PacketHeader) + sizeof(coop::AckState)];
    PacketHeader header{};
    header.magic = kProtocolMagic;
    header.type = static_cast<uint8_t>(MsgType::CoopAck);
    header.player_id = network_.GetLocalPlayerId();
    header.sequence = 0;
    header.timestamp_ms = NowMs();
    std::memcpy(buffer, &header, sizeof(header));
    const size_t written = coop::EncodeAck(ack, buffer + sizeof(header), sizeof(buffer) - sizeof(header));
    if (written == 0) return;
    acks_sent_++;
    network_.SendCoopToHost(buffer, sizeof(header) + written);
}

void CoopSession::OnCoopAck(uint8_t player_id, const uint8_t* data, size_t size) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    coop::AckState ack{};
    if (!coop::DecodeAck(data, size, &ack)) return;
    if (ack.start_epoch != start_epoch_.load(std::memory_order_acquire)) {
        stale_count_++;
        return;
    }
    if (player_id == 0 || player_id >= kMaxPlayers) return;
    std::lock_guard<std::mutex> lock(mutex_);
    const uint32_t joined = network_.GetJoinCount(player_id);
    if (joined != ack_join_[player_id]) {
        // a new connection of this slot: its old acknowledgements are not its
        ack_join_[player_id] = joined;
        ack_counted_[player_id] = false;
        acked_seq_[player_id] = 0;
    }
    if (!ack_counted_[player_id] || ack.event_seq > acked_seq_[player_id]) acked_seq_[player_id] = ack.event_seq;
    ack_counted_[player_id] = true;
    // Everything every counted guest acknowledged is done with. A guest that
    // left stops counting, so it cannot hold the list forever.
    uint32_t floor = acked_seq_[player_id];
    for (size_t p = 1; p < kMaxPlayers; ++p) {
        if (!ack_counted_[p]) continue;
        if (!(present_mask_ & (1u << p))) { ack_counted_[p] = false; continue; }
        floor = std::min(floor, acked_seq_[p]);
    }
    // The events that crossed: the guest says how far it got, and the
    // number it says is the number of the events both sides handled.
    if (ack.event_seq > crossed_events_) crossed_events_ = ack.event_seq;
    // The round trip, from the newest event that went out once: the
    // acknowledgement of a resent one cannot tell which copy it answers.
    const uint32_t now = NowMs();
    for (const PendingEvent& pending : unacked_) {
        if (pending.seq > ack.event_seq) break;
        if (pending.seq != ack.event_seq || !pending.sent || pending.resent) continue;
        const float sample = std::max(1.0f, static_cast<float>(now - pending.sent_ms));
        srtt_ms_ = srtt_ms_ <= 0.0f ? sample : srtt_ms_ * 0.875f + sample * 0.125f;
    }
    unacked_.erase(std::remove_if(unacked_.begin(), unacked_.end(),
                                  [floor](const PendingEvent& pending) { return pending.seq <= floor; }),
                   unacked_.end());
}


bool CoopSession::SubmitCommand(const coop::Event& command) {
    if (!IsEnabled() || !IsGuest() || GetPhase() != coop::Phase::InMission) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (pending_commands_.size() >= 128) return false;
    coop::Event outgoing = command;
    outgoing.state.start_epoch = GetStartEpoch();
    outgoing.state.event_seq = ++next_command_;
    pending_commands_.push_back(outgoing);
    return true;
}

void CoopSession::OnCoopCommand(uint8_t player_id, const uint8_t* data, size_t size) {
    if (!IsEnabled() || !IsHost() || player_id == 0 || player_id >= kMaxPlayers || GetPhase() != coop::Phase::InMission) return;
    coop::Event command;
    if (!coop::DecodeEvent(data, size, &command) || command.state.start_epoch != GetStartEpoch() ||
        (command.state.event_type != uint8_t(coop::EventType::HitIntent) &&
         command.state.event_type != uint8_t(coop::EventType::PvpShot) &&
         command.state.event_type != uint8_t(coop::EventType::PvpRematch) &&
         command.state.event_type != uint8_t(coop::EventType::PvpLoadoutCommand) &&
         command.state.event_type != uint8_t(coop::EventType::PvpSpawnAck) &&
         command.state.event_type != uint8_t(coop::EventType::PvpTeamSwitch) &&
         command.state.event_type != uint8_t(coop::EventType::ObjectHitIntent) &&
         command.state.event_type != uint8_t(coop::EventType::TriggerIntent) &&
         command.state.event_type != uint8_t(coop::EventType::PickupIntent) &&
         command.state.event_type != uint8_t(coop::EventType::PushIntent) &&
         command.state.event_type != uint8_t(coop::EventType::GrenadeThrow) &&
         command.state.event_type != uint8_t(coop::EventType::MissionProgress))) return;
    std::lock_guard<std::mutex> lock(mutex_);
    const uint32_t joined = network_.GetJoinCount(player_id);
    if (joined != command_join_[player_id]) {
        command_join_[player_id] = joined;
        if (last_command_[player_id] || !commands_[player_id].empty())
            LOGI("coop: commands reset player=%u join=%u last=%u", player_id, joined, last_command_[player_id]);
        last_command_[player_id] = 0;
        commands_[player_id].clear();
    }
    const uint32_t seq = command.state.event_seq;
    if (seq <= last_command_[player_id] || seq - last_command_[player_id] > 128) return;
    command.state.damage_type = player_id;
    commands_[player_id].emplace(seq, command);
}

void CoopSession::PumpCommands(float dt) {
    if (GetPhase() != coop::Phase::InMission) return;
    if (IsHost()) {
        // Network callbacks only enqueue. Dispatch and publish outside the
        // transport lock to avoid reversing the event sender's lock order.
        for (size_t p = 1; p < kMaxPlayers; ++p) {
            for (unsigned i = 0; i < 128; ++i) {
                coop::Event command;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    auto it = commands_[p].find(last_command_[p] + 1);
                    if (it == commands_[p].end()) break;
                    command = it->second;
                }
                // The campaign's commands mean nothing in a match, and one of
                // them made the host call native code on an address the guest
                // picked (a trigger). A PvP or TDM host consumes them unapplied:
                // they hold a place in the guest's sequence, and refusing one
                // outright stalled every command behind it (shots included).
                const auto type = coop::EventType(command.state.event_type);
                const bool campaign_only = type == coop::EventType::HitIntent || type == coop::EventType::TriggerIntent ||
                                           type == coop::EventType::PickupIntent ||
                                           type == coop::EventType::MissionProgress;
                if (GetGameMode() != coop::GameMode::Coop && campaign_only) {
                    static uint32_t ignored = 0;
                    if (++ignored <= 5 || ignored % 1000 == 0)
                        LOGI("coop: command ignored player=%zu type=%u (campaign only, %u so far)", p,
                             unsigned(command.state.event_type), ignored);
                } else if (!command_handler_ || !command_handler_(command)) {
                    break;
                }
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    last_command_[p] = command.state.event_seq;
                    commands_[p].erase(last_command_[p]);
                }
                coop::Event ack;
                ack.state.event_type = uint8_t(coop::EventType::CommandAccepted);
                ack.state.extra = command.state.event_seq;
                ack.state.damage_type = static_cast<uint8_t>(p);
                PublishEvent(ack);
            }
        }
    } else if (IsGuest()) {
        // A new command (a shot, a melee) goes out on the next frame; the
        // ones not accepted yet go again every 100 ms. Holding new ones for
        // the 100 ms tick added up to a tenth of a second to every shot.
        command_timer_ += dt;
        const bool resend = command_timer_ >= 0.1f;
        if (resend) command_timer_ = 0;
        std::vector<coop::Event> pending;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // the resend is the oldest 16, like the host's: all 128 every 100 ms ran the
            // guest through the host's packet limit while the host was not accepting
            size_t resent = 0;
            for (const auto& command : pending_commands_) {
                if (command.state.event_seq > sent_command_) pending.push_back(command);
                else if (resend && resent < 16) { pending.push_back(command); ++resent; }
            }
            for (const auto& command : pending)
                sent_command_ = std::max(sent_command_, command.state.event_seq);
        }
        for (const auto& command : pending) {
            uint8_t buffer[sizeof(PacketHeader) + sizeof(coop::EventState)];
            PacketHeader header{};
            header.magic = kProtocolMagic;
            header.type = uint8_t(MsgType::CoopCommand);
            header.player_id = network_.GetLocalPlayerId();
            std::memcpy(buffer, &header, sizeof(header));
            const auto written = coop::EncodeEvent(command, buffer + sizeof(header), sizeof(buffer) - sizeof(header));
            if (written) network_.SendCoopToHost(buffer, sizeof(header) + written);
        }
    }
}

void CoopSession::OnCoopInput(uint8_t player_id, const uint8_t* data, size_t size) {
    if (!enabled_.load(std::memory_order_acquire) || !IsHost()) return;
    if (player_id != 1) return;  // this host (0) currently admits one remote player
    if (phase_.load(std::memory_order_acquire) != coop::Phase::InMission) return;

    coop::PlayerInput input{};
    if (!coop::DecodePlayerInput(data, size, &input)) return;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!enabled_.load(std::memory_order_acquire) || !IsHost() ||
            phase_.load(std::memory_order_acquire) != coop::Phase::InMission) return;
        if (input.state.start_epoch != start_epoch_.load(std::memory_order_acquire) ||
            input.state.session_id != session_id_.load(std::memory_order_acquire)) {
            // The sample belongs to another round or another room. It is
            // counted: a guest that keeps sending samples the host refuses
            // is otherwise invisible.
            dropped_inputs_.fetch_add(1, std::memory_order_relaxed);
            stale_count_++;
            return;
        }
        if (have_remote_input_seq_ && !IsSequenceAfter(input.state.input_seq, last_remote_input_seq_)) {
            // A repeated sample. It is dropped and counted. The host does
            // not answer it again: the answer of a sequence the guest
            // already has would put the guest's view of the round back, and
            // the answer of the next sample is on its way anyway.
            dropped_inputs_.fetch_add(1, std::memory_order_relaxed);
        } else {
            // Retain the newest bounded window if the game tick falls
            // behind. Held buttons and movement stay with the newest
            // samples; pressed edges are ORed forward, and discarded look
            // deltas are accumulated with clamping.
            if (remote_inputs_.size() >= kMaxRemoteInputQueue) {
                const coop::PlayerInput dropped = remote_inputs_.front();
                remote_inputs_.pop_front();
                coop::PlayerInput& next = remote_inputs_.empty() ? input : remote_inputs_.front();
                next.state.pressed_buttons |= dropped.state.pressed_buttons;
                next.state.look_x = ClampLookDelta(static_cast<int32_t>(next.state.look_x) + dropped.state.look_x);
                next.state.look_y = ClampLookDelta(static_cast<int32_t>(next.state.look_y) + dropped.state.look_y);
            }
            last_remote_input_seq_ = input.state.input_seq;
            have_remote_input_seq_ = true;
            remote_inputs_.push_back(input);
        }
    }
}

void CoopSession::OnCoopInputAccepted(const uint8_t* data, size_t size) {
    if (!enabled_.load(std::memory_order_acquire) || !IsGuest() ||
        phase_.load(std::memory_order_acquire) != coop::Phase::InMission) return;
    coop::InputAccepted accepted{};
    if (!coop::DecodeInputAccepted(data, size, &accepted)) return;
    if (accepted.state.session_id != guest_session_id_.load(std::memory_order_acquire) ||
        accepted.state.start_epoch != start_epoch_.load(std::memory_order_acquire)) {
        stale_count_++;
        return;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!enabled_.load(std::memory_order_acquire) || !IsGuest() ||
            phase_.load(std::memory_order_acquire) != coop::Phase::InMission ||
            accepted.state.session_id != guest_session_id_.load(std::memory_order_acquire) ||
            accepted.state.start_epoch != start_epoch_.load(std::memory_order_acquire)) return;
        if (!have_sent_input_seq_ || IsSequenceAfter(accepted.state.accepted_input_seq, last_sent_input_seq_) ||
            (have_last_accepted_input_ &&
             !IsSequenceAfter(accepted.state.accepted_input_seq, last_accepted_input_.state.accepted_input_seq))) {
            stale_count_++;
            return;
        }
        last_accepted_input_ = accepted;
        have_last_accepted_input_ = true;
    }
    if (TraceCoopInput() && accepted.state.accepted_input_seq % 30 == 1) {
        LOGI("coop: input_staged_ack_recv epoch=%u input_seq=%u host_frame=%u", accepted.state.start_epoch,
             accepted.state.accepted_input_seq, accepted.state.host_frame);
    }
}

}  // namespace net
