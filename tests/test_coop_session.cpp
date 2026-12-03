// Standalone test of the co-op session: the room, the load barrier, the
// sequence rules and the acknowledgement. Real UDP on localhost, two
// processes.
// Build: clang++ -std=c++20 -Isrc -Isdk/runtime tests/test_coop_session.cpp \
//        src/net/network.cpp src/net/coop_protocol.cpp src/net/coop_session.cpp \
//        sdk/runtime/core/log.cpp -pthread -o /tmp/test_coop_session
#include "net/coop_session.h"
#include "common/options.h"

#include <algorithm>
#include <arpa/inet.h>
#include <poll.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <stdexcept>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace game {
Options& Opt() {
    static Options opts;
    return opts;
}
}  // namespace game

using namespace net;
using namespace net::coop;

namespace {

[[noreturn]] void Fail(const char* message, int line) {
    throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + message);
}

#define CHECK(expr) do { if (!(expr)) Fail(#expr, __LINE__); } while (false)

uint16_t FindFreeUdpPort() {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(fd >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    socklen_t len = sizeof(addr);
    CHECK(getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
    close(fd);
    return ntohs(addr.sin_port);
}

void WriteLine(int fd, const std::string& text) {
    const std::string line = text + "\n";
    size_t written = 0;
    while (written < line.size()) {
        const ssize_t n = write(fd, line.data() + written, line.size() - written);
        if (n <= 0) break;
        written += static_cast<size_t>(n);
    }
}

bool ReadLine(int fd, std::string& out) {
    out.clear();
    char c = 0;
    while (true) {
        const ssize_t n = read(fd, &c, 1);
        if (n <= 0) return !out.empty();
        if (c == '\n') return true;
        out.push_back(c);
    }
}

// The socket is only serviced when the manager is updated, so waiting for a
// line means ticking the network while the wait goes on. Otherwise the two
// sides wait for each other and nobody moves.
class Waiter {
public:
    Waiter(int fd, NetworkManager& network, CoopSession& session)
        : fd_(fd), network_(network), session_(session) {}

    bool Line(std::string& out, int timeout_ms) {
        const uint64_t deadline = NowMs() + static_cast<uint64_t>(timeout_ms);
        while (true) {
            pollfd entry{};
            entry.fd = fd_;
            entry.events = POLLIN;
            const int ready = poll(&entry, 1, 20);
            network_.Update(0.02f);
            session_.Update(0.02f);
            if (ready > 0 && (entry.revents & POLLIN)) return ReadLine(fd_, out);
            if (NowMs() >= deadline) return false;
        }
    }

private:
    static uint64_t NowMs() {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    int fd_;
    NetworkManager& network_;
    CoopSession& session_;
};

// The part of a packet that follows the header, so a test can call the
// session the way the transport does.
std::vector<uint8_t> EncodeRoom(const Room& room) {
    std::vector<uint8_t> bytes(sizeof(RoomState));
    coop::EncodeRoom(room, bytes.data(), bytes.size());
    return bytes;
}

std::vector<uint8_t> EncodeEvent(const Event& event) {
    std::vector<uint8_t> bytes(sizeof(EventState));
    coop::EncodeEvent(event, bytes.data(), bytes.size());
    return bytes;
}

bool SendInputPacket(NetworkManager& network, const PlayerInput& input, uint8_t claimed_player_id) {
    std::vector<uint8_t> packet(sizeof(PacketHeader) + sizeof(PlayerInputState));
    PacketHeader header{};
    header.magic = kProtocolMagic;
    header.type = static_cast<uint8_t>(MsgType::CoopInput);
    header.player_id = claimed_player_id;
    header.sequence = static_cast<uint16_t>(input.state.input_seq);
    header.timestamp_ms = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    std::memcpy(packet.data(), &header, sizeof(header));
    const size_t payload = coop::EncodePlayerInput(input, packet.data() + sizeof(header),
                                                   packet.size() - sizeof(header));
    if (payload == 0) return false;
    network.SendCoopToHost(packet.data(), sizeof(header) + payload);
    return true;
}

// The payload of an input packet, the way the transport hands it to the
// session of the host. The bytes are empty when the input is not one the
// wire can carry.
std::vector<uint8_t> EncodeInput(const PlayerInput& input) {
    std::vector<uint8_t> bytes(sizeof(PlayerInputState));
    if (coop::EncodePlayerInput(input, bytes.data(), bytes.size()) == 0) bytes.clear();
    return bytes;
}

// The acknowledgement of the host, the way the transport hands it to the
// session of the guest.
std::vector<uint8_t> EncodeAccepted(const InputAccepted& accepted) {
    std::vector<uint8_t> bytes(sizeof(InputAcceptedState));
    if (coop::EncodeInputAccepted(accepted, bytes.data(), bytes.size()) == 0) bytes.clear();
    return bytes;
}

// The guest feeds an acknowledgement into its own session, the way a
// packet from the network arrives there. The session has to refuse the
// ones that do not belong to this round.
bool FeedAccepted(CoopSession& session, const InputAccepted& accepted) {
    const auto bytes = EncodeAccepted(accepted);
    if (bytes.empty()) return false;
    session.OnCoopInputAccepted(bytes.data(), bytes.size());
    return true;
}

// The payload of a pose packet, the way the transport hands it to the
// session of the guest. The bytes are empty when the pose is not one the
// wire can carry.
std::vector<uint8_t> EncodePose(const PlayerPose& pose) {
    std::vector<uint8_t> bytes(sizeof(PlayerPoseState));
    if (coop::EncodePlayerPose(pose, bytes.data(), bytes.size()) == 0) bytes.clear();
    return bytes;
}

// The guest feeds a pose into its own session, the way a packet from the
// network arrives there. The session has to refuse the ones that do not
// belong to this round.
bool FeedPose(CoopSession& session, const PlayerPose& pose) {
    const auto bytes = EncodePose(pose);
    if (bytes.empty()) return false;
    session.OnCoopPose(bytes.data(), bytes.size());
    return true;
}

// A pose the guest sends to the host, the way the transport would send it.
// The host owns the pose of the partner: it must not take one.
bool SendPosePacket(NetworkManager& network, const PlayerPose& pose) {
    std::vector<uint8_t> packet(sizeof(PacketHeader) + sizeof(PlayerPoseState));
    PacketHeader header{};
    header.magic = kProtocolMagic;
    header.type = static_cast<uint8_t>(MsgType::CoopPose);
    header.player_id = network.GetLocalPlayerId();
    header.sequence = static_cast<uint16_t>(pose.state.pose_seq);
    header.timestamp_ms = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    std::memcpy(packet.data(), &header, sizeof(header));
    const size_t payload = coop::EncodePlayerPose(pose, packet.data() + sizeof(header),
                                                   packet.size() - sizeof(header));
    if (payload == 0) return false;
    return network.SendCoopToHost(packet.data(), sizeof(header) + payload);
}

// The pose as a line of text: the fields come in a fixed order, so the
// host can read them. Nine digits of a float is enough to come back the
// same float.
std::string PoseText(const PlayerPose& pose) {
    std::ostringstream out;
    out << std::setprecision(9) << pose.state.pose_seq << " " << pose.state.host_frame << " "
        << pose.state.position[0] << " " << pose.state.position[1] << " " << pose.state.position[2]
        << " " << pose.state.yaw << " " << pose.state.pitch << " " << pose.state.speed << " "
        << pose.state.flags << " " << pose.state.session_id << " " << pose.state.start_epoch;
    return out.str();
}

// A sample of the intent, the way the guest builds it.
PlayerInput MakeInput(uint32_t session_id, uint32_t epoch, uint32_t seq) {
    PlayerInput input{};
    input.state.session_id = session_id;
    input.state.start_epoch = epoch;
    input.state.input_seq = seq;
    input.state.client_tick = 100 + seq;
    input.state.move_x = 100;
    input.state.move_y = -200;
    input.state.look_x = 10;
    input.state.look_y = -10;
    input.state.held_buttons = kInputFire;
    input.state.pressed_buttons = 0;
    return input;
}

Event MakeEvent(uint32_t epoch, uint32_t seq) {
    Event event{};
    event.state.start_epoch = epoch;
    event.state.event_seq = seq;
    event.state.event_type = static_cast<uint8_t>(EventType::ActorDamaged);
    event.state.value = 10.0f;
    return event;
}

// The ordering rules, without a network. The session is told about a room
// and then about events, the way the transport would.
// A guest adopts the host mode before Loading can launch the level. Unknown
// modes and stale rooms must not change rules underneath a loaded world.
void TestRoomGameMode() {
    CoopSession session(NetworkManager::Get());
    session.SetEnabled(true);
    CHECK(session.GetGameMode() == GameMode::Coop);
    Room room{};
    room.state.session_id = 123;
    room.state.revision = 1;
    room.state.phase = uint8_t(Phase::Loading);
    room.state.reserved = uint8_t(GameMode::PvpArena);
    auto bytes = EncodeRoom(room);
    session.OnCoopRoom(bytes.data(), bytes.size());
    CHECK(session.GetGameMode() == GameMode::PvpArena);
    CHECK(session.GetPhase() == Phase::Loading);
    room.state.revision = 2;
    room.state.reserved = 255;
    bytes = EncodeRoom(room);
    session.OnCoopRoom(bytes.data(), bytes.size());
    CHECK(session.GetGameMode() == GameMode::PvpArena);
    room.state.revision = 0;
    room.state.reserved = uint8_t(GameMode::Coop);
    bytes = EncodeRoom(room);
    session.OnCoopRoom(bytes.data(), bytes.size());
    CHECK(session.GetGameMode() == GameMode::PvpArena);
    session.SetGameMode(GameMode::Coop); // immutable while enabled
    CHECK(session.GetGameMode() == GameMode::PvpArena);
    session.SetEnabled(false);
}

void TestOrderingRules() {
    CoopSession session(NetworkManager::Get());
    session.SetEnabled(true);
    session.SetTimeouts(2.0f, 8.0f);

    uint32_t applied = 0;
    uint32_t applied_seq = 0;
    session.SetEventHandler([&](const Event& event) {
        applied++;
        applied_seq = event.state.event_seq;
    });

    // The guest learns the round from the room.
    Room room{};
    room.state.session_id = 1;
    room.state.revision = 1;
    room.state.start_epoch = 4;
    // A round this guest loaded with the others: it saw the room load first.
    room.state.phase = static_cast<uint8_t>(Phase::Loading);
    const auto loading_bytes = EncodeRoom(room);
    session.OnCoopRoom(loading_bytes.data(), loading_bytes.size());
    room.state.revision++;
    room.state.phase = static_cast<uint8_t>(Phase::InMission);
    const auto room_bytes = EncodeRoom(room);
    session.OnCoopRoom(room_bytes.data(), room_bytes.size());
    CHECK(session.GetStartEpoch() == 4);
    CHECK(session.GetPhase() == Phase::InMission);

    // An event of another round is dropped and does not count as applied.
    Event old_event = MakeEvent(3, 1);
    const auto old_bytes = EncodeEvent(old_event);
    session.OnCoopEvent(old_bytes.data(), old_bytes.size());
    CHECK(applied == 0);
    CHECK(session.GetStaleCount() == 1);

    // The first event of the round is applied.
    Event first = MakeEvent(4, 1);
    const auto first_bytes = EncodeEvent(first);
    session.OnCoopEvent(first_bytes.data(), first_bytes.size());
    CHECK(applied == 1);
    CHECK(applied_seq == 1);

    // The same event again is not applied twice.
    session.OnCoopEvent(first_bytes.data(), first_bytes.size());
    CHECK(applied == 1);
    CHECK(session.GetDroppedEventCount() == 1);

    // ... but it is acknowledged again. The host resends what it has not seen
    // acknowledged, so an event that arrives twice and is not acknowledged
    // the second time is resent for the rest of the session.
    //
    // The acknowledgement goes out once per tick (the Flush), whatever the
    // number of events of the tick.
    const uint32_t acks = session.GetAckCount();
    session.OnCoopEvent(first_bytes.data(), first_bytes.size());
    session.OnCoopEvent(first_bytes.data(), first_bytes.size());
    session.Flush();
    CHECK(session.GetAckCount() == acks + 1);
    CHECK(applied == 1);

    // An event that arrives early waits for its turn, and the hole is
    // counted so it is visible.
    Event third = MakeEvent(4, 3);
    const auto third_bytes = EncodeEvent(third);
    session.OnCoopEvent(third_bytes.data(), third_bytes.size());
    CHECK(applied == 1);
    CHECK(session.GetDivergenceCount() == 1);

    // The missing one arrives: the two go through in order.
    Event second = MakeEvent(4, 2);
    const auto second_bytes = EncodeEvent(second);
    session.OnCoopEvent(second_bytes.data(), second_bytes.size());
    CHECK(applied == 3);
    CHECK(applied_seq == 3);
    CHECK(session.GetDivergenceCount() == 1);

    // A room that is not newer is not news.
    const auto old_room_bytes = EncodeRoom(room);
    session.OnCoopRoom(old_room_bytes.data(), old_room_bytes.size());
    CHECK(session.GetRoom().state.revision == room.state.revision);
}

// A part of a snapshot, the way the transport hands it to the session of
// the guest: the actors [first, first + count) of a world of `total`.
std::vector<uint8_t> EncodeSnapshotPart(uint32_t epoch, uint32_t seq, uint32_t total, uint32_t index) {
    Snapshot part{};
    part.header.start_epoch = epoch;
    part.header.sequence = seq;
    part.header.total_actors = static_cast<uint16_t>(total);
    part.header.part_count = static_cast<uint8_t>(total == 0 ? 1 : (total + kMaxActorsPerSnapshot - 1) / kMaxActorsPerSnapshot);
    part.header.part_index = static_cast<uint8_t>(index);
    const uint32_t first = index * uint32_t(kMaxActorsPerSnapshot);
    const uint32_t count = std::min<uint32_t>(uint32_t(kMaxActorsPerSnapshot), total - first);
    part.header.actor_count = count;
    for (uint32_t i = 0; i < count; ++i) {
        part.actors[i].native_a = 1000 + first + i;
        part.actors[i].native_b = seq;
        part.actors[i].generation = 1;
    }
    std::vector<uint8_t> bytes(kMaxSnapshotBytes);
    const size_t written = coop::EncodeSnapshot(part, bytes.data(), bytes.size());
    bytes.resize(written);
    return bytes;
}

void FeedSnapshotPart(CoopSession& session, uint32_t epoch, uint32_t seq, uint32_t total, uint32_t index) {
    const auto bytes = EncodeSnapshotPart(epoch, seq, total, index);
    CHECK(!bytes.empty());
    session.OnCoopSnapshot(bytes.data(), bytes.size());
}

// The order of the snapshots and their parts, without a network. The guest
// applies the newest world and never an older one after it, and a world of
// more than one datagram is applied whole or not at all.
void TestSnapshotRules() {
    CoopSession session(NetworkManager::Get());
    session.SetEnabled(true);

    uint32_t applied = 0;
    Snapshot last{};
    session.SetSnapshotHandler([&](const Snapshot& snapshot) {
        applied++;
        last = snapshot;
    });

    Room room{};
    room.state.session_id = 1;
    room.state.revision = 1;
    room.state.start_epoch = 4;
    // A round this guest loaded with the others: it saw the room load first.
    room.state.phase = static_cast<uint8_t>(Phase::Loading);
    const auto loading_bytes = EncodeRoom(room);
    session.OnCoopRoom(loading_bytes.data(), loading_bytes.size());
    room.state.revision++;
    room.state.phase = static_cast<uint8_t>(Phase::InMission);
    const auto room_bytes = EncodeRoom(room);
    session.OnCoopRoom(room_bytes.data(), room_bytes.size());

    // The snapshot 5 is applied; the 3, older, arrives after it and is
    // dropped; the 5 again is a repeat and is dropped; the 6 is applied.
    FeedSnapshotPart(session, 4, 5, 3, 0);
    CHECK(applied == 1);
    CHECK(last.header.sequence == 5);
    FeedSnapshotPart(session, 4, 3, 3, 0);
    CHECK(applied == 1);
    CHECK(last.header.sequence == 5);
    FeedSnapshotPart(session, 4, 5, 3, 0);
    CHECK(applied == 1);
    CHECK(session.GetStaleSnapshotCount() == 2);
    FeedSnapshotPart(session, 4, 6, 3, 0);
    CHECK(applied == 2);
    CHECK(last.header.sequence == 6);

    // A world of 50 actors comes in three parts, in any order, and is
    // applied once, whole, with the actors in their places.
    FeedSnapshotPart(session, 4, 7, 50, 2);
    FeedSnapshotPart(session, 4, 7, 50, 0);
    CHECK(applied == 2);
    FeedSnapshotPart(session, 4, 7, 50, 0);  // a repeated part changes nothing
    CHECK(applied == 2);
    FeedSnapshotPart(session, 4, 7, 50, 1);
    CHECK(applied == 3);
    CHECK(last.header.sequence == 7);
    CHECK(last.header.actor_count == 50);
    for (uint32_t i = 0; i < 50; ++i) CHECK(last.actors[i].native_a == 1000 + i);

    // A world that lost a part is never applied: the next one replaces it,
    // and the part of the lost one that arrives late is dropped.
    FeedSnapshotPart(session, 4, 8, 50, 0);
    FeedSnapshotPart(session, 4, 8, 50, 1);
    FeedSnapshotPart(session, 4, 9, 50, 0);
    FeedSnapshotPart(session, 4, 9, 50, 1);
    FeedSnapshotPart(session, 4, 9, 50, 2);
    CHECK(applied == 4);
    CHECK(last.header.sequence == 9);
    CHECK(session.GetIncompleteSnapshotCount() == 1);
    FeedSnapshotPart(session, 4, 8, 50, 2);
    CHECK(applied == 4);
    CHECK(last.header.sequence == 9);

    // A snapshot of another round is not this round's.
    FeedSnapshotPart(session, 3, 10, 3, 0);
    CHECK(applied == 4);

    // A new round numbers its snapshots from one again.
    room.state.revision++;
    room.state.start_epoch = 5;
    const auto next_room = EncodeRoom(room);
    session.OnCoopRoom(next_room.data(), next_room.size());
    FeedSnapshotPart(session, 5, 1, 3, 0);
    CHECK(applied == 5);
    CHECK(last.header.sequence == 1);
}

// A guest that joins a round already in progress (it never saw the round
// load) missed the events before it: the first event it gets
// sets where its sequence starts, instead of waiting for event 1 for good.
void TestLateJoinAdoptsEventBase() {
    CoopSession session(NetworkManager::Get());
    session.SetEnabled(true);
    uint32_t applied = 0;
    uint32_t applied_seq = 0;
    session.SetEventHandler([&](const Event& event) {
        applied++;
        applied_seq = event.state.event_seq;
    });
    Room room{};
    room.state.session_id = 1;
    room.state.revision = 1;
    room.state.start_epoch = 3;
    room.state.phase = static_cast<uint8_t>(Phase::InMission);
    // straight into a round in progress: it never saw this round load
    const auto room_bytes = EncodeRoom(room);
    session.OnCoopRoom(room_bytes.data(), room_bytes.size());
    for (uint32_t seq = 400; seq <= 402; ++seq) {
        const auto bytes = EncodeEvent(MakeEvent(3, seq));
        session.OnCoopEvent(bytes.data(), bytes.size());
    }
    CHECK(applied == 3);
    CHECK(applied_seq == 402);
    // an old resend is a repeat, not a new event
    const auto old = EncodeEvent(MakeEvent(3, 399));
    session.OnCoopEvent(old.data(), old.size());
    CHECK(applied == 3);
}

// The events that arrive ahead of a hole are kept, but not without end:
// one too far ahead is dropped, and the host's resend brings it back.
void TestPendingEventsAreBounded() {
    CoopSession session(NetworkManager::Get());
    session.SetEnabled(true);
    uint32_t applied = 0;
    uint32_t applied_seq = 0;
    session.SetEventHandler([&](const Event& event) {
        applied++;
        applied_seq = event.state.event_seq;
    });
    Room room{};
    room.state.session_id = 1;
    room.state.revision = 1;
    room.state.start_epoch = 2;
    // A round this guest loaded with the others: it saw the room load first.
    room.state.phase = static_cast<uint8_t>(Phase::Loading);
    const auto loading_bytes = EncodeRoom(room);
    session.OnCoopRoom(loading_bytes.data(), loading_bytes.size());
    room.state.revision++;
    room.state.phase = static_cast<uint8_t>(Phase::InMission);
    const auto room_bytes = EncodeRoom(room);
    session.OnCoopRoom(room_bytes.data(), room_bytes.size());

    // The 1 is lost; 2 .. 400 arrive.
    for (uint32_t seq = 2; seq <= 400; ++seq) {
        const auto bytes = EncodeEvent(MakeEvent(2, seq));
        session.OnCoopEvent(bytes.data(), bytes.size());
    }
    CHECK(applied == 0);
    // 2 .. 256 are kept, 257 .. 400 are too far ahead
    CHECK(session.GetOverflowEventCount() == 400 - 256);

    // The 1 turns up: what was kept goes through, in order.
    const auto first = EncodeEvent(MakeEvent(2, 1));
    session.OnCoopEvent(first.data(), first.size());
    CHECK(applied == 256);
    CHECK(applied_seq == 256);

    // The resend of the ones that were dropped closes the rest.
    for (uint32_t seq = 257; seq <= 400; ++seq) {
        const auto bytes = EncodeEvent(MakeEvent(2, seq));
        session.OnCoopEvent(bytes.data(), bytes.size());
    }
    CHECK(applied == 400);
    CHECK(applied_seq == 400);
}

// The two processes. The parent hosts, the child joins, and they talk over
// the test's own pipes so the test can drive the order of the steps.
int RunGuest(uint16_t port, int control_fd, int report_fd, int scenario) {
    NetworkManager& network = NetworkManager::Get();
    CoopSession session(network);
    session.SetEnabled(true);
    session.SetTimeouts(2.0f, 8.0f);

    uint32_t applied = 0;
    session.SetEventHandler([&](const Event&) { applied++; });
    Snapshot last_snapshot{};
    session.SetSnapshotHandler([&](const Snapshot& snapshot) { last_snapshot = snapshot; });

    // The round the guest is in and the one before it. The sequence of the
    // input belongs to the round, so the number of the round that is over
    // is what a stale input carries.
    uint32_t current_epoch = 0;
    uint32_t previous_epoch = 0;
    session.SetRoundHandler([&](uint32_t epoch, bool started) {
        if (!started) return;
        if (current_epoch != 0 && epoch != current_epoch) previous_epoch = current_epoch;
        current_epoch = epoch;
    });

    // The number that the guest gives to its own samples. The guest
    // numbers the samples of the round; the host counts them.
    uint32_t next_input_seq = 1;

    if (!network.ConnectTo("127.0.0.1", port)) {
        WriteLine(report_fd, "error connect");
        return 1;
    }
    // The host may not be up yet: the client keeps asking.
    for (int i = 0; i < 200 && !network.IsConnected(); ++i) {
        network.Update(0.02f);
        session.Update(0.02f);
        usleep(20000);
    }
    if (!network.IsConnected()) {
        WriteLine(report_fd, "error connect");
        return 1;
    }
    WriteLine(report_fd, "connected");

    Waiter waiter(control_fd, network, session);
    std::string command;
    while (waiter.Line(command, 10000)) {
        if (command == "loaded") {
            session.SetReady(true);
            session.SetLoaded(true);
            WriteLine(report_fd, "loaded");
        } else if (command == "intent") {
            Event intent{};
            intent.state.event_type = uint8_t(EventType::HitIntent);
            intent.state.value = 12.5f;
            CHECK(session.SubmitCommand(intent));
            WriteLine(report_fd, "intent queued");
        } else if (command == "pending") {
            WriteLine(report_fd, "pending " + std::to_string(session.PendingCommandCount()));
        } else if (command == "hold") {
            // The guest stops answering for a while.
            WriteLine(report_fd, "holding");
            usleep(3000000);
            WriteLine(report_fd, "held");
        } else if (command == "invalid-input") {
            PlayerInput invalid{};
            invalid.state.session_id = session.GetRoom().state.session_id;
            invalid.state.start_epoch = session.GetStartEpoch();
            invalid.state.input_seq = 100;  // invalid epoch/session must not advance monotonic state
            PlayerInput wrong_session = invalid;
            ++wrong_session.state.session_id;
            if (wrong_session.state.session_id == 0) wrong_session.state.session_id = 1;
            PlayerInput wrong_epoch = invalid;
            ++wrong_epoch.state.start_epoch;
            if (wrong_epoch.state.start_epoch == 0) wrong_epoch.state.start_epoch = 1;
            const bool api_rejects = !session.SendPlayerInput(wrong_session) && !session.SendPlayerInput(wrong_epoch);
            const bool sent = SendInputPacket(network, wrong_session, network.GetLocalPlayerId()) &&
                              SendInputPacket(network, wrong_epoch, network.GetLocalPlayerId());
            WriteLine(report_fd, api_rejects && sent ? "invalid input sent" : "invalid input failed");
        } else if (command == "input") {
            PlayerInput input{};
            input.state.session_id = session.GetRoom().state.session_id;
            input.state.start_epoch = session.GetStartEpoch();
            input.state.input_seq = 1;
            input.state.client_tick = 123;
            input.state.move_x = 1200;
            input.state.move_y = -2300;
            input.state.look_x = 3400;
            input.state.look_y = -4500;
            input.state.held_buttons = kInputFire | kInputAim;
            input.state.pressed_buttons = kInputUse;
            const bool first_sent = session.SendPlayerInput(input);
            const bool duplicate_sent = session.SendPlayerInput(input);

            // A valid packet from the joined endpoint is still attributed to
            // that endpoint when its header's player_id metadata is forged.
            PlayerInput next = input;
            next.state.input_seq = 2;
            next.state.client_tick = 124;
            next.state.move_x = -700;
            next.state.look_x = 100;
            next.state.look_y = -100;
            const bool forged_id_sent = SendInputPacket(network, next, 0);
            // Track the same sequence in the guest session too; the raw
            // forged-header packet above only tests endpoint attribution.
            const bool tracked_next_sent = session.SendPlayerInput(next);
            WriteLine(report_fd, first_sent && duplicate_sent && forged_id_sent && tracked_next_sent
                                    ? "input sent " + std::to_string(input.state.session_id)
                                    : "input failed");
        } else if (command == "accepted") {
            coop::InputAccepted accepted{};
            bool got = false;
            for (int i = 0; i < 200 && !got; ++i) {
                network.Update(0.02f);
                session.Update(0.02f);
                got = session.GetLastAcceptedInput(&accepted);
                if (!got) usleep(10000);
            }
            WriteLine(report_fd, got ? "accepted " + std::to_string(accepted.state.accepted_input_seq) +
                                      " " + std::to_string(accepted.state.host_frame)
                                    : "accepted timeout");
        } else if (command == "epoch") {
            WriteLine(report_fd, "epoch " + std::to_string(session.GetStartEpoch()));
        } else if (command == "applied") {
            WriteLine(report_fd, "applied " + std::to_string(applied));
        } else if (command == "snapshot") {
            const uint32_t count = last_snapshot.header.actor_count;
            WriteLine(report_fd, "snapshot " + std::to_string(session.GetReceivedSnapshotCount()) + " " +
                                     std::to_string(count) + " " +
                                     std::to_string(count ? last_snapshot.actors[0].native_a : 0) + " " +
                                     std::to_string(count ? last_snapshot.actors[count - 1].native_a : 0));
        } else if (command == "divergent") {
            WriteLine(report_fd, "divergent " + std::to_string(session.GetDivergenceCount()));
        } else if (command == "counters") {
            WriteLine(report_fd, "counters applied=" + std::to_string(applied) +
                                     " stale=" + std::to_string(session.GetStaleCount()) +
                                     " dropped=" + std::to_string(session.GetDroppedEventCount()) +
                                     " divergent=" + std::to_string(session.GetDivergenceCount()) +
                                     " epoch=" + std::to_string(session.GetStartEpoch()));
        } else if (command == "input-and-command") {
            // The two channels at the same time: the intent the guest plays
            // with and the request the guest asks the host with. They are
            // two packets with two numbers, and neither of them waits for
            // the other.
            for (int i = 0; i < 200 && session.GetPhase() != Phase::InMission; ++i) {
                network.Update(0.02f);
                session.Update(0.02f);
                usleep(10000);
            }
            PlayerInput first{};
            first.state.session_id = session.GetRoom().state.session_id;
            first.state.start_epoch = session.GetStartEpoch();
            first.state.input_seq = 1;
            first.state.client_tick = 500;
            first.state.move_x = 1000;
            first.state.move_y = 2000;
            first.state.look_x = 300;
            first.state.look_y = -300;
            first.state.held_buttons = kInputFire;
            first.state.pressed_buttons = kInputUse;
            PlayerInput second = first;
            second.state.input_seq = 2;
            second.state.client_tick = 501;
            second.state.move_x = -400;
            second.state.move_y = 500;
            second.state.look_x = 700;
            second.state.look_y = 200;
            second.state.held_buttons = kInputFire | kInputAim;
            second.state.pressed_buttons = kInputCrouch;
            const bool intent_sent = session.SendPlayerInput(first) && session.SendPlayerInput(second);
            Event request{};
            request.state.event_type = uint8_t(EventType::HitIntent);
            request.state.value = 12.5f;
            const bool request_queued = session.SubmitCommand(request);
            WriteLine(report_fd, intent_sent && request_queued ? "both sent" : "both failed");
        } else if (command == "stale-acks") {
            // The acknowledgement is bound to the session and to the round,
            // and it only moves forward. A repeated or a forged one is
            // stale: the guest must not believe that the host took a sample
            // that it did not take.
            InputAccepted current{};
            const bool have_current = session.GetLastAcceptedInput(&current);
            const uint32_t stale_before = session.GetStaleCount();
            unsigned fed = 0;
            if (have_current) {
                // The same acknowledgement again, with another frame: a
                // host that took it would move the last accepted input.
                InputAccepted duplicate = current;
                duplicate.state.host_frame = current.state.host_frame + 1000;
                if (FeedAccepted(session, duplicate)) ++fed;
                // A sequence that is not newer than the one that was
                // accepted.
                if (current.state.accepted_input_seq > 1) {
                    InputAccepted older = current;
                    older.state.accepted_input_seq = current.state.accepted_input_seq - 1;
                    older.state.host_frame = current.state.host_frame + 2000;
                    if (FeedAccepted(session, older)) ++fed;
                }
                // Another round.
                InputAccepted other_round = current;
                other_round.state.start_epoch = current.state.start_epoch + 1;
                other_round.state.host_frame = current.state.host_frame + 3000;
                if (FeedAccepted(session, other_round)) ++fed;
                // The round that is over.
                if (previous_epoch != 0) {
                    InputAccepted old_round = current;
                    old_round.state.start_epoch = previous_epoch;
                    old_round.state.host_frame = current.state.host_frame + 4000;
                    if (FeedAccepted(session, old_round)) ++fed;
                }
                // Another session.
                InputAccepted other_session = current;
                other_session.state.session_id = current.state.session_id + 1;
                other_session.state.host_frame = current.state.host_frame + 5000;
                if (FeedAccepted(session, other_session)) ++fed;
            }
            InputAccepted after{};
            const bool still_have = session.GetLastAcceptedInput(&after);
            WriteLine(report_fd, "stale " + std::to_string(session.GetStaleCount() - stale_before) +
                                  " " + std::to_string(fed) +
                                  " " + std::to_string(still_have ? after.state.accepted_input_seq : 0) +
                                  " " + std::to_string(still_have ? after.state.host_frame : 0));
        } else if (command == "session") {
            WriteLine(report_fd, "session " + std::to_string(session.GetRoom().state.session_id) +
                                  " " + std::to_string(session.GetStartEpoch()));
        } else if (command == "last-accepted") {
            InputAccepted accepted{};
            if (session.GetLastAcceptedInput(&accepted)) {
                WriteLine(report_fd, "accepted " + std::to_string(accepted.state.accepted_input_seq) +
                                      " " + std::to_string(accepted.state.host_frame) +
                                      " " + std::to_string(accepted.state.start_epoch));
            } else {
                WriteLine(report_fd, "accepted none");
            }
        } else if (command == "epoch-input") {
            // The sequence starts over in every round: the number of the
            // round is what the sequence belongs to.
            for (int i = 0; i < 200 && session.GetPhase() != Phase::InMission; ++i) {
                network.Update(0.02f);
                session.Update(0.02f);
                usleep(10000);
            }
            PlayerInput input{};
            input.state.session_id = session.GetRoom().state.session_id;
            input.state.start_epoch = session.GetStartEpoch();
            input.state.input_seq = 1;
            input.state.client_tick = 900;
            input.state.move_x = 321;
            input.state.move_y = -123;
            input.state.look_x = 0;
            input.state.look_y = 0;
            input.state.held_buttons = kInputAim;
            input.state.pressed_buttons = 0;
            const bool sent = session.SendPlayerInput(input);
            WriteLine(report_fd, sent ? "input sent " + std::to_string(input.state.start_epoch) + " 1"
                                      : "input failed");
        } else if (command == "old-epoch-input") {
            // An input of the round that is over is not the input of this
            // one, whatever number it carries. The session of the guest
            // refuses to send it, so the packet is forged here.
            for (int i = 0; i < 200 && previous_epoch == 0; ++i) {
                network.Update(0.02f);
                session.Update(0.02f);
                usleep(10000);
            }
            if (previous_epoch == 0) {
                // The guest never saw a round before this one: the host
                // asked for something that does not exist, and the line it
                // reads says so.
                WriteLine(report_fd, "old input failed");
            } else {
                PlayerInput input{};
                input.state.session_id = session.GetRoom().state.session_id;
                input.state.start_epoch = previous_epoch;
                input.state.input_seq = 99;
                input.state.client_tick = 7;
                input.state.move_x = 1234;
                input.state.look_x = 5000;
                input.state.look_y = -5000;
                input.state.held_buttons = kInputFire;
                input.state.pressed_buttons = kInputUse;
                const bool sent = SendInputPacket(network, input, network.GetLocalPlayerId());
                WriteLine(report_fd, sent ? "old input sent " + std::to_string(previous_epoch)
                                          : "old input failed");
            }
        } else if (command == "refused-inputs") {
            // The samples the host has to refuse: one of another round, one
            // of another room, one that repeats a sequence the host already
            // has and one that goes back. The session of the guest refuses
            // to send them, so the packets are forged here.
            for (int i = 0; i < 200 && session.GetPhase() != Phase::InMission; ++i) {
                network.Update(0.02f);
                session.Update(0.02f);
                usleep(10000);
            }
            const uint32_t session_id = session.GetRoom().state.session_id;
            const uint32_t epoch = session.GetStartEpoch();
            const PlayerInput wrong_round = MakeInput(session_id, epoch + 1, 1);
            const PlayerInput wrong_room = MakeInput(session_id + 1, epoch, 2);
            const PlayerInput good = MakeInput(session_id, epoch, 3);
            const PlayerInput backwards = MakeInput(session_id, epoch, 2);
            const bool sent = SendInputPacket(network, wrong_round, network.GetLocalPlayerId()) &&
                              SendInputPacket(network, wrong_room, network.GetLocalPlayerId()) &&
                              SendInputPacket(network, good, network.GetLocalPlayerId()) &&
                              SendInputPacket(network, good, network.GetLocalPlayerId()) &&
                              SendInputPacket(network, backwards, network.GetLocalPlayerId());
            WriteLine(report_fd, sent ? "refused inputs sent" : "refused inputs failed");
        } else if (command == "send-input") {
            // The guest sends one sample of the intent. The number it uses
            // is its own: the guest numbers the samples of the round.
            for (int i = 0; i < 200 && session.GetPhase() != Phase::InMission; ++i) {
                network.Update(0.02f);
                session.Update(0.02f);
                usleep(10000);
            }
            const uint32_t session_id = session.GetRoom().state.session_id;
            const uint32_t epoch = session.GetStartEpoch();
            const PlayerInput input = MakeInput(session_id, epoch, next_input_seq);
            const bool sent = session.SendPlayerInput(input);
            if (sent) ++next_input_seq;
            // The fields come in a fixed order, so the host can read them:
            // the sequence the guest sent, and how many answers the guest
            // counted as stale.
            WriteLine(report_fd, sent ? "input sent " + std::to_string(input.state.input_seq) +
                                        " " + std::to_string(session.GetStaleCount())
                                      : "input failed");
        } else if (command == "send-burst") {
            // The guest sends a burst of samples without waiting for the
            // answers. The answers of the host come back while the guest
            // keeps sending: none of them may be charged as stale.
            for (int i = 0; i < 200 && session.GetPhase() != Phase::InMission; ++i) {
                network.Update(0.02f);
                session.Update(0.02f);
                usleep(10000);
            }
            const uint32_t session_id = session.GetRoom().state.session_id;
            const uint32_t epoch = session.GetStartEpoch();
            bool sent = true;
            for (int i = 0; i < 80; ++i) {
                const PlayerInput input = MakeInput(session_id, epoch, next_input_seq);
                sent = session.SendPlayerInput(input) && sent;
                ++next_input_seq;
            }
            WriteLine(report_fd, sent ? "burst sent " + std::to_string(session.GetStaleCount())
                                      : "burst failed");
        } else if (command == "ask-accepted") {
            // The guest asks for the answer of the host.
            //
            // The answer is already there: the host sent it before it told
            // the guest about it, and the thread of the network already
            // took it in. The guest must not charge it as stale: it knows
            // it sent that sequence.
            InputAccepted accepted{};
            const bool waiting = session.GetLastAcceptedInput(&accepted);
            bool got = waiting;
            for (int i = 0; i < 200 && !got; ++i) {
                network.Update(0.02f);
                session.Update(0.02f);
                got = session.GetLastAcceptedInput(&accepted);
                if (!got) usleep(10000);
            }
            // The fields come in a fixed order, so the host can read them:
            // the sequence the host accepted, the frame it accepted it in,
            // how many answers the guest counted as stale, and whether the
            // answer was already in hand when the guest was asked.
            WriteLine(report_fd, got ? "accepted " + std::to_string(accepted.state.accepted_input_seq) +
                                      " " + std::to_string(accepted.state.host_frame) +
                                      " " + std::to_string(session.GetStaleCount()) +
                                      " " + std::to_string(waiting ? 1 : 0)
                                    : "accepted timeout");
        } else if (command.compare(0, 5, "pose ") == 0) {
            // The pose the host confirmed, the way the world layer reads
            // it. The host says which number it waits for, so the guest
            // does not answer with the pose of the round before.
            const uint32_t wanted = static_cast<uint32_t>(std::stoul(command.substr(5)));
            PlayerPose pose{};
            bool got = session.GetLastPlayerPose(0, &pose) && pose.state.pose_seq >= wanted;
            for (int i = 0; i < 200 && !got; ++i) {
                network.Update(0.02f);
                session.Update(0.02f);
                usleep(10000);
                got = session.GetLastPlayerPose(0, &pose) && pose.state.pose_seq >= wanted;
            }
            WriteLine(report_fd, got ? "pose " + PoseText(pose) : "pose none");
        } else if (command.compare(0, 8, "pose-of ") == 0) {
            // The pose of one player. The host publishes the pose of
            // itself and the pose of the guest, and the body of the
            // partner follows the one that is about the partner, so the
            // guest has to be able to ask for one and not for the other.
            const uint32_t player = static_cast<uint32_t>(std::stoul(command.substr(8)));
            PlayerPose pose{};
            const bool got = session.GetLastPlayerPose(static_cast<uint8_t>(player), &pose);
            WriteLine(report_fd, got ? "pose " + PoseText(pose) : "pose none");
        } else if (command == "no-pose") {
            // Before the host publishes anything, the guest has no pose:
            // the getter says so instead of handing out an empty one.
            PlayerPose pose{};
            WriteLine(report_fd, session.GetLastPlayerPose(0, &pose) ? "pose some" : "pose none");
        } else if (command == "stale-poses") {
            // The poses the guest has to refuse: one of another round, one
            // of another room, one that repeats the number of the last one
            // and one that goes back. The pose the guest has must survive
            // all of them.
            const uint32_t stale_before = session.GetStaleCount();
            PlayerPose last{};
            const bool have_last = session.GetLastPlayerPose(0, &last);
            unsigned fed = 0;
            if (have_last) {
                // The first two carry a number that is newer than the one
                // the guest has: only the round and the room can refuse
                // them. The last two carry the number of the round, and
                // only the number can refuse them.
                PlayerPose other_round = last;
                other_round.state.start_epoch = last.state.start_epoch + 1;
                other_round.state.pose_seq = last.state.pose_seq + 1;
                if (FeedPose(session, other_round)) ++fed;
                PlayerPose other_room = last;
                other_room.state.session_id = last.state.session_id + 1;
                other_room.state.pose_seq = last.state.pose_seq + 1;
                if (FeedPose(session, other_room)) ++fed;
                PlayerPose repeated = last;
                if (FeedPose(session, repeated)) ++fed;
                if (last.state.pose_seq > 1) {
                    PlayerPose backwards = last;
                    backwards.state.pose_seq = last.state.pose_seq - 1;
                    if (FeedPose(session, backwards)) ++fed;
                }
            }
            PlayerPose after{};
            const bool still_have = session.GetLastPlayerPose(0, &after);
            WriteLine(report_fd, "stale-poses " + std::to_string(session.GetStaleCount() - stale_before) +
                                  " " + std::to_string(fed) + " " + std::to_string(still_have ? 1 : 0) +
                                  " " + (still_have ? PoseText(after) : std::string("-")));
        } else if (command == "guest-pose") {
            // The guest does not publish the pose: the host owns it. The
            // pose the guest would publish does not go out, and the host
            // does not take one.
            PlayerPose pose{};
            pose.state.session_id = session.GetRoom().state.session_id;
            pose.state.start_epoch = session.GetStartEpoch();
            pose.state.pose_seq = 99;
            pose.state.host_frame = 1234;
            pose.state.position[0] = 55.0f;
            pose.state.yaw = 1.0f;
            pose.state.speed = 2.0f;
            const bool published = session.PublishPlayerPose(pose);
            const bool raw_sent = SendPosePacket(network, pose);
            WriteLine(report_fd, std::string(published ? "published" : "refused") + " " +
                                  std::to_string(raw_sent ? 1 : 0));
        } else if (command == "quit") {
            break;
        }
    }
    return 0;
}

int RunHost(uint16_t port, pid_t child, int control_fd, int report_fd, int scenario) {
    NetworkManager& network = NetworkManager::Get();
    CoopSession session(network);
    if (scenario == 10) session.SetGameMode(GameMode::PvpArena);
    session.SetEnabled(true);
    session.SetTimeouts(2.0f, 8.0f);

    uint32_t rounds = 0;
    session.SetRoundHandler([&](uint32_t epoch, bool started) {
        if (started) {
            rounds++;
            WriteLine(report_fd, "round " + std::to_string(epoch));
        }
    });

    CHECK(network.StartHost(port));

    Waiter waiter(report_fd, network, session);
    std::string line;

    // The guest has to be in the room before the mission is named.
    CHECK(waiter.Line(line, 10000));
    CHECK(line == "connected");

    if (scenario == 10) {
        WriteLine(control_fd, "hold");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "holding");
        session.HostStartMission(0);
        session.SetLoaded(true);
        CHECK(session.GetPhase() == Phase::Loading);
        Ready ready{};
        ready.state.start_epoch = session.GetStartEpoch();
        ready.state.ready = ready.state.loaded = 1;
        uint8_t bytes[sizeof(ReadyState)]{};
        size_t size = EncodeReady(ready, bytes, sizeof bytes);
        session.OnCoopReady(1, bytes, size); // legacy guest: no PvP support
        CHECK(session.GetPhase() == Phase::Loading);
        ready.state.reserved = uint16_t(GameMode::PvpArena) << kReadyModeShift;
        size = EncodeReady(ready, bytes, sizeof bytes);
        session.OnCoopReady(1, bytes, size); // old arena revision: no match lifecycle
        CHECK(session.GetPhase() == Phase::Loading);
        ready.state.reserved = 0x81 << kReadyModeShift;
        size = EncodeReady(ready, bytes, sizeof bytes);
        session.OnCoopReady(1, bytes, size); // old match build used an asymmetric hit rig
        CHECK(session.GetPhase() == Phase::Loading);
        ready.state.reserved = 0x82 << kReadyModeShift;
        size = EncodeReady(ready, bytes, sizeof bytes);
        session.OnCoopReady(1, bytes, size); // previous build has no native torso calibration
        CHECK(session.GetPhase() == Phase::Loading);
        ready.state.reserved = 0x8B << kReadyModeShift;
        size = EncodeReady(ready, bytes, sizeof bytes);
        session.OnCoopReady(1, bytes, size); // previous build uses a different shot weapon ID convention
        CHECK(session.GetPhase() == Phase::Loading);
        ready.state.reserved = ReadyModeTag(GameMode::PvpArena) << kReadyModeShift;
        size = EncodeReady(ready, bytes, sizeof bytes);
        session.OnCoopReady(1, bytes, size);
        CHECK(session.GetPhase() == Phase::InMission);
        CHECK(rounds == 1);
        WriteLine(control_fd, "quit");
        return 0;
    }

    if (scenario == 1) {
        // A peer that goes quiet in the lobby is dropped.
        WriteLine(control_fd, "hold");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "holding");
        for (int i = 0; i < 400; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        CHECK(network.GetPlayers().size() == 1);
        WriteLine(control_fd, "quit");
        return 0;
    }

    if (scenario == 3) {
        session.HostStartMission(0);
        session.SetLoaded(true);
        WriteLine(control_fd, "loaded");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "loaded");
        for (int i = 0; i < 100 && rounds == 0; ++i) {
            session.Update(0.02f);
            network.Update(0.02f);
            usleep(10000);
        }
        CHECK(rounds == 1);
        CHECK(session.GetPhase() == Phase::InMission);

        WriteLine(control_fd, "invalid-input");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "invalid input sent");
        for (int i = 0; i < 10; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            CHECK(session.TakeRemoteInputs().empty());
            usleep(10000);
        }

        WriteLine(control_fd, "input");
        CHECK(waiter.Line(line, 10000));
        const std::string sent_prefix = "input sent ";
        CHECK(line.compare(0, sent_prefix.size(), sent_prefix) == 0);
        const uint32_t host_room_session_id = static_cast<uint32_t>(std::stoul(line.substr(sent_prefix.size())));

        // Let the queue collect both distinct samples before draining. The
        // mailbox returns the newest held/move state, preserves the press edge,
        // and carries the look delta once despite the repeated seq=1 packet.
        for (int i = 0; i < 40; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        const std::vector<PlayerInput> received = session.TakeRemoteInputs();
        CHECK(received.size() == 1);
        CHECK(received[0].state.session_id == host_room_session_id);
        CHECK(received[0].state.start_epoch == session.GetStartEpoch());
        CHECK(received[0].state.input_seq == 2);
        CHECK(received[0].state.client_tick == 124);
        CHECK(received[0].state.move_x == -700);
        CHECK(received[0].state.move_y == -2300);
        CHECK(received[0].state.look_x == 3500);
        CHECK(received[0].state.look_y == -4600);
        CHECK(received[0].state.held_buttons == (kInputFire | kInputAim));
        CHECK(received[0].state.pressed_buttons == kInputUse);
        CHECK(session.ConfirmRemoteInput(1, received[0], 777));
        CHECK(!session.ConfirmRemoteInput(1, received[0], 778));
        for (int i = 0; i < 20; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        WriteLine(control_fd, "accepted");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "accepted 2 777");
        for (int i = 0; i < 10; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            CHECK(session.TakeRemoteInputs().empty());
            usleep(10000);
        }

        WriteLine(control_fd, "quit");
        return 0;
    }

    if (scenario == 2) {
        // Two threads publish at the same time.
        //
        // The events come from two threads: the damage of an actor is
        // published from the engine's thread, inside the damage routine, and
        // the events of the level script are published from the thread that
        // draws. The number of the sequence and the list of what was not
        // acknowledged are shared, so they are under a lock.
        //
        // Without the lock the two threads lose updates: the count of the
        // events that went out is smaller than what was published, and two
        // events can carry the same number of the sequence. The guest drops
        // the second one, and the event never arrives.
        //
        // The events belong to a round: the ones published outside one do
        // not go out, so the round has to begin first.
        session.HostStartMission(0);
        session.SetLoaded(true);
        WriteLine(control_fd, "loaded");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "loaded");
        for (int i = 0; i < 100 && rounds == 0; ++i) {
            session.Update(0.02f);
            network.Update(0.02f);
            usleep(10000);
        }
        CHECK(rounds == 1);
        CHECK(session.GetPhase() == Phase::InMission);

        constexpr int kPerThread = 500;
        std::atomic<int> ready{0};
        std::atomic<bool> go{false};
        auto publish = [&](int count) {
            ready++;
            while (!go.load()) std::this_thread::yield();
            for (int i = 0; i < count; ++i) {
                Event event = MakeEvent(session.GetStartEpoch(), 0);
                event.state.event_type = static_cast<uint8_t>(EventType::ActorDamaged);
                session.PublishEvent(event);
            }
        };
        std::thread first(publish, kPerThread);
        std::thread second(publish, kPerThread);
        while (ready.load() < 2) std::this_thread::yield();
        go.store(true);
        first.join();
        second.join();

        // Nothing was lost.
        CHECK(session.GetSentEventCount() == static_cast<uint32_t>(kPerThread * 2));

        // The guest applied every one of them: two events with the same
        // number of the sequence would leave one of them out.
        uint32_t applied = 0;
        for (int attempt = 0; attempt < 40 && applied < static_cast<uint32_t>(kPerThread * 2); ++attempt) {
            for (int i = 0; i < 20; ++i) {
                network.Update(0.02f);
                session.Update(0.02f);
                usleep(10000);
            }
            WriteLine(control_fd, "applied");
            CHECK(waiter.Line(line, 10000));
            applied = static_cast<uint32_t>(std::stoul(line.substr(std::string("applied ").size())));
        }
        CHECK(applied == static_cast<uint32_t>(kPerThread * 2));

        WriteLine(control_fd, "quit");
        return 0;
    }

    if (scenario == 4) {
        // The two channels in one session: the intent the guest plays with
        // and the request the guest asks the host with.
        //
        // They are two different packets with two different numbers, and
        // they travel in the same session. Neither of them may eat the
        // other, delay it or change it: the guest plays with the intent
        // while it asks the host for things, and the host does both in the
        // same tick.
        session.HostStartMission(0);
        session.SetLoaded(true);
        WriteLine(control_fd, "loaded");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "loaded");
        for (int i = 0; i < 100 && rounds == 0; ++i) {
            session.Update(0.02f);
            network.Update(0.02f);
            usleep(10000);
        }
        CHECK(rounds == 1);
        CHECK(session.GetPhase() == Phase::InMission);

        unsigned commands = 0;
        uint32_t command_seq = 0;
        session.SetCommandHandler([&](const Event& request) {
            ++commands;
            command_seq = request.state.event_seq;
            CHECK(request.state.event_type == uint8_t(EventType::HitIntent));
            CHECK(request.state.value == 12.5f);
            return true;
        });

        // The guest sends the intent and the request without waiting for
        // each other.
        WriteLine(control_fd, "input-and-command");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "both sent");

        // Both arrived: the request was dispatched and the intent waits in
        // the mailbox of the host. The two channels did not wait for each
        // other.
        for (int i = 0; i < 40; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        CHECK(commands == 1);
        CHECK(command_seq == 1);

        // The mailbox coalesces the samples into one command: the newest
        // movement and the held buttons, the OR of the pressed edges and
        // the summed look delta.
        const std::vector<PlayerInput> received = session.TakeRemoteInputs();
        CHECK(received.size() == 1);
        CHECK(received[0].state.input_seq == 2);
        CHECK(received[0].state.client_tick == 501);
        CHECK(received[0].state.move_x == -400);
        CHECK(received[0].state.move_y == 500);
        CHECK(received[0].state.look_x == 1000);
        CHECK(received[0].state.look_y == -100);
        CHECK(received[0].state.held_buttons == (kInputFire | kInputAim));
        CHECK(received[0].state.pressed_buttons == (kInputUse | kInputCrouch));

        // The host says it drained the intent. The acknowledgement says
        // nothing about a pawn moving.
        CHECK(session.ConfirmRemoteInput(1, received[0], 4242));
        for (int i = 0; i < 20; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        WriteLine(control_fd, "accepted");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "accepted 2 4242");

        // The receipt of the request reaches the guest too: the two
        // channels answered each other in the same session.
        for (int attempt = 0; attempt < 20; ++attempt) {
            WriteLine(control_fd, "pending");
            CHECK(waiter.Line(line, 10000));
            if (line == "pending 0") break;
        }
        CHECK(line == "pending 0");

        // The network repeats the request. The same event_seq arrives twice
        // and the host dispatches it once: the receipt is reliable, the
        // request is not.
        Event replay = MakeEvent(session.GetStartEpoch(), 1);
        replay.state.event_type = uint8_t(EventType::HitIntent);
        replay.state.value = 12.5f;
        const auto replay_bytes = EncodeEvent(replay);
        session.OnCoopCommand(1, replay_bytes.data(), replay_bytes.size());
        session.Update(0.1f);
        CHECK(commands == 1);
        // The repeat did not touch the other channel either.
        CHECK(session.TakeRemoteInputs().empty());
        WriteLine(control_fd, "pending");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "pending 0");
        WriteLine(control_fd, "accepted");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "accepted 2 4242");

        // The acknowledgement is bound to the session and to the round, and
        // it only moves forward. A repeated or a forged one is stale, and
        // it must not move the last accepted input: the guest would then
        // believe that the host took a sample that it did not take.
        WriteLine(control_fd, "stale-acks");
        CHECK(waiter.Line(line, 10000));
        // "stale <rejected> <fed> <seq> <frame>"
        CHECK(line.compare(0, 6, "stale ") == 0);
        {
            std::istringstream parts(line.substr(6));
            unsigned rejected = 0;
            unsigned fed = 0;
            unsigned seq = 0;
            unsigned frame = 0;
            parts >> rejected >> fed >> seq >> frame;
            CHECK(parts.fail() == false);
            CHECK(fed == 4);
            CHECK(rejected == fed);
            CHECK(seq == 2);
            CHECK(frame == 4242);
        }
        // The guest still holds the acknowledgement of the round it is in.
        WriteLine(control_fd, "last-accepted");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "accepted 2 4242 " + std::to_string(session.GetStartEpoch()));

        WriteLine(control_fd, "quit");
        return 0;
    }

    if (scenario == 5) {
        // The mailbox of the host is bounded: a game tick that falls behind
        // cannot grow it forever.
        //
        // The sample that falls out is not lost: its pressed edge and its
        // look delta are carried to the next one, so a click that happens
        // while the tick is late still reaches the world.
        session.HostStartMission(0);
        session.SetLoaded(true);
        WriteLine(control_fd, "loaded");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "loaded");
        for (int i = 0; i < 100 && rounds == 0; ++i) {
            session.Update(0.02f);
            network.Update(0.02f);
            usleep(10000);
        }
        CHECK(rounds == 1);
        CHECK(session.GetPhase() == Phase::InMission);

        // The session id of the host is the one the room named, and the
        // guest learned it there.
        WriteLine(control_fd, "session");
        CHECK(waiter.Line(line, 10000));
        const std::string session_prefix = "session ";
        CHECK(line.compare(0, session_prefix.size(), session_prefix) == 0);
        const uint32_t session_id = static_cast<uint32_t>(std::stoul(line.substr(session_prefix.size())));
        const uint32_t epoch = session.GetStartEpoch();

        // More samples than the mailbox holds. They are fed the way the
        // transport feeds them, so what is measured is the bound of the
        // session and not the one of the network.
        constexpr uint32_t kSamples = 70;
        for (uint32_t seq = 1; seq <= kSamples; ++seq) {
            PlayerInput input{};
            input.state.session_id = session_id;
            input.state.start_epoch = epoch;
            input.state.input_seq = seq;
            input.state.client_tick = 1000 + seq;
            input.state.move_x = static_cast<int16_t>(seq);
            input.state.look_x = 1000;
            input.state.look_y = -1000;
            input.state.held_buttons = kInputFire;
            // The oldest sample has an edge of its own: if it falls out
            // without being merged, that edge is lost.
            input.state.pressed_buttons = (seq == 1) ? kInputFire : ((seq % 2) ? kInputUse : kInputCrouch);
            const auto bytes = EncodeInput(input);
            CHECK(!bytes.empty());
            session.OnCoopInput(1, bytes.data(), bytes.size());
        }

        const std::vector<PlayerInput> received = session.TakeRemoteInputs();
        CHECK(received.size() == 1);
        // The newest sample decides the movement and the held buttons.
        CHECK(received[0].state.input_seq == kSamples);
        CHECK(received[0].state.client_tick == 1000 + kSamples);
        CHECK(received[0].state.move_x == static_cast<int16_t>(kSamples));
        CHECK(received[0].state.held_buttons == kInputFire);
        // The pressed edges of every sample are there, the dropped one
        // included.
        CHECK((received[0].state.pressed_buttons & kInputFire) != 0);
        CHECK((received[0].state.pressed_buttons & kInputUse) != 0);
        CHECK((received[0].state.pressed_buttons & kInputCrouch) != 0);
        // The look deltas are summed and clamped to the limits of the axis.
        CHECK(received[0].state.look_x == kInputAxisMax);
        CHECK(received[0].state.look_y == kInputAxisMin);
        // The drain takes everything: the mailbox is empty again.
        CHECK(session.TakeRemoteInputs().empty());

        WriteLine(control_fd, "quit");
        return 0;
    }

    if (scenario == 6) {
        // The number of the round owns the sequence of the input.
        //
        // A new round starts the sequence over, and an input of the round
        // that is over is not the input of this one, whatever number it
        // carries: a sample of the round before belongs to a world that is
        // over.
        session.HostStartMission(0);
        session.SetLoaded(true);
        WriteLine(control_fd, "loaded");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "loaded");
        for (int i = 0; i < 100 && rounds == 0; ++i) {
            session.Update(0.02f);
            network.Update(0.02f);
            usleep(10000);
        }
        CHECK(rounds == 1);
        CHECK(session.GetPhase() == Phase::InMission);
        const uint32_t first_epoch = session.GetStartEpoch();
        CHECK(first_epoch == 1);

        // The guest plays in the first round.
        WriteLine(control_fd, "epoch-input");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "input sent " + std::to_string(first_epoch) + " 1");
        for (int i = 0; i < 20; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        const std::vector<PlayerInput> first = session.TakeRemoteInputs();
        CHECK(first.size() == 1);
        CHECK(first[0].state.input_seq == 1);
        CHECK(first[0].state.start_epoch == first_epoch);
        CHECK(session.ConfirmRemoteInput(1, first[0], 111));
        for (int i = 0; i < 20; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        WriteLine(control_fd, "last-accepted");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "accepted 1 111 " + std::to_string(first_epoch));

        // A new round begins. The host names the mission again and loads
        // it: the epoch moves and the sequence of the input starts over.
        session.HostStartMission(0);
        session.SetLoaded(true);
        for (int i = 0; i < 100 && session.GetStartEpoch() == first_epoch; ++i) {
            session.Update(0.02f);
            network.Update(0.02f);
            usleep(10000);
        }
        CHECK(session.GetStartEpoch() == first_epoch + 1);
        const uint32_t second_epoch = session.GetStartEpoch();

        // The guest learns the new round. The room travels after the
        // command, so the host asks again until the guest sees the round.
        for (int attempt = 0; attempt < 20; ++attempt) {
            WriteLine(control_fd, "epoch");
            CHECK(waiter.Line(line, 10000));
            if (line == "epoch " + std::to_string(second_epoch)) break;
        }
        CHECK(line == "epoch " + std::to_string(second_epoch));

        // The acknowledgement of the round that is over is gone: it says
        // nothing about the input of this round.
        WriteLine(control_fd, "last-accepted");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "accepted none");

        // An input of the round that is over is dropped by the host.
        WriteLine(control_fd, "old-epoch-input");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "old input sent " + std::to_string(first_epoch));
        for (int i = 0; i < 40; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        // The mailbox of the round is empty: the sample of the old round
        // never entered it, and its number 99 did not become the number
        // the host waits for.
        CHECK(session.TakeRemoteInputs().empty());

        // The sequence starts over: the number 1 is the first input again,
        // because the number of the round is what the sequence belongs to.
        WriteLine(control_fd, "epoch-input");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "input sent " + std::to_string(second_epoch) + " 1");
        for (int i = 0; i < 40; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        const std::vector<PlayerInput> second = session.TakeRemoteInputs();
        CHECK(second.size() == 1);
        CHECK(second[0].state.input_seq == 1);
        CHECK(second[0].state.start_epoch == second_epoch);
        // The look delta of the sample of the old round is not in here: it
        // was dropped with the rest of it.
        CHECK(second[0].state.look_x == 0);
        CHECK(second[0].state.look_y == 0);
        CHECK(session.ConfirmRemoteInput(1, second[0], 222));
        for (int i = 0; i < 20; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        WriteLine(control_fd, "last-accepted");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "accepted 1 222 " + std::to_string(second_epoch));

        // An acknowledgement of the round that is over is stale, and it
        // does not move the last accepted input of this round.
        WriteLine(control_fd, "stale-acks");
        CHECK(waiter.Line(line, 10000));
        CHECK(line.compare(0, 6, "stale ") == 0);
        {
            std::istringstream parts(line.substr(6));
            unsigned rejected = 0;
            unsigned fed = 0;
            unsigned seq = 0;
            unsigned frame = 0;
            parts >> rejected >> fed >> seq >> frame;
            CHECK(parts.fail() == false);
            CHECK(fed == 4);
            CHECK(rejected == fed);
            CHECK(seq == 1);
            CHECK(frame == 222);
        }
        WriteLine(control_fd, "last-accepted");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "accepted 1 222 " + std::to_string(second_epoch));

        WriteLine(control_fd, "quit");
        return 0;
    }

    if (scenario == 7) {
        // The host counts the samples it refuses.
        //
        // A sample of another round or of another room is stale: it belongs
        // to a world that is not this one. A sample that repeats a
        // sequence the host already has is not stale: it is the same round
        // and the same sequence. It is dropped all the same, and it is
        // counted too. A guest that keeps sending samples the host refuses
        // is otherwise invisible: the mailbox stays empty and the round
        // looks normal.
        session.HostStartMission(0);
        session.SetLoaded(true);
        WriteLine(control_fd, "loaded");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "loaded");
        for (int i = 0; i < 100 && rounds == 0; ++i) {
            session.Update(0.02f);
            network.Update(0.02f);
            usleep(10000);
        }
        CHECK(rounds == 1);
        CHECK(session.GetPhase() == Phase::InMission);

        // The pair settles before the counts are read: a ready of the guest
        // that carries the round that is over is stale for the host, and
        // one of them can be on the way while the round begins. What is
        // measured after that is the samples and nothing else.
        for (int i = 0; i < 60; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        const uint32_t dropped_before = session.GetDroppedInputCount();
        const uint32_t stale_before = session.GetStaleCount();

        // The guest sends the samples the host has to refuse.
        WriteLine(control_fd, "refused-inputs");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "refused inputs sent");
        for (int i = 0; i < 40; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }

        // Four refusals: the sample of another round, the sample of another
        // room, the sample that repeats a sequence the host already has and
        // the sample that goes back.
        CHECK(session.GetDroppedInputCount() == dropped_before + 4);
        // Two of them are stale: the one of another round and the one of
        // another room. The repeated one is not: it is the same round.
        CHECK(session.GetStaleCount() == stale_before + 2);

        // The refused samples did not enter the mailbox: only the good one
        // is there.
        const std::vector<PlayerInput> received = session.TakeRemoteInputs();
        CHECK(received.size() == 1);
        CHECK(received[0].state.input_seq == 3);
        CHECK(received[0].state.start_epoch == session.GetStartEpoch());

        WriteLine(control_fd, "quit");
        return 0;
    }

    if (scenario == 8) {
        // The guest must accept the answer of the host for the sample it
        // just sent.
        //
        // The guest records the sequence it sent BEFORE the datagram
        // leaves: the answer comes back on the thread of the network, and
        // it is refused when the guest does not know yet that it sent that
        // sequence. A legitimate answer must never be charged as stale.
        session.HostStartMission(0);
        session.SetLoaded(true);
        WriteLine(control_fd, "loaded");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "loaded");
        for (int i = 0; i < 100 && rounds == 0; ++i) {
            session.Update(0.02f);
            network.Update(0.02f);
            usleep(10000);
        }
        CHECK(rounds == 1);
        CHECK(session.GetPhase() == Phase::InMission);

        // The guest sends one sample.
        WriteLine(control_fd, "send-input");
        CHECK(waiter.Line(line, 10000));
        const std::string sent_prefix = "input sent ";
        CHECK(line.compare(0, sent_prefix.size(), sent_prefix) == 0);
        uint32_t stale_before = 0;
        {
            std::istringstream parts(line.substr(sent_prefix.size()));
            unsigned seq = 0;
            unsigned stale = 0;
            parts >> seq >> stale;
            CHECK(parts.fail() == false);
            CHECK(seq == 1);
            stale_before = stale;
        }

        // The host drains the sample and answers. The answer leaves the
        // host before the host asks the guest about it, so the answer is
        // already waiting when the guest asks for it.
        for (int i = 0; i < 40; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        const std::vector<PlayerInput> received = session.TakeRemoteInputs();
        CHECK(received.size() == 1);
        CHECK(received[0].state.input_seq == 1);
        CHECK(session.ConfirmRemoteInput(1, received[0], 909));
        for (int i = 0; i < 20; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }

        // The guest asks: the answer is there, and it was not charged as
        // stale. The guest knows it sent that sequence.
        //
        // What this proves: the answer of the host for a sample the guest
        // sent is accepted, and it is not charged as stale. That is the
        // outcome of the guest recording the sequence it sent before the
        // datagram leaves - an answer that arrived in between used to be
        // charged as stale and thrown away.
        //
        // What it does not prove: the order itself. The harness sends and
        // receives on the same thread, so the window of the race cannot be
        // opened here. And the answer is not always in hand when the guest
        // is asked: the room of the new round can arrive in between and
        // wipe the answer of the old round, which is what a new round is
        // for.
        WriteLine(control_fd, "ask-accepted");
        CHECK(waiter.Line(line, 10000));
        {
            const std::string accepted_prefix = "accepted ";
            CHECK(line.compare(0, accepted_prefix.size(), accepted_prefix) == 0);
            std::istringstream parts(line.substr(accepted_prefix.size()));
            unsigned seq = 0;
            unsigned frame = 0;
            unsigned stale = 0;
            unsigned waiting = 0;
            parts >> seq >> frame >> stale >> waiting;
            CHECK(parts.fail() == false);
            CHECK(seq == 1);
            CHECK(frame == 909);
            CHECK(stale == stale_before);
        }

        // A burst: the guest keeps sending while the answers come back.
        // None of them may be charged as stale, and the last one is the
        // newest sample.
        WriteLine(control_fd, "send-burst");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "burst sent " + std::to_string(stale_before));
        for (int i = 0; i < 60; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        const std::vector<PlayerInput> burst = session.TakeRemoteInputs();
        CHECK(burst.size() == 1);
        CHECK(burst[0].state.input_seq == 81);
        CHECK(session.ConfirmRemoteInput(1, burst[0], 910));
        for (int i = 0; i < 20; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        WriteLine(control_fd, "ask-accepted");
        CHECK(waiter.Line(line, 10000));
        {
            const std::string accepted_prefix = "accepted ";
            CHECK(line.compare(0, accepted_prefix.size(), accepted_prefix) == 0);
            std::istringstream parts(line.substr(accepted_prefix.size()));
            unsigned seq = 0;
            unsigned frame = 0;
            unsigned stale = 0;
            unsigned waiting = 0;
            parts >> seq >> frame >> stale >> waiting;
            CHECK(parts.fail() == false);
            CHECK(seq == 81);
            CHECK(frame == 910);
            CHECK(stale == stale_before);
            CHECK(waiting == 1);
        }
        // The host refused nothing: every sample of the burst was a new
        // one.
        CHECK(session.GetDroppedInputCount() == 0);

        WriteLine(control_fd, "quit");
        return 0;
    }

    if (scenario == 9) {
        // The host owns the pose of the partner.
        //
        // The guest says what it wants to do and the host says where that
        // became. The pose travels from the host to the guest, the guest
        // takes it and the body of the partner follows it.
        //
        // A pose of another round, of another room or that is not newer
        // than the one the guest has is refused and counted, and the pose
        // the guest has survives them. A pose the guest publishes does not
        // go out: the host is the one that owns it.
        session.HostStartMission(0);
        session.SetLoaded(true);
        WriteLine(control_fd, "loaded");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "loaded");
        for (int i = 0; i < 100 && rounds == 0; ++i) {
            session.Update(0.02f);
            network.Update(0.02f);
            usleep(10000);
        }
        CHECK(rounds == 1);
        CHECK(session.GetPhase() == Phase::InMission);
        const uint32_t epoch = session.GetStartEpoch();

        // The guest learns the round from the room. The pose belongs to
        // the round, so the guest can only take one after it knows which
        // round it is in.
        for (int attempt = 0; attempt < 20; ++attempt) {
            WriteLine(control_fd, "epoch");
            CHECK(waiter.Line(line, 10000));
            if (line == "epoch " + std::to_string(epoch)) break;
        }
        CHECK(line == "epoch " + std::to_string(epoch));

        // The room the host named. The pose carries the same one: the
        // session filled it, the world layer did not have to know it.
        WriteLine(control_fd, "session");
        CHECK(waiter.Line(line, 10000));
        const std::string session_prefix = "session ";
        CHECK(line.compare(0, session_prefix.size(), session_prefix) == 0);
        uint32_t session_id = 0;
        uint32_t guest_epoch = 0;
        {
            std::istringstream parts(line.substr(session_prefix.size()));
            parts >> session_id >> guest_epoch;
            CHECK(parts.fail() == false);
            CHECK(guest_epoch == epoch);
        }

        // The first pose: every field arrives as it left.
        //
        // Before it, the guest has no pose at all: the getter says so
        // instead of handing out an empty one.
        WriteLine(control_fd, "no-pose");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "pose none");

        PlayerPose published{};
        published.state.host_frame = 4242;
        published.state.position[0] = 12.5f;
        published.state.position[1] = -7.25f;
        published.state.position[2] = 3.125f;
        published.state.yaw = 0.75f;
        published.state.pitch = -0.5f;
        published.state.speed = 4.5f;
        published.state.flags = 0x5;
        // The pose is queued and goes out in the next Flush (the thread
        // that publishes it is the engine's, and it does not send).
        CHECK(session.PublishPlayerPose(published));
        CHECK(session.GetSentPoseCount() == 0);
        session.Flush();
        CHECK(session.GetSentPoseCount() == 1);

        // The pose of the guest: the host publishes the pose of itself and
        // the pose of the guest, and the two do not mix.
        PlayerPose of_guest{};
        of_guest.state.player_id = 1;
        of_guest.state.pose_seq = 7;
        of_guest.state.host_frame = 4343;
        of_guest.state.position[0] = 1.5f;
        of_guest.state.position[1] = -2.5f;
        of_guest.state.position[2] = 3.5f;
        of_guest.state.yaw = 11.0f;
        CHECK(session.PublishPlayerPose(of_guest));

        const std::string pose_prefix = "pose ";
        WriteLine(control_fd, "pose 1");
        CHECK(waiter.Line(line, 10000));
        CHECK(line.compare(0, pose_prefix.size(), pose_prefix) == 0);
        {
            std::istringstream parts(line.substr(pose_prefix.size()));
            uint32_t seq = 0;
            uint32_t frame = 0;
            float x = 0.0f, y = 0.0f, z = 0.0f, yaw = 0.0f, pitch = 0.0f, speed = 0.0f;
            uint32_t flags = 0;
            uint32_t pose_session = 0;
            uint32_t pose_epoch = 0;
            parts >> seq >> frame >> x >> y >> z >> yaw >> pitch >> speed >> flags >> pose_session >>
                pose_epoch;
            CHECK(parts.fail() == false);
            CHECK(seq == 1);
            CHECK(frame == 4242);
            CHECK(x == 12.5f);
            CHECK(y == -7.25f);
            CHECK(z == 3.125f);
            CHECK(yaw == 0.75f);
            CHECK(pitch == -0.5f);
            CHECK(speed == 4.5f);
            CHECK(flags == 0x5);
            CHECK(pose_session == session_id);
            CHECK(pose_epoch == epoch);
        }

        // The two players do not mix: the pose of the guest is under the
        // guest, and the pose of the host is still the one of the host.
        WriteLine(control_fd, "pose-of 1");
        CHECK(waiter.Line(line, 10000));
        CHECK(line.compare(0, pose_prefix.size(), pose_prefix) == 0);
        {
            std::istringstream parts(line.substr(pose_prefix.size()));
            uint32_t seq = 0;
            uint32_t frame = 0;
            float x = 0.0f, y = 0.0f, z = 0.0f, yaw = 0.0f, pitch = 0.0f, speed = 0.0f;
            uint32_t flags = 0;
            uint32_t pose_session = 0;
            uint32_t pose_epoch = 0;
            parts >> seq >> frame >> x >> y >> z >> yaw >> pitch >> speed >> flags >> pose_session >>
                pose_epoch;
            CHECK(parts.fail() == false);
            // the number of the pose is the session's own, not the one the
            // world layer wrote: the two poses of the host are numbered in
            // the order they went out
            CHECK(seq == 2);
            CHECK(frame == 4343);
            CHECK(x == 1.5f);
            CHECK(y == -2.5f);
            CHECK(z == 3.5f);
            CHECK(yaw == 11.0f);
        }
        WriteLine(control_fd, "pose-of 0");
        CHECK(waiter.Line(line, 10000));
        CHECK(line.compare(0, pose_prefix.size(), pose_prefix) == 0);
        {
            std::istringstream parts(line.substr(pose_prefix.size()));
            uint32_t seq = 0;
            uint32_t frame = 0;
            float x = 0.0f, y = 0.0f, z = 0.0f;
            parts >> seq >> frame >> x >> y >> z;
            CHECK(parts.fail() == false);
            // the pose of the host is the first one, not the one of the guest
            CHECK(seq == 1);
            CHECK(frame == 4242);
            CHECK(x == 12.5f);
        }

        // The second pose: the newest one wins, and the old one is not
        // kept.
        PlayerPose second = published;
        second.state.host_frame = 4243;
        second.state.position[0] = 20.0f;
        second.state.position[1] = -1.5f;
        second.state.speed = 5.5f;
        second.state.flags = 0x1;
        CHECK(session.PublishPlayerPose(second));
        session.Flush();
        CHECK(session.GetSentPoseCount() == 3);

        WriteLine(control_fd, "pose 2");
        CHECK(waiter.Line(line, 10000));
        CHECK(line.compare(0, pose_prefix.size(), pose_prefix) == 0);
        {
            std::istringstream parts(line.substr(pose_prefix.size()));
            uint32_t seq = 0;
            uint32_t frame = 0;
            float x = 0.0f, y = 0.0f, z = 0.0f, yaw = 0.0f, pitch = 0.0f, speed = 0.0f;
            uint32_t flags = 0;
            uint32_t pose_session = 0;
            uint32_t pose_epoch = 0;
            parts >> seq >> frame >> x >> y >> z >> yaw >> pitch >> speed >> flags >> pose_session >>
                pose_epoch;
            CHECK(parts.fail() == false);
            // the number of the pose is the session's own, and the pose of
            // the guest went out in between: this is the third pose
            CHECK(seq == 3);
            CHECK(frame == 4243);
            CHECK(x == 20.0f);
            CHECK(y == -1.5f);
            CHECK(z == 3.125f);
            CHECK(yaw == 0.75f);
            CHECK(pitch == -0.5f);
            CHECK(speed == 5.5f);
            CHECK(flags == 0x1);
            CHECK(pose_session == session_id);
            CHECK(pose_epoch == epoch);
        }

        // The poses the guest has to refuse: one of another round, one of
        // another room, one that repeats the number of the last one and
        // one that goes back. They are counted, and the pose the guest
        // has survives them.
        WriteLine(control_fd, "stale-poses");
        CHECK(waiter.Line(line, 10000));
        const std::string stale_prefix = "stale-poses ";
        CHECK(line.compare(0, stale_prefix.size(), stale_prefix) == 0);
        {
            std::istringstream parts(line.substr(stale_prefix.size()));
            unsigned rejected = 0;
            unsigned fed = 0;
            unsigned have = 0;
            parts >> rejected >> fed >> have;
            CHECK(parts.fail() == false);
            CHECK(fed == 4);
            CHECK(rejected == fed);
            CHECK(have == 1);
            uint32_t seq = 0;
            uint32_t frame = 0;
            float x = 0.0f, y = 0.0f, z = 0.0f, yaw = 0.0f, pitch = 0.0f, speed = 0.0f;
            uint32_t flags = 0;
            uint32_t pose_session = 0;
            uint32_t pose_epoch = 0;
            parts >> seq >> frame >> x >> y >> z >> yaw >> pitch >> speed >> flags >> pose_session >>
                pose_epoch;
            CHECK(parts.fail() == false);
            // The last good pose is still the one the guest has.
            CHECK(seq == 3);
            CHECK(frame == 4243);
            CHECK(x == 20.0f);
            CHECK(speed == 5.5f);
            CHECK(pose_session == session_id);
            CHECK(pose_epoch == epoch);
        }

        // The guest does not publish the pose: the host owns it. The pose
        // the guest would publish does not go out, and the host does not
        // take one.
        const uint32_t sent_before = session.GetSentPoseCount();
        WriteLine(control_fd, "guest-pose");
        CHECK(waiter.Line(line, 10000));
        CHECK(line == "refused 1");
        for (int i = 0; i < 20; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
            usleep(10000);
        }
        // The host published nothing more, and it took no pose: the pose
        // of the partner is the one the host publishes.
        CHECK(session.GetSentPoseCount() == sent_before);
        PlayerPose none{};
        CHECK(!session.GetLastPlayerPose(0, &none));

        // A pose that reaches the host is ignored: the host owns the pose
        // and it is the one that publishes it. The transport does not even
        // route it there, so the session is asked here the way the
        // transport would ask it. The host does not take it and does not
        // count it either: a pose is not a thing the host receives.
        const uint32_t stale_before = session.GetStaleCount();
        PlayerPose forged = published;
        forged.state.session_id = session_id;
        forged.state.start_epoch = epoch;
        forged.state.pose_seq = 1;
        const auto forged_bytes = EncodePose(forged);
        CHECK(!forged_bytes.empty());
        session.OnCoopPose(forged_bytes.data(), forged_bytes.size());
        CHECK(!session.GetLastPlayerPose(0, &none));
        CHECK(session.GetStaleCount() == stale_before);

        WriteLine(control_fd, "quit");
        return 0;
    }

    // The host names the mission. Nobody has loaded yet, so no round starts.
    session.HostStartMission(0);
    for (int i = 0; i < 15; ++i) {
        network.Update(0.02f);
        session.Update(0.02f);
        usleep(10000);
    }
    CHECK(rounds == 0);
    CHECK(session.GetPhase() == Phase::Loading);
    // The peer timeout follows the phase: a peer that is loading is not
    // dropped for being quiet.
    CHECK(network.GetPeerTimeout() > 1.0f);

    // The host loads the level too. Its own bit counts, so the round still
    // waits for the guest.
    session.SetLoaded(true);
    CHECK(rounds == 0);

    // The level script makes its first soldiers while the round waits for
    // the guest. Their birth is not lost: it goes out first when the round
    // starts. Any other event before the round has no place.
    {
        Event early = MakeEvent(0, 1);
        early.state.event_type = static_cast<uint8_t>(EventType::ActorActivated);
        session.PublishEvent(early);
        Event damage = MakeEvent(0, 1);
        session.PublishEvent(damage);
        CHECK(session.GetSentEventCount() == 0);
    }

    // A peer that goes quiet while the level is loading is not dropped: it
    // is reading a level, not broken.
    WriteLine(control_fd, "hold");
    CHECK(waiter.Line(line, 10000));
    CHECK(line == "holding");
    for (int i = 0; i < 400; ++i) {
        network.Update(0.02f);
        session.Update(0.02f);
        usleep(10000);
    }
    CHECK(network.GetPlayers().size() == 2);
    // The guest says it is back.
    CHECK(waiter.Line(line, 10000));
    CHECK(line == "held");

    // The guest reports that it loaded. Now the round starts.
    WriteLine(control_fd, "loaded");
    CHECK(waiter.Line(line, 10000));
    CHECK(line == "loaded");
    for (int i = 0; i < 100 && rounds == 0; ++i) {
        session.Update(0.02f);
        network.Update(0.02f);
        usleep(10000);
    }
    CHECK(rounds == 1);
    CHECK(session.GetPhase() == Phase::InMission);
    CHECK(session.GetStartEpoch() == 1);
    // the birth of the loading went out as the first event of the round
    CHECK(session.GetSentEventCount() == 1);

    // The guest is in the same round.
    WriteLine(control_fd, "epoch");
    CHECK(waiter.Line(line, 10000));
    CHECK(line == "epoch 1");

    // The snapshot goes out as soon as the world layer hands it over. A
    // second clock in the session would make the rate depend on when the two
    // clocks happen to agree, and the guest would see the actors in steps of
    // two hundred milliseconds instead of a hundred.
    {
        Snapshot snapshot{};
        snapshot.header.actor_count = 0;
        const uint32_t sent = session.GetSentSnapshotCount();
        session.PublishSnapshot(snapshot);
        CHECK(session.GetSentSnapshotCount() == sent + 1);
    }

    // A world of more actors than a datagram holds goes out in parts, and
    // the guest applies all of it, in its order.
    {
        Snapshot snapshot{};
        snapshot.header.actor_count = 50;
        for (uint32_t i = 0; i < 50; ++i) {
            snapshot.actors[i].native_a = 2000 + i;
            snapshot.actors[i].generation = 1;
        }
        const uint32_t sent = session.GetSentSnapshotCount();
        session.PublishSnapshot(snapshot);
        CHECK(session.GetSentSnapshotCount() == sent + 1);
        bool whole = false;
        for (int attempt = 0; attempt < 20 && !whole; ++attempt) {
            WriteLine(control_fd, "snapshot");
            CHECK(waiter.Line(line, 10000));
            std::istringstream parts(line.substr(std::string("snapshot ").size()));
            uint32_t received = 0, count = 0, first = 0, last = 0;
            parts >> received >> count >> first >> last;
            whole = count == 50 && first == 2000 && last == 2049;
        }
        CHECK(whole);
    }

    // In the round the room still goes out, twice a second, though it does
    // not change: the datagram that said the round started can be lost.
    {
        const uint32_t rooms = session.GetSentRoomCount();
        for (int i = 0; i < 60; ++i) {
            network.Update(0.02f);
            session.Update(0.02f);
        }
        CHECK(session.GetSentRoomCount() >= rooms + 2);
    }

    // A guest that answers about another round missed the room that started
    // this one: it is answered with the room as it is now.
    {
        const uint32_t rooms = session.GetSentRoomCount();
        const uint32_t stale = session.GetStaleCount();
        Ready ready{};
        ready.state.start_epoch = session.GetStartEpoch() - 1;
        ready.state.ready = 1;
        ready.state.loaded = 1;
        std::vector<uint8_t> bytes(sizeof(ReadyState));
        CHECK(coop::EncodeReady(ready, bytes.data(), bytes.size()) == bytes.size());
        session.OnCoopReady(1, bytes.data(), bytes.size());
        CHECK(session.GetStaleCount() == stale + 1);
        CHECK(session.GetSentRoomCount() == rooms + 1);
        CHECK(session.GetPhase() == Phase::InMission);
    }

    // The host publishes an event. The guest applies it once.
    Event event = MakeEvent(session.GetStartEpoch(), 1);
    session.PublishEvent(event);
    for (int i = 0; i < 100; ++i) {
        session.Update(0.02f);
        network.Update(0.02f);
        usleep(10000);
    }
    WriteLine(control_fd, "counters");
    CHECK(waiter.Line(line, 10000));
    WriteLine(control_fd, "applied");
    CHECK(waiter.Line(line, 10000));
    // the birth of the loading, and this one
    CHECK(line == "applied 2");

    // The acknowledgement stopped the resending.
    CHECK(session.GetUnackedCount() == 0);

    // A real guest request is retried while the engine queue cannot accept
    // it. Receipt is reliable and duplicate datagrams never cause two hits.
    unsigned commands = 0;
    WriteLine(control_fd, "intent");
    CHECK(waiter.Line(line, 10000)); CHECK(line == "intent queued");
    for (int i=0; i<30; ++i) {
        network.Update(0.02f); session.Update(0.02f); usleep(10000);
    }
    session.SetCommandHandler([&](const Event& request) {
        CHECK(request.state.value == 12.5f);
        CHECK(request.state.event_seq == 1);
        ++commands; return true;
    });
    for (int i=0; i<100; ++i) {
        network.Update(0.02f); session.Update(0.02f); usleep(10000);
    }
    CHECK(commands == 1);
    WriteLine(control_fd, "pending");
    CHECK(waiter.Line(line, 10000)); CHECK(line == "pending 0");
    auto duplicate = MakeEvent(session.GetStartEpoch(),1);
    duplicate.state.event_type=uint8_t(EventType::HitIntent);
    const auto bytes=EncodeEvent(duplicate);
    session.OnCoopCommand(1,bytes.data(),bytes.size());
    session.Update(0.1f); CHECK(commands == 1);
    // An unknown player, an old epoch and a far-future sequence are ignored.
    duplicate.state.event_seq=2;
    auto invalid=EncodeEvent(duplicate);
    session.OnCoopCommand(2,invalid.data(),invalid.size());
    duplicate.state.start_epoch=0; invalid=EncodeEvent(duplicate);
    session.OnCoopCommand(1,invalid.data(),invalid.size());
    duplicate.state.start_epoch=session.GetStartEpoch(); duplicate.state.event_seq=1000;
    invalid=EncodeEvent(duplicate); session.OnCoopCommand(1,invalid.data(),invalid.size());
    session.Update(0.1f); CHECK(commands == 1);

    WriteLine(control_fd, "quit");
    return 0;
}

void TestSameEndpointRejoinStateUpdate() {
    const uint16_t port = FindFreeUdpPort();
    const uint32_t saved_discovery_port = game::Opt().discovery_port;
    game::Opt().discovery_port = port; // avoid binding an extra LAN discovery socket in unit test
    NetworkManager& network = NetworkManager::Get();
    CHECK(network.StartHost(port, false));

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(fd >= 0);
    sockaddr_in client_addr{};
    client_addr.sin_family = AF_INET;
    client_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    client_addr.sin_port = 0;
    CHECK(bind(fd, reinterpret_cast<sockaddr*>(&client_addr), sizeof(client_addr)) == 0);

    sockaddr_in host_addr{};
    host_addr.sin_family = AF_INET;
    host_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    host_addr.sin_port = htons(port);

    auto send_join = [&](const char* name) {
        PacketJoinRequest req{};
        req.header.magic = kProtocolMagic;
        req.header.type = static_cast<uint8_t>(MsgType::JoinRequest);
        req.header.player_id = 255;
        req.header.sequence = 1;
        req.header.timestamp_ms = 100;
        std::strncpy(req.player_name, name, sizeof(req.player_name) - 1);
        req.version = kProtocolVersion;
        CHECK(sendto(fd, &req, sizeof(req), 0, reinterpret_cast<const sockaddr*>(&host_addr), sizeof(host_addr)) ==
              static_cast<ssize_t>(sizeof(req)));
    };

    auto wait_join_ack = [&](uint8_t* out_id) {
        for (int i = 0; i < 100; ++i) {
            network.Update(0.02f);
            pollfd pfd{fd, POLLIN, 0};
            if (poll(&pfd, 1, 10) > 0 && (pfd.revents & POLLIN)) {
                uint8_t buf[256]{};
                const ssize_t n = recvfrom(fd, buf, sizeof(buf), 0, nullptr, nullptr);
                if (n >= static_cast<ssize_t>(sizeof(PacketJoinAck))) {
                    const auto* ack = reinterpret_cast<const PacketJoinAck*>(buf);
                    if (ack->header.magic == kProtocolMagic &&
                        ack->header.type == static_cast<uint8_t>(MsgType::JoinAck) &&
                        ack->reject == static_cast<uint8_t>(JoinReject::None)) {
                        *out_id = ack->assigned_id;
                        return true;
                    }
                }
            }
        }
        return false;
    };

    auto send_state = [&](uint8_t player_id, uint16_t seq, uint32_t ts_ms, uint32_t weapon_id) {
        PacketState st{};
        st.header.magic = kProtocolMagic;
        st.header.type = static_cast<uint8_t>(MsgType::StateUpdate);
        st.header.player_id = player_id;
        st.header.sequence = seq;
        st.header.timestamp_ms = ts_ms;
        st.state.pos[0] = -20.0f;
        st.state.pos[1] = -3.5f;
        st.state.pos[2] = 70.0f;
        st.state.forward[2] = 1.0f;
        st.state.weapon_id = weapon_id;
        st.state.health = 100.0f;
        CHECK(sendto(fd, &st, sizeof(st), 0, reinterpret_cast<const sockaddr*>(&host_addr), sizeof(host_addr)) ==
              static_cast<ssize_t>(sizeof(st)));
    };

    // Session 1: join and advance sequence/timestamp to 10-minute values with Pistol (1).
    send_join("AKTester");
    uint8_t assigned_id = 0;
    CHECK(wait_join_ack(&assigned_id));
    CHECK(assigned_id == 1);

    send_state(assigned_id, 20000, 600000, 1);
    PlayerSample sample{};
    for (int i = 0; i < 50; ++i) {
        network.Update(0.02f);
        if (network.GetPlayerState(assigned_id, &sample) && sample.has_state && sample.state.weapon_id == 1) break;
        usleep(5000);
    }
    CHECK(sample.has_state && sample.state.weapon_id == 1);

    // Session 2: fresh client rejoins from the exact same UDP endpoint before timeout,
    // resetting its local sequence counter to 1 and uptime timestamp to 100ms, equipping AK47 (6).
    send_join("AKTester");
    uint8_t rejoin_id = 0;
    CHECK(wait_join_ack(&rejoin_id));
    CHECK(rejoin_id == assigned_id);

    send_state(rejoin_id, 1, 100, 6);
    sample = {};
    for (int i = 0; i < 50; ++i) {
        network.Update(0.02f);
        if (network.GetPlayerState(rejoin_id, &sample) && sample.has_state && sample.state.weapon_id == 6) break;
        usleep(5000);
    }
    CHECK(sample.has_state);
    CHECK(sample.state.weapon_id == 6);

    // Out-of-order stale StateUpdate after rejoin must still be rejected.
    send_state(rejoin_id, 2, 150, 6);
    for (int i = 0; i < 20; ++i) {
        network.Update(0.02f);
        usleep(2000);
    }
    send_state(rejoin_id, 1, 100, 1);
    for (int i = 0; i < 20; ++i) {
        network.Update(0.02f);
        usleep(2000);
    }
    CHECK(network.GetPlayerState(rejoin_id, &sample));
    CHECK(sample.state.weapon_id == 6);

    close(fd);
    network.Disconnect();
    game::Opt().discovery_port = saved_discovery_port;
}

}  // namespace

int main() {
    try {
        TestRoomGameMode();
        TestOrderingRules();
        TestSnapshotRules();
        TestPendingEventsAreBounded();
        TestLateJoinAdoptsEventBase();
        TestSameEndpointRejoinStateUpdate();
    } catch (const std::exception& error) {
        printf("coop session test failed: %s\n", error.what());
        return 1;
    }

    const uint16_t port = FindFreeUdpPort();
    int to_guest[2];
    int from_guest[2];
    CHECK(pipe(to_guest) == 0);
    CHECK(pipe(from_guest) == 0);

    // Each scenario gets its own pair of processes: the network manager is
    // a singleton, so two hosts cannot live in one process.
    for (int scenario = 0; scenario < 11; ++scenario) {
        int to_guest[2];
        int from_guest[2];
        CHECK(pipe(to_guest) == 0);
        CHECK(pipe(from_guest) == 0);

        const pid_t child = fork();
        CHECK(child >= 0);
        if (child == 0) {
            close(to_guest[1]);
            close(from_guest[0]);
            // The two processes write to the same log file with their own
            // offsets, so they overwrite each other. Give the guest its own.
            const char* guest_log = getenv("COOP_TEST_GUEST_LOG");
            if (guest_log) freopen(guest_log, "w", stderr);
            _exit(RunGuest(port, to_guest[0], from_guest[1], scenario));
        }

        close(to_guest[0]);
        close(from_guest[1]);

        int result = 0;
        try {
            RunHost(port, child, to_guest[1], from_guest[0], scenario);
        } catch (const std::exception& error) {
            printf("coop session test failed (scenario %d): %s\n", scenario, error.what());
            result = 1;
        }
        NetworkManager::Get().Disconnect();

        close(to_guest[1]);
        close(from_guest[0]);
        kill(child, SIGTERM);
        int status = 0;
        waitpid(child, &status, 0);
        if (result != 0) return result;
    }

    puts("coop session test passed");
    return 0;
}
