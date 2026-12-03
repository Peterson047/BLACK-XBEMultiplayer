#pragma once
#include <atomic>
#include "net/client_transport.h"
#include <functional>

#include <cstdint>
#include <string>
#include <vector>
#include <array>
#include <mutex>
#include <chrono>
#include <deque>
#include <memory>
#include <thread>
#include <unordered_map>

namespace net {

constexpr uint32_t kProtocolMagic = 0x424C4143; // 'BLAC'
// The version of the protocol. A host refuses a client of another version
// with a JoinAck that says why (JoinReject::Version); a client from before the
// field (v0.2.x) reads as version 0. Raise it whenever the wire changes.
constexpr uint16_t kProtocolVersion = 4;  // 4: 0.5, the host's map in the room (mission_id); 0.4 clients are refused
// Only a fallback for a caller that gives no port at all (plain --host/--connect, or a
// default-constructed UI field before settings load); game::Opt().host_port is the one
// a hosted room actually uses once the game's settings are loaded.
constexpr uint16_t kDefaultPort = 1508;
constexpr size_t kMaxPlayers = 8;
constexpr float kTimeoutSeconds = 5.0f;

uint32_t GetTimeMs();

enum class MsgType : uint8_t {
    Ping = 0,
    Pong = 1,
    JoinRequest = 2,
    JoinAck = 3,
    StateUpdate = 4,
    Shoot = 5,
    // No longer used: the co-op has no player against player. The value
    // stays so the numbers of the messages behind it do not move.
    Hit = 6,
    Disconnect = 7,
    Chat = 8,
    // Co-op. The host owns the world and the guest reacts to it, so the room,
    // room/snapshot/event and accepted-input acknowledgement travel host -> guest;
    // ready/event acknowledgement/input travel guest -> host. The numbers are
    // part of the wire: never renumber them.
    CoopRoom = 9,
    CoopReady = 10,
    CoopSnapshot = 11,
    CoopEvent = 12,
    CoopAck = 13,
    // A guest command asks the host for something: a hit intent, a mission
    // progress report. The host answers with a command receipt.
    CoopCommand = 14,
    // The intent the guest plays with: the axes, the buttons and the mouse
    // delta, with the epoch and the sequence that bind it to a round.
    CoopInput = 15,
    // The host says it drained the intent in one of its ticks. It says
    // nothing about a pawn moving.
    CoopInputAccepted = 16,
    // The pose the host confirmed for the partner. The host owns it: the
    // guest does not report where it is.
    CoopPose = 17,
    // The world replication v2 (docs/COOP-REPLICACAO-V2.md): the host's
    // records of the world, host -> guest, latest wins.
    CoopWorld = 18,
    // Host -> clients, once a second and on every join and leave: who is in
    // the session, with each player's name and the ping the host measured.
    // A slot missing from it has left: the client drops its player.
    Roster = 19,
    // Anyone -> host, and its answer: the server's name, map and players,
    // without joining (a server list, a monitoring script).
    InfoRequest = 20,
    Info = 21
};

#pragma pack(push, 1)

struct PacketHeader {
    uint32_t magic;
    uint8_t type;
    uint8_t player_id;
    uint16_t sequence;
    uint32_t timestamp_ms;
};

struct PlayerStateData {
    float pos[3];
    float forward[3];
    float yaw;
    float pitch;
    uint32_t weapon_id; // native catalogue index + 1; zero = unknown
    uint32_t flags; // bit 0: firing, bit 1: aiming, bit 2: crouching, bit 3: reloading, bit 4: moving; PvP bits 5..31: packed gait
    float health;
    // The score. The co-op has no score, but the fields stay: the layout
    // of the packet is part of the wire.
    uint16_t frags;
    uint16_t deaths;
};

struct PacketJoinRequest {
    PacketHeader header;
    char player_name[32];
    // Appended after the original layout: a request without them is from a
    // client before the protocol had a version.
    uint16_t version;
    char password[32];
};

// Why a host turned a join down. A refusal carries assigned_id 0, which a
// client before the field already ignored.
enum class JoinReject : uint8_t { None = 0, Version = 1, Full = 2, Banned = 3, Password = 4 };

struct PacketJoinAck {
    PacketHeader header;
    uint8_t assigned_id;
    uint8_t max_players;
    char server_name[32];
    // Appended after the original layout: an older client reads the ack
    // without it (it only checks the minimum size) and an older host's ack
    // simply lacks it (the client checks the size before reading it).
    uint8_t flags;
    uint16_t version;
    uint8_t reject; // JoinReject
    // Appended for v0.6 occupancy-based TDM teams: bit i = team (0 or 1) of slot i.
    uint8_t team_mask;
};
constexpr uint8_t kJoinAckDedicated = 1u << 0; // the host's slot 0 is never a player

struct RosterEntry {
    uint16_t ping_ms;
    char name[32];
};

struct PacketRoster {
    PacketHeader header;
    uint8_t present_mask; // a bit per slot in the session, the host's included unless dedicated
    RosterEntry entries[kMaxPlayers];
    // Authoritative team bitmask from the host (bit i = team 0 or 1 of slot i).
    uint8_t team_mask;
};

// The question is padded to the size of the answer: an answer no larger than
// the question gives nothing to a spoofed source.
struct PacketInfoRequest {
    PacketHeader header;
    uint8_t padding[64];
};

struct PacketInfo {
    PacketHeader header;
    uint16_t version;
    uint8_t players;
    uint8_t max_players;
    uint8_t flags; // kInfo*
    char name[32];
    char map[24];
};
constexpr uint8_t kInfoDedicated = 1u << 0;
constexpr uint8_t kInfoPassword = 1u << 1;

struct PacketState {
    PacketHeader header;
    PlayerStateData state;
};

struct PacketShoot {
    PacketHeader header;
    float origin[3];
    float dir[3];
    uint32_t weapon_id; // native catalogue index + 1; zero = unknown
};

struct PacketChat {
    PacketHeader header;
    char message[128];
};

#pragma pack(pop)

struct ChatMessage {
    uint8_t sender_id = 0;
    std::string sender_name;
    std::string message;
    uint64_t timestamp_ms = 0;
    bool is_local = false;
    bool is_team = false;
};

struct RemotePlayer {
    bool active = false;
    uint8_t id = 0;
    std::string name;
    std::string endpoint_str;
    PlayerStateData state{};
    float ping_ms = 0.0f;
    std::chrono::steady_clock::time_point last_seen{};
    bool has_state = false;
    uint32_t shot_sequence = 0;
    float shot_origin[3]{};
    float shot_direction[3]{};
    bool just_fired = false;
    float shot_flash_left = 0.0f;

    // Entity Interpolation (cl_interp GoldSrc style)
    float prev_pos[3]{};
    float current_pos[3]{};
    float interp_alpha = 1.0f;

    // PacketState anti-jitter / sequencing
    uint16_t last_state_sequence = 0;
    uint32_t last_state_timestamp_ms = 0;
    bool has_state_sequence = false;
};

// What the engine's thread reads of one player every frame: the state and
// the last shot, without the strings of RemotePlayer (GetPlayerState).
struct PlayerSample {
    bool has_state = false;
    PlayerStateData state{};
    uint32_t shot_sequence = 0;
    float shot_origin[3]{};
    float shot_direction[3]{};
    bool just_fired = false;
};

enum class NetMode {
    Offline,
    Host,
    Client
};

// What the session needs from the transport to carry the co-op packets.
// The handler lives in coop_session.h; the transport only knows that some
// object wants the co-op packets and wants to send them.
class CoopHandler;

namespace tdm::discovery {
class Responder;
}

class NetworkManager {
public:
    static NetworkManager& Get();

    // dedicated: the host's own slot 0 stays inactive - this process runs the match and
    // never plays. See the comment on dedicated_ below.
    bool SetClientTransport(std::shared_ptr<ClientTransport> transport);
    bool StartHost(uint16_t port = kDefaultPort, bool dedicated = false);
    bool IsDedicated() const { return dedicated_; }
    // On a host, IsDedicated(); on a client, whether the host it joined said
    // it is dedicated (PacketJoinAck::flags): its slot 0 is then nobody.
    bool HostIsDedicated() const { return dedicated_ || host_is_dedicated_; }
    // password: what the client offers a server that asks for one (empty: none).
    bool ConnectTo(const std::string& host_ip, uint16_t port = kDefaultPort, const std::string& password = {});
    void Disconnect();

    void Update(float dt);

    void SendLocalState(const PlayerStateData& state);
    // The co-op: each player's state carries the life of its own protagonist
    // (docs/COOP-PLANO.md, D3), so the host does not overwrite it with the
    // deathmatch's authoritative life, and the partner's tag shows it.
    void SetSelfReportedHealth(bool on) { self_reported_health_.store(on, std::memory_order_relaxed); }
    void BroadcastShoot(const float origin[3], const float dir[3], uint32_t weapon_id);
    void SendChatMessage(const std::string& msg);

    // Co-op. The transport carries the packets and does not know what they
    // mean: the session does.
    void SetCoopHandler(CoopHandler* handler) { coop_handler_ = handler; }
    // How long a peer may be quiet before it is dropped. The session raises
    // this while a level is loading, because a peer that is loading does not
    // answer for several seconds.
    void SetPeerTimeout(float seconds) { peer_timeout_ = seconds; }
    float GetPeerTimeout() const { return peer_timeout_; }
    // A client that joined and has not loaded the level yet (its bit is not
    // in loaded_mask) gets at least loading_seconds: a browser reading the
    // level from a cold disc cache can be silent much longer than in play.
    void SetLoadingPeers(uint8_t loaded_mask, float loading_seconds) {
        loaded_peers_.store(loaded_mask, std::memory_order_release);
        loading_peer_timeout_ = loading_seconds;
    }
    // Host to every client.
    void BroadcastCoop(const void* data, size_t size);
    // Client to the host.
    bool SendCoopToHost(const void* data, size_t size);
    // Host to one endpoint-derived peer.
    bool SendCoopToPlayer(uint8_t player_id, const void* data, size_t size);
    // A bit per player that is in the session, the host included.
    uint8_t GetPresentMask() const;
    // The host: how many times each slot has joined. A new count is a new
    // connection, whose sequences (commands, inputs) start over from one.
    uint32_t GetJoinCount(uint8_t player_id) const {
        return player_id < kMaxPlayers ? join_count_[player_id].load(std::memory_order_acquire) : 0;
    }

    NetMode GetMode() const { return mode_; }
    bool IsConnected() const;
    uint8_t GetLocalPlayerId() const { return local_player_id_; }
    float GetPing() const { std::lock_guard<std::recursive_mutex> lock(mutex_); return current_ping_ms_; }
    // TDM: a newcomer joins the smaller team by occupancy; off for co-op and the arena
    void SetTeamBalance(bool on) { team_balance_.store(on, std::memory_order_relaxed); }
    void RequestRosterBroadcast() { roster_dirty_.store(true, std::memory_order_release); }
    const std::string& GetServerAddress() const { return host_ip_; }
    uint16_t GetPort() const { return port_; }
    const std::string& GetLocalPlayerName() const { return local_player_name_; }
    void SetLocalPlayerName(const std::string& name) { local_player_name_ = name; }

    // A refused join: why, on the client, until the next ConnectTo. None while
    // joining or joined.
    JoinReject GetJoinReject() const { return join_reject_; }
    static const char* JoinRejectText(JoinReject reason);

    // The host's settings for who may join (server.toml on a dedicated server).
    void SetServerName(const std::string& name) { std::lock_guard<std::recursive_mutex> lock(mutex_); server_name_ = name; UpdateDiscoveryPlayers(); }
    // The name set, else one made from the host's player name.
    std::string GetServerName() const;
    void SetMapName(const std::string& map) { map_name_ = map; }
    // Guest slots offered, 1..kMaxPlayers-1. Players already in keep their slot.
    void SetMaxClients(uint8_t count);
    uint8_t GetMaxClients() const { return max_clients_; }
    void SetPassword(const std::string& password) { std::lock_guard<std::recursive_mutex> lock(mutex_); password_ = password; }
    bool HasPassword() const { return !password_.empty(); }
    // Banned addresses (the IP, without the port). A banned player in the
    // session is not removed by SetBans; BanPlayer removes and bans.
    void SetBans(const std::vector<std::string>& addresses);
    std::vector<std::string> GetBans() const;
    // Kicks the player and bans its address; the address, or empty if there was no such player.
    std::string BanPlayer(uint8_t player_id);
    bool Unban(const std::string& address);
    // A client's IP without the port, empty if the slot is free.
    std::string GetClientAddress(uint8_t player_id) const;
    // A chat line from the server (player 0): to one client, or to everyone with 255.
    void SendServerMessage(uint8_t to, const std::string& text);

    std::vector<RemotePlayer> GetPlayers();
    // One player, copied under the lock with no allocation. False when the
    // player is not in the session. The engine's thread asks every frame;
    // GetPlayers copies a vector and the strings of every player.
    bool GetPlayerState(uint8_t player_id, PlayerSample* out) const;
    std::vector<std::string> GetEventLogs();
    void LogEvent(const std::string& msg);
    std::vector<ChatMessage> GetChatMessages();
    void AddChatMessage(uint8_t sender_id, const std::string& name, const std::string& msg, bool is_local = false, bool is_team = false);
    void UpdateDiscoveryPlayers();
    void SetOnPlayerDisconnect(std::function<void(uint8_t)> cb) { on_player_disconnect_ = std::move(cb); }
    void KickPlayer(uint8_t player_id);
    void RestartServer();

private:
    std::atomic<bool> self_reported_health_{false};
    std::shared_ptr<ClientTransport> client_transport_;
    NetworkManager();
    ~NetworkManager();

    void ProcessIncomingPackets();
    // The network thread: it waits on the socket and handles at once what
    // decides the ping and the movement (Ping, Pong, StateUpdate, Shoot);
    // everything else is queued for Update on the frame, as before. Without
    // it every datagram waited for the next rendered frame on both ends, and
    // a server rendering on the CPU at 8-12 fps made the ping high and jumpy.
    void StartNetThread();
    void StopNetThread();
    void NetThreadMain();
    struct QueuedPacket {
        std::vector<uint8_t> data;
        uint8_t addr[128];
        uint32_t addr_len = 0;
    };
    std::thread net_thread_;
    std::atomic<bool> net_running_{false};
    std::mutex queue_mutex_;
    std::deque<QueuedPacket> queue_;
    void HandlePacket(const uint8_t* data, size_t size, void* sender_addr, uint32_t addr_len);
    bool SendPacket(const void* data, size_t size, void* dest_addr, uint32_t addr_len);
    void CheckTimeouts();
    void SendJoinRequest();
    void SendJoinRefusal(JoinReject reason, void* addr, uint32_t addr_len);
    void HandleInfoRequest(void* addr, uint32_t addr_len);
    void BroadcastRoster();
    // A client left, timed out or was kicked: free its slot.
    void ReleaseClient(size_t id);

    NetMode mode_ = NetMode::Offline;
    // True once StartHost(port, /*dedicated=*/true): slot 0 (the host's own) stays inactive,
    // so the host never counts as a player in the scoreboard, discovery player count, or the
    // admin panel's host row. The local protagonist the engine still creates for this process
    // simply never receives input - the engine already tolerates that (see the
    // BLACK_COOP_TEST_* paths in game_info.cpp).
    bool dedicated_ = false;
    bool host_is_dedicated_ = false; // client side, from the JoinAck
    JoinReject join_reject_ = JoinReject::None; // client side, from a refusing JoinAck
    std::string join_password_; // client side, sent with every join request
    std::chrono::steady_clock::time_point host_last_seen_{}; // client side: any packet of the host
    // Client side: how many rosters in a row a slot was missing from. One is
    // not enough to drop a player: a roster sent just before a join can arrive
    // after the new player's first state.
    std::array<uint8_t, kMaxPlayers> roster_missing_{};
    std::string server_name_;
    std::string map_name_ = "Veblensk City Street";
    std::string password_;
    std::vector<std::string> bans_;
    uint8_t max_clients_ = kMaxPlayers - 1;
    float time_since_last_roster_ = 0.0f;
    std::atomic<bool> roster_dirty_{false};
    uint32_t info_window_ms_ = 0, info_answers_ = 0; // a cap on Info answers a second
    uint32_t refusals_logged_ = 0;
    int socket_fd_ = -1;
    uint16_t port_ = kDefaultPort;
    std::string host_ip_ = "127.0.0.1";
    std::string local_player_name_ = "Player";
    uint8_t local_player_id_ = 0;
    std::atomic<uint16_t> sequence_counter_{0}; // the network thread sends too
    float current_ping_ms_ = 0.0f;
    float time_since_last_ping_ = 0.0f;
    float time_since_last_join_ = 0.0f;

    // Co-op. The transport carries the packets; the session gives them meaning.
    CoopHandler* coop_handler_ = nullptr;
    float peer_timeout_ = kTimeoutSeconds;
    float loading_peer_timeout_ = 0.0f;
    std::atomic<uint8_t> loaded_peers_{0xFF};

    void* server_sockaddr_ = nullptr; // For client connecting to host
    uint32_t server_socklen_ = 0;

    // Recursive: the transport calls the co-op handler while the lock is
    // held, and the handler calls back into the transport to send and to ask
    // who is in the room.
    mutable std::recursive_mutex mutex_;
    std::array<RemotePlayer, kMaxPlayers> players_{};
    std::vector<std::string> event_logs_;
    std::vector<ChatMessage> chat_messages_;

    // Private helper for host client tracking
    struct HostClient {
        bool active = false;
        uint8_t id = 0;
        std::string name;
        uint8_t raw_addr[128]; // sockaddr_storage storage
        uint32_t addr_len = 0;
        std::chrono::steady_clock::time_point last_seen{};
        std::chrono::steady_clock::time_point joined_at{}; // the session's start, for the logs
        uint64_t rx_packets = 0;
        // Token buckets: everything the client sends, and its chat lines.
        float packet_tokens = 0, chat_tokens = 0;
        std::chrono::steady_clock::time_point refilled_at{};
        uint32_t dropped = 0; // packets over the limit, for the log
    };
    // Admits one packet of a joined client, refilling its buckets first; false
    // when it sends faster than any honest client does.
    bool AdmitPacket(HostClient& client, bool chat);
    // Wrong passwords by address: after kMaxPasswordFails in a minute the
    // address is refused without a check until the minute is over.
    struct PasswordFails { uint32_t count = 0; std::chrono::steady_clock::time_point since{}; };
    std::vector<std::pair<std::string, PasswordFails>> password_fails_;
    bool PasswordLocked(const std::string& address);
    void NotePasswordFail(const std::string& address);
    uint32_t join_window_ms_ = 0, join_requests_ = 0; // a cap on join requests a second, all senders
    std::unordered_map<std::string, uint32_t> join_by_address_; // this second's join requests by address
    std::atomic<bool> team_balance_{false};
    // The traffic of the transport, for the host's periodic stats line.
    // Sends come from the session threads too, hence atomic.
    std::atomic<uint64_t> rx_packets_{0}, rx_bytes_{0}, tx_packets_{0}, tx_bytes_{0};
    float time_since_last_stats_ = 0.0f;
    uint32_t dropped_shots_ = 0; // malformed Shoot packets the host refused to relay
    void LogHostStats();
    // "name (ip:port), N s" for a client's leave line
    std::string DescribeLeave(size_t id) const;
    std::array<HostClient, kMaxPlayers> host_clients_{};
    std::array<std::atomic<uint32_t>, kMaxPlayers> join_count_{};
    std::function<void(uint8_t player_id)> on_player_disconnect_;
    std::unique_ptr<tdm::discovery::Responder> discovery_responder_;
};

} // namespace net
