#include "net/network.h"
#include "net/coop_session.h"
#include "mp_mode_manager.h"
#include "mp_map_registry.h"
#include "core/log.h"
#include "net/tdm/discovery.h"
#include "common/options.h"

#include <cstddef>
#include <cstring>
#include <cstdio>
#include <cmath>
#include <algorithm>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstddef>
typedef int socklen_t;
using ssize_t = std::ptrdiff_t;  // MSVC has no ssize_t
#define CLOSESOCKET(s) closesocket(s)
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/select.h>
#include <unistd.h>
#define CLOSESOCKET(s) close(s)
#endif

namespace net {

uint32_t GetTimeMs() {
    using namespace std::chrono;
    return static_cast<uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

namespace {

bool SetNonBlocking(int fd) {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(fd, FIONBIO, &mode) == 0;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

std::string SockAddrToString(const sockaddr* sa) {
    char buf[128] = {};
    if (sa->sa_family == AF_INET) {
        const auto* sin = reinterpret_cast<const sockaddr_in*>(sa);
        inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf));
        return std::string(buf) + ":" + std::to_string(ntohs(sin->sin_port));
    }
    return "unknown";
}

bool SockAddrEqual(const sockaddr* a, const sockaddr* b) {
    if (a->sa_family != b->sa_family) return false;
    if (a->sa_family == AF_INET) {
        const auto* sa1 = reinterpret_cast<const sockaddr_in*>(a);
        const auto* sa2 = reinterpret_cast<const sockaddr_in*>(b);
        return sa1->sin_addr.s_addr == sa2->sin_addr.s_addr && sa1->sin_port == sa2->sin_port;
    }
    return false;
}

// A fixed field of a packet as a string. The sender is not trusted to end
// it: the copy stops at the size of the field.
std::string FieldString(const char* field, size_t size) {
    return std::string(field, strnlen(field, size));
}

bool IsFiniteState(const PlayerStateData& state) {
    for (float value : state.pos) if (!std::isfinite(value)) return false;
    for (float value : state.forward) if (!std::isfinite(value)) return false;
    return std::isfinite(state.yaw) && std::isfinite(state.pitch) && std::isfinite(state.health);
}

// A shot the host passes on: finite, inside the world, a direction of about
// unit length. A NaN or a huge value reached every guest's tracer and audio
// code as it was sent.
bool IsSaneShot(const PacketShoot& shot) {
    float length = 0.0f;
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(shot.origin[i]) || std::fabs(shot.origin[i]) > 100000.0f) return false;
        if (!std::isfinite(shot.dir[i])) return false;
        length += shot.dir[i] * shot.dir[i];
    }
    return length > 0.25f && length < 2.25f;
}

// A chat line the host passes on: at most the field, without control
// characters. The text is drawn as text, but it reaches logs and terminals.
std::string CleanChat(const char* field, size_t size) {
    std::string text = FieldString(field, size);
    std::erase_if(text, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; });
    return text;
}

// "ip:port" -> "ip", the part a ban is about.
std::string AddressOnly(const std::string& endpoint) {
    return endpoint.substr(0, endpoint.rfind(':'));
}

template <size_t N>
void CopyField(char (&field)[N], const std::string& text) {
    std::memset(field, 0, N);
    std::memcpy(field, text.data(), std::min(text.size(), N - 1));
}

// Start the next interpolation interval from the current displayed position.
// On the first packet, snap to spawn instead of interpolating from world zero.
inline bool IsSequence16After(uint16_t candidate, uint16_t previous) {
    const uint16_t distance = static_cast<uint16_t>(candidate - previous);
    return distance != 0 && distance < 0x8000u;
}

void ReceivePosition(RemotePlayer& player, const float* position) {
    for (int axis = 0; axis < 3; ++axis) {
        player.prev_pos[axis] = player.has_state
            ? player.prev_pos[axis] + (player.current_pos[axis] - player.prev_pos[axis]) * player.interp_alpha
            : position[axis];
        player.current_pos[axis] = position[axis];
    }
    player.interp_alpha = player.has_state ? 0.0f : 1.0f;
    player.has_state = true;
}

} // namespace

NetworkManager& NetworkManager::Get() {
    static NetworkManager instance;
    return instance;
}

NetworkManager::NetworkManager() {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    server_sockaddr_ = new sockaddr_storage();
    server_socklen_ = sizeof(sockaddr_storage);
}

NetworkManager::~NetworkManager() {
    Disconnect();
    if (server_sockaddr_) {
        delete static_cast<sockaddr_storage*>(server_sockaddr_);
        server_sockaddr_ = nullptr;
    }
#ifdef _WIN32
    WSACleanup();
#endif
}

bool NetworkManager::IsConnected() const {
    if (mode_ == NetMode::Offline) return false;
    if (mode_ == NetMode::Host) return true;
    // A client that has not been given an id yet is not connected: 255 is
    // the "unassigned" the join request carries.
    if (mode_ == NetMode::Client) return local_player_id_ != 0 && local_player_id_ != 255;
    return false;
}

bool NetworkManager::SetClientTransport(std::shared_ptr<ClientTransport> transport) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (mode_ != NetMode::Offline) return false;
    client_transport_ = std::move(transport);
    return true;
}

bool NetworkManager::StartHost(uint16_t port, bool dedicated) {
    if (client_transport_) return false; // A browser client joins a native host.

    Disconnect();
    std::lock_guard<std::recursive_mutex> lock(mutex_);

    dedicated_ = dedicated;
    port_ = port;
    socket_fd_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_fd_ < 0) {
        LOGE("NetworkManager: Failed to create socket");
        return false;
    }

    int opt = 1;
    setsockopt(socket_fd_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(socket_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        LOGE("NetworkManager: Failed to bind socket on port %u", port);
        CLOSESOCKET(socket_fd_);
        socket_fd_ = -1;
        return false;
    }

    SetNonBlocking(socket_fd_);

    mode_ = NetMode::Host;
    local_player_id_ = 0; // Host is always ID 0, whether or not it's an active player

    if (!dedicated_) {
        // Setup host player entry
        players_[0].active = true;
        players_[0].id = 0;
        players_[0].name = local_player_name_.empty() ? "Host" : local_player_name_;
        players_[0].endpoint_str = "127.0.0.1 (Local)";
        players_[0].ping_ms = 0.0f;
        players_[0].last_seen = std::chrono::steady_clock::now();
        players_[0].state.health = 100.0f;
    }
    // Dedicated: slot 0 stays however Disconnect() just reset it (inactive) - the host
    // is never a player, never shown in the scoreboard/admin panel/discovery count.

    StartNetThread();
    LogEvent("Server started on port " + std::to_string(port));
    LOGI("NetworkManager: Server started on port %u%s", port, dedicated_ ? " (dedicated)" : "");

    const uint16_t discovery_port = uint16_t(game::Opt().discovery_port);
    if (discovery_port == port) {
        LOGW("NetworkManager: discovery_port equals the host port (%u); LAN discovery responder not started "
             "(set a different discovery_port in black.toml to enable it)", port);
    } else {
        tdm::discovery::Metadata meta;
        meta.name = GetServerName();
        meta.map = game::mp::map::ActiveMap()->id;
        meta.capacity = 8; // the LAN beacon only knows 8-slot rooms (discovery.cpp Valid)
        meta.players = dedicated_ ? 0 : 1;
        meta.game_port = port;
        tdm::discovery::ResponderOptions ropts{"0.0.0.0", discovery_port, meta};
        std::string disc_err;
        discovery_responder_ = std::make_unique<tdm::discovery::Responder>(ropts);
        if (!discovery_responder_->Start(disc_err)) {
            LOGW("NetworkManager: Discovery responder failed on %u (%s)", discovery_port, disc_err.c_str());
            discovery_responder_.reset();
        } else {
            LOGI("NetworkManager: LAN Discovery responder active on port %u (game port %u)", discovery_port, port);
        }
    }
    return true;
}

bool NetworkManager::ConnectTo(const std::string& host_ip, uint16_t port, const std::string& password) {
    Disconnect();
    std::lock_guard<std::recursive_mutex> lock(mutex_);

    host_ip_ = host_ip;
    port_ = port;
    join_password_ = password;
    join_reject_ = JoinReject::None;
    current_ping_ms_ = 0.0f; // a new server, a new average
    host_last_seen_ = std::chrono::steady_clock::now();
    socket_fd_ = client_transport_ ? 0 : socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_fd_ < 0) {
        LOGE("NetworkManager: Failed to create socket for client");
        return false;
    }

    if (!client_transport_) SetNonBlocking(socket_fd_);

    sockaddr_in* target = reinterpret_cast<sockaddr_in*>(server_sockaddr_);
    std::memset(target, 0, sizeof(sockaddr_in));
    target->sin_family = AF_INET;
    target->sin_port = htons(port);
    if (!client_transport_ && inet_pton(AF_INET, host_ip.c_str(), &target->sin_addr) <= 0) {
        LOGE("NetworkManager: Invalid IP address %s", host_ip.c_str());
        CLOSESOCKET(socket_fd_);
        socket_fd_ = -1;
        return false;
    }
    server_socklen_ = sizeof(sockaddr_in);
    if (client_transport_) {
        target->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (!client_transport_->Open(host_ip, port)) {socket_fd_=-1; return false;}
    }

    mode_ = NetMode::Client;
    local_player_id_ = 255; // Unassigned until Ack

    time_since_last_join_ = 0.0f;
    SendJoinRequest();

    StartNetThread();
    LogEvent("Connecting to " + host_ip + ":" + std::to_string(port) + "...");
    LOGI("NetworkManager: Sent JoinRequest to %s:%u", host_ip.c_str(), port);
    return true;
}

// The join request goes out again until the host answers. A datagram that
// arrives before the host is up is simply lost.
void NetworkManager::SendJoinRequest() {
    if (mode_ != NetMode::Client || socket_fd_ < 0 || !server_sockaddr_) return;
    PacketJoinRequest req{};
    req.header.magic = kProtocolMagic;
    req.header.type = static_cast<uint8_t>(MsgType::JoinRequest);
    req.header.player_id = 255;
    req.header.sequence = ++sequence_counter_;
    req.header.timestamp_ms = GetTimeMs();
    std::strncpy(req.player_name, local_player_name_.c_str(), sizeof(req.player_name) - 1);
    req.version = kProtocolVersion;
    CopyField(req.password, join_password_);
    SendPacket(&req, sizeof(req), server_sockaddr_, server_socklen_);
    LOGI("NetworkManager: Sent JoinRequest to %s:%u", host_ip_.c_str(), port_);
}

void NetworkManager::Disconnect() {
    StopNetThread(); // before the socket closes; the thread never waits for mutex_
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (mode_ != NetMode::Offline && socket_fd_ >= 0) {
        if (mode_ == NetMode::Client && local_player_id_ != 255) {
            PacketHeader disc{};
            disc.magic = kProtocolMagic;
            disc.type = static_cast<uint8_t>(MsgType::Disconnect);
            disc.player_id = local_player_id_;
            disc.sequence = ++sequence_counter_;
            disc.timestamp_ms = GetTimeMs();
            SendPacket(&disc, sizeof(disc), server_sockaddr_, server_socklen_);
        }
        if (mode_ == NetMode::Host) {
            // the clients leave at once instead of timing out
            for (size_t i = 1; i < kMaxPlayers; ++i) {
                if (!host_clients_[i].active) continue;
                PacketHeader disc{};
                disc.magic = kProtocolMagic;
                disc.type = static_cast<uint8_t>(MsgType::Disconnect);
                disc.player_id = static_cast<uint8_t>(i);
                disc.sequence = ++sequence_counter_;
                disc.timestamp_ms = GetTimeMs();
                SendPacket(&disc, sizeof(disc), host_clients_[i].raw_addr, host_clients_[i].addr_len);
            }
        }
        if (client_transport_) client_transport_->Close();
        else CLOSESOCKET(socket_fd_);
        socket_fd_ = -1;
    }
    mode_ = NetMode::Offline;
    local_player_id_ = 0;
    host_is_dedicated_ = false;
    for (auto& p : players_) p = RemotePlayer{};
    for (auto& c : host_clients_) c = HostClient{};
    roster_missing_ = {};
    roster_dirty_ = false;
    time_since_last_roster_ = 0.0f;
    if (discovery_responder_) {
        discovery_responder_->Stop();
        discovery_responder_.reset();
    }
    LogEvent("Network disconnected");
}

void NetworkManager::UpdateDiscoveryPlayers() {
    if (discovery_responder_ && mode_ == NetMode::Host) {
        uint8_t count = dedicated_ ? 0 : 1;
        for (size_t i = 1; i < kMaxPlayers; ++i) {
            if (host_clients_[i].active) ++count;
        }
        tdm::discovery::Metadata meta;
        meta.name = GetServerName();
        meta.map = game::mp::map::ActiveMap()->id;
        meta.capacity = 8; // the LAN beacon only knows 8-slot rooms (discovery.cpp Valid)
        meta.players = count;
        meta.game_port = port_;
        discovery_responder_->SetMetadata(meta);
    }
}

std::string NetworkManager::GetServerName() const {
    if (!server_name_.empty()) return server_name_;
    return local_player_name_.empty() ? "BLACK TDM Server" : (local_player_name_ + "'s Server");
}

const char* NetworkManager::JoinRejectText(JoinReject reason) {
    switch (reason) {
    case JoinReject::Version: return "This server runs a different version of the game. Update to the latest release.";
    case JoinReject::Full: return "The server is full.";
    case JoinReject::Banned: return "You are banned from this server.";
    case JoinReject::Password: return "Wrong server password.";
    default: return "";
    }
}

void NetworkManager::SetMaxClients(uint8_t count) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    max_clients_ = std::clamp<uint8_t>(count, 1, kMaxPlayers - 1);
    UpdateDiscoveryPlayers();
}

void NetworkManager::SetBans(const std::vector<std::string>& addresses) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    bans_ = addresses;
}

std::vector<std::string> NetworkManager::GetBans() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return bans_;
}

std::string NetworkManager::GetClientAddress(uint8_t player_id) const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (mode_ != NetMode::Host || player_id == 0 || player_id >= kMaxPlayers || !host_clients_[player_id].active) return {};
    return AddressOnly(players_[player_id].endpoint_str);
}

std::string NetworkManager::BanPlayer(uint8_t player_id) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const std::string address = GetClientAddress(player_id);
    if (address.empty()) return {};
    if (std::find(bans_.begin(), bans_.end(), address) == bans_.end()) bans_.push_back(address);
    LOGI("NetworkManager: banned client %u (%s)", player_id, host_clients_[player_id].name.c_str());
    KickPlayer(player_id);
    return address;
}

bool NetworkManager::Unban(const std::string& address) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const auto before = bans_.size();
    std::erase(bans_, address);
    return bans_.size() != before;
}

void NetworkManager::SendServerMessage(uint8_t to, const std::string& text) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (mode_ != NetMode::Host || text.empty()) return;
    PacketChat pkt{};
    pkt.header.magic = kProtocolMagic;
    pkt.header.type = static_cast<uint8_t>(MsgType::Chat);
    pkt.header.player_id = 0;
    pkt.header.sequence = ++sequence_counter_;
    pkt.header.timestamp_ms = GetTimeMs();
    CopyField(pkt.message, text);
    const size_t size = sizeof(PacketHeader) + std::min(text.size(), sizeof(pkt.message) - 1) + 1;
    for (size_t i = 1; i < kMaxPlayers; ++i) {
        if (host_clients_[i].active && (to == 255 || to == i))
            SendPacket(&pkt, size, host_clients_[i].raw_addr, host_clients_[i].addr_len);
    }
    if (to == 255 && !dedicated_) AddChatMessage(0, "Server", text);
    LOGI("NetworkManager: server message to=%u text=%s", to, text.c_str());
}

bool NetworkManager::AdmitPacket(HostClient& client, bool chat) {
    // A client sends its state at 30 Hz, its input, acks, pings and shots: a
    // few hundred a second at most even while loading catches up.
    constexpr float kPacketRate = 400.0f, kPacketBurst = 800.0f;
    constexpr float kChatRate = 2.0f, kChatBurst = 5.0f;
    const auto now = std::chrono::steady_clock::now();
    if (client.refilled_at == std::chrono::steady_clock::time_point{}) {
        client.packet_tokens = kPacketBurst;
        client.chat_tokens = kChatBurst;
    } else {
        const float elapsed = std::chrono::duration<float>(now - client.refilled_at).count();
        client.packet_tokens = std::min(kPacketBurst, client.packet_tokens + elapsed * kPacketRate);
        client.chat_tokens = std::min(kChatBurst, client.chat_tokens + elapsed * kChatRate);
    }
    client.refilled_at = now;
    float& tokens = chat ? client.chat_tokens : client.packet_tokens;
    if (tokens < 1.0f) {
        if (++client.dropped <= 5 || client.dropped % 1000 == 0)
            LOGW("NetworkManager: client %u (%s) over the %s limit, dropped %u", client.id, client.name.c_str(),
                 chat ? "chat" : "packet", client.dropped);
        return false;
    }
    tokens -= 1.0f;
    return true;
}

bool NetworkManager::PasswordLocked(const std::string& address) {
    constexpr uint32_t kMaxPasswordFails = 5;
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(password_fails_, [&](const auto& e) { return now - e.second.since > std::chrono::minutes(1); });
    for (const auto& [ip, fails] : password_fails_)
        if (ip == address) return fails.count >= kMaxPasswordFails;
    return false;
}

void NetworkManager::NotePasswordFail(const std::string& address) {
    for (auto& [ip, fails] : password_fails_) {
        if (ip != address) continue;
        if (++fails.count == 5) LOGW("NetworkManager: %s locked out for a minute after 5 wrong passwords", address.c_str());
        return;
    }
    // full: the oldest entry goes, so a flood of addresses cannot switch the lockout off
    if (password_fails_.size() >= 1024) password_fails_.erase(password_fails_.begin());
    password_fails_.push_back({address, {1, std::chrono::steady_clock::now()}});
}

void NetworkManager::ReleaseClient(size_t id) {
    host_clients_[id] = HostClient{};
    players_[id] = RemotePlayer{};
    roster_dirty_ = true;
    UpdateDiscoveryPlayers();
    if (on_player_disconnect_) on_player_disconnect_(static_cast<uint8_t>(id));
}

void NetworkManager::BroadcastRoster() {
    PacketRoster roster{};
    roster.header.magic = kProtocolMagic;
    roster.header.type = static_cast<uint8_t>(MsgType::Roster);
    roster.header.player_id = 0;
    roster.header.sequence = ++sequence_counter_;
    roster.header.timestamp_ms = GetTimeMs();
    auto* mode = game::mp::ActiveMode();
    roster.team_mask = mode ? mode->GetTeamMask() : 0xAAu;
    for (size_t i = 0; i < kMaxPlayers; ++i) {
        const bool present = i == 0 ? (!dedicated_ && players_[0].active) : host_clients_[i].active;
        if (!present) continue;
        roster.present_mask |= static_cast<uint8_t>(1u << i);
        CopyField(roster.entries[i].name, i == 0 ? players_[0].name : host_clients_[i].name);
        roster.entries[i].ping_ms = static_cast<uint16_t>(std::clamp(players_[i].ping_ms, 0.0f, 9999.0f));
    }
    for (size_t i = 1; i < kMaxPlayers; ++i) {
        if (host_clients_[i].active) SendPacket(&roster, sizeof(roster), host_clients_[i].raw_addr, host_clients_[i].addr_len);
    }
}

void NetworkManager::SendJoinRefusal(JoinReject reason, void* addr, uint32_t addr_len) {
    PacketJoinAck ack{};
    ack.header.magic = kProtocolMagic;
    ack.header.type = static_cast<uint8_t>(MsgType::JoinAck);
    ack.header.sequence = ++sequence_counter_;
    ack.header.timestamp_ms = GetTimeMs();
    ack.assigned_id = 0; // a client before the reject field ignores an ack without a slot
    ack.max_players = static_cast<uint8_t>(kMaxPlayers);
    CopyField(ack.server_name, GetServerName());
    ack.flags = dedicated_ ? kJoinAckDedicated : 0;
    ack.version = kProtocolVersion;
    ack.reject = static_cast<uint8_t>(reason);
    SendPacket(&ack, sizeof(ack), addr, addr_len);
    // a refused client asks again twice a second until it gives up
    if (++refusals_logged_ <= 20 || refusals_logged_ % 100 == 0)
        LOGI("NetworkManager: refused a join from %s: %s",
             SockAddrToString(reinterpret_cast<const sockaddr*>(addr)).c_str(), JoinRejectText(reason));
}

void NetworkManager::HandleInfoRequest(void* addr, uint32_t addr_len) {
    // At most 50 answers a second, whoever asks.
    const uint32_t now = GetTimeMs();
    if (now - info_window_ms_ >= 1000) { info_window_ms_ = now; info_answers_ = 0; }
    if (++info_answers_ > 50) return;
    PacketInfo info{};
    info.header.magic = kProtocolMagic;
    info.header.type = static_cast<uint8_t>(MsgType::Info);
    info.header.sequence = ++sequence_counter_;
    info.header.timestamp_ms = now;
    info.version = kProtocolVersion;
    uint8_t count = dedicated_ ? 0 : 1;
    for (size_t i = 1; i < kMaxPlayers; ++i) if (host_clients_[i].active) ++count;
    info.players = count;
    info.max_players = static_cast<uint8_t>(max_clients_ + (dedicated_ ? 0 : 1));
    info.flags = static_cast<uint8_t>((dedicated_ ? kInfoDedicated : 0) | (password_.empty() ? 0 : kInfoPassword));
    CopyField(info.name, GetServerName());
    CopyField(info.map, game::mp::map::ActiveMap()->name);
    SendPacket(&info, sizeof(info), addr, addr_len);
}

void NetworkManager::KickPlayer(uint8_t player_id) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (mode_ != NetMode::Host || player_id == 0 || player_id >= kMaxPlayers) return;
    if (!host_clients_[player_id].active) return;

    // Send a disconnect packet to the kicked player
    PacketHeader disc{};
    disc.magic = kProtocolMagic;
    disc.type = static_cast<uint8_t>(MsgType::Disconnect);
    disc.player_id = player_id;
    disc.sequence = ++sequence_counter_;
    disc.timestamp_ms = GetTimeMs();
    SendPacket(&disc, sizeof(disc), host_clients_[player_id].raw_addr, host_clients_[player_id].addr_len);

    std::string kicked_name = players_[player_id].name.empty() ? ("Player " + std::to_string(player_id)) : players_[player_id].name;
    LogEvent("Kicked " + kicked_name);
    LOGI("NetworkManager: Host kicked player %u: %s", player_id, DescribeLeave(player_id).c_str());
    ReleaseClient(player_id);
}

void NetworkManager::RestartServer() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (mode_ != NetMode::Host) return;
    const uint16_t current_port = port_;
    const bool dedicated = dedicated_;
    for (size_t i = 1; i < kMaxPlayers; ++i) {
        if (host_clients_[i].active) {
            KickPlayer(static_cast<uint8_t>(i));
        }
    }
    Disconnect();
    StartHost(current_port, dedicated);
    LogEvent("Server restarted on port " + std::to_string(current_port));
}

bool NetworkManager::SendPacket(const void* data, size_t size, void* dest_addr, uint32_t addr_len) {
    if (socket_fd_ < 0 || !data || size == 0 || !dest_addr || addr_len == 0) return false;
    const ssize_t sent = client_transport_ ? (client_transport_->Send(data,size) ? ssize_t(size) : -1) : sendto(socket_fd_, reinterpret_cast<const char*>(data), size, 0,
                                reinterpret_cast<const sockaddr*>(dest_addr), addr_len);
    if (sent > 0) {
        tx_packets_.fetch_add(1, std::memory_order_relaxed);
        tx_bytes_.fetch_add(static_cast<uint64_t>(sent), std::memory_order_relaxed);
    }
    return sent == static_cast<ssize_t>(size);
}

void NetworkManager::LogEvent(const std::string& msg) {
    event_logs_.push_back(msg);
    if (event_logs_.size() > 50) {
        event_logs_.erase(event_logs_.begin());
    }
}

// Co-op. The host can send to every client or one joined peer; clients send to host.
void NetworkManager::BroadcastCoop(const void* data, size_t size) {
    if (mode_ != NetMode::Host) return;
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    for (size_t i = 1; i < kMaxPlayers; ++i) {
        if (host_clients_[i].active) {
            SendPacket(data, size, host_clients_[i].raw_addr, host_clients_[i].addr_len);
        }
    }
}

bool NetworkManager::SendCoopToHost(const void* data, size_t size) {
    if (mode_ != NetMode::Client || !server_sockaddr_) return false;
    return SendPacket(data, size, server_sockaddr_, server_socklen_);
}

bool NetworkManager::SendCoopToPlayer(uint8_t player_id, const void* data, size_t size) {
    if (mode_ != NetMode::Host || player_id == 0 || player_id >= kMaxPlayers || !data || size == 0) return false;
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    auto& client = host_clients_[player_id];
    if (!client.active || client.id != player_id || client.addr_len == 0) return false;
    return SendPacket(data, size, client.raw_addr, client.addr_len);
}

uint8_t NetworkManager::GetPresentMask() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    uint8_t mask = 0;
    for (size_t i = 0; i < kMaxPlayers; ++i) {
        if (players_[i].active) mask |= static_cast<uint8_t>(1u << i);
    }
    return mask;
}

std::vector<std::string> NetworkManager::GetEventLogs() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return event_logs_;
}

std::vector<ChatMessage> NetworkManager::GetChatMessages() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return chat_messages_;
}

void NetworkManager::AddChatMessage(uint8_t sender_id, const std::string& name, const std::string& msg, bool is_local, bool is_team) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    ChatMessage entry;
    entry.sender_id = sender_id;
    entry.sender_name = name;

    std::string clean_msg = msg;
    bool team_flag = is_team;
    if (clean_msg.rfind("[TEAM] ", 0) == 0) {
        team_flag = true;
        clean_msg = clean_msg.substr(7);
    }

    entry.message = std::move(clean_msg);
    entry.timestamp_ms = GetTimeMs();
    entry.is_local = is_local;
    entry.is_team = team_flag;
    chat_messages_.push_back(std::move(entry));
    if (chat_messages_.size() > 100) {
        chat_messages_.erase(chat_messages_.begin());
    }
}

bool NetworkManager::GetPlayerState(uint8_t player_id, PlayerSample* out) const {
    if (!out || player_id >= kMaxPlayers) return false;
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const RemotePlayer& player = players_[player_id];
    if (!player.active) return false;
    out->has_state = player.has_state;
    out->state = player.state;
    out->shot_sequence = player.shot_sequence;
    std::memcpy(out->shot_origin, player.shot_origin, sizeof(out->shot_origin));
    std::memcpy(out->shot_direction, player.shot_direction, sizeof(out->shot_direction));
    out->just_fired = player.just_fired;
    return true;
}

std::vector<RemotePlayer> NetworkManager::GetPlayers() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    std::vector<RemotePlayer> result;
    for (size_t i = 0; i < kMaxPlayers; ++i) {
        if (players_[i].active) {
            result.push_back(players_[i]);
        }
    }
    return result;
}

void NetworkManager::Update(float dt) {
    if (mode_ == NetMode::Offline) return;

    {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        for (auto& p : players_) {
            if (p.active) {
                p.interp_alpha = std::min(1.0f, p.interp_alpha + dt * 30.0f);
                p.shot_flash_left = std::max(0.0f, p.shot_flash_left - dt);
                p.just_fired = p.shot_flash_left > 0.0f;
            }
        }
    }

    ProcessIncomingPackets();
    CheckTimeouts();

    if (mode_ == NetMode::Host && (time_since_last_stats_ += dt) >= 60.0f) {
        time_since_last_stats_ = 0.0f;
        LogHostStats();
    }

    if (mode_ == NetMode::Host) {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        time_since_last_roster_ += dt;
        if (roster_dirty_ || time_since_last_roster_ >= 1.0f) {
            // The host measures each client's ping itself: it asks with its
            // own clock and the client echoes it back (the Pong below).
            if (time_since_last_roster_ >= 1.0f) {
                PacketHeader ping{};
                ping.magic = kProtocolMagic;
                ping.type = static_cast<uint8_t>(MsgType::Ping);
                ping.player_id = 0;
                ping.sequence = ++sequence_counter_;
                ping.timestamp_ms = GetTimeMs();
                for (size_t i = 1; i < kMaxPlayers; ++i) {
                    if (host_clients_[i].active) SendPacket(&ping, sizeof(ping), host_clients_[i].raw_addr, host_clients_[i].addr_len);
                }
            }
            roster_dirty_ = false;
            time_since_last_roster_ = 0.0f;
            BroadcastRoster();
        }
    }

    // A client that has not been given an id yet keeps asking. The join
    // request is a datagram: if the host was not up yet, or the answer was
    // lost, the request has to be sent again.
    if (mode_ == NetMode::Client && local_player_id_ == 255) {
        time_since_last_join_ += dt;
        if (time_since_last_join_ >= 0.5f) {
            time_since_last_join_ = 0.0f;
            SendJoinRequest();
        }
    }

    time_since_last_ping_ += dt;
    if (time_since_last_ping_ >= 1.0f) {
        time_since_last_ping_ = 0.0f;
        if (mode_ == NetMode::Client && IsConnected()) {
            PacketHeader ping{};
            ping.magic = kProtocolMagic;
            ping.type = static_cast<uint8_t>(MsgType::Ping);
            ping.player_id = local_player_id_;
            ping.sequence = ++sequence_counter_;
            ping.timestamp_ms = GetTimeMs();
            SendPacket(&ping, sizeof(ping), server_sockaddr_, server_socklen_);
        }
    }
}

// Once a minute on a host: who is in, from where, for how long, how fresh
// their traffic is, and the transport's totals. One line, for the logs that
// are read after a session.
void NetworkManager::LogHostStats() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    unsigned count = 0;
    std::string clients;
    for (size_t i = 1; i < kMaxPlayers; ++i) {
        const auto& c = host_clients_[i];
        if (!c.active) continue;
        ++count;
        const auto age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - c.last_seen).count();
        const auto session_s = std::chrono::duration_cast<std::chrono::seconds>(now - c.joined_at).count();
        char entry[192];
        std::snprintf(entry, sizeof(entry), "%s%zu:%s@%s:session=%llds:last=%lldms:rx=%llu:ping=%.0f", clients.empty() ? "" : " ",
                      i, c.name.c_str(), players_[i].endpoint_str.c_str(), static_cast<long long>(session_s),
                      static_cast<long long>(age_ms), static_cast<unsigned long long>(c.rx_packets), players_[i].ping_ms);
        clients += entry;
    }
    LOGI("NetworkManager: stats players=%u rx_packets=%llu rx_bytes=%llu tx_packets=%llu tx_bytes=%llu clients=[%s]",
         count, static_cast<unsigned long long>(rx_packets_.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(rx_bytes_.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(tx_packets_.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(tx_bytes_.load(std::memory_order_relaxed)), clients.c_str());
}

std::string NetworkManager::DescribeLeave(size_t id) const {
    const auto session_s = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() -
                                                                            host_clients_[id].joined_at).count();
    return host_clients_[id].name + " (" + players_[id].endpoint_str + "), session " + std::to_string(session_s) + " s";
}

void NetworkManager::StartNetThread() {
    if (client_transport_) return;
    if (net_running_.exchange(true)) return;
    net_thread_ = std::thread(&NetworkManager::NetThreadMain, this);
}

void NetworkManager::StopNetThread() {
    net_running_.store(false, std::memory_order_release);
    if (net_thread_.joinable() && net_thread_.get_id() != std::this_thread::get_id()) net_thread_.join();
    std::lock_guard<std::mutex> lock(queue_mutex_);
    queue_.clear();
}

void NetworkManager::NetThreadMain() {
    uint8_t buffer[2048];
    while (net_running_.load(std::memory_order_acquire)) {
        const int fd = socket_fd_;
        if (fd < 0) break;
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(fd, &readable);
        timeval wait{0, 2000}; // 2 ms: the thread also notices a stop that soon
        const int ready = select(fd + 1, &readable, nullptr, nullptr, &wait);
        if (ready < 0) std::this_thread::sleep_for(std::chrono::milliseconds(2)); // an error returns at once
        if (ready <= 0) continue;
        while (net_running_.load(std::memory_order_acquire)) {
            sockaddr_storage from{};
            socklen_t from_len = sizeof(from);
            const int bytes = recvfrom(fd, reinterpret_cast<char*>(buffer), sizeof(buffer), 0,
                                       reinterpret_cast<sockaddr*>(&from), &from_len);
            if (bytes <= 0) break;
            rx_packets_.fetch_add(1, std::memory_order_relaxed);
            rx_bytes_.fetch_add(static_cast<uint64_t>(bytes), std::memory_order_relaxed);
            if (size_t(bytes) < sizeof(PacketHeader)) continue;
            const auto* hdr = reinterpret_cast<const PacketHeader*>(buffer);
            if (hdr->magic != kProtocolMagic) continue;
            const auto type = static_cast<MsgType>(hdr->type);
            const bool now = type == MsgType::Ping || type == MsgType::Pong || type == MsgType::StateUpdate ||
                             type == MsgType::Shoot;
            if (now) {
                // Never wait for the frame's lock: when it is busy the packet
                // takes the queue, so the thread cannot stall a Disconnect.
                std::unique_lock<std::recursive_mutex> lock(mutex_, std::try_to_lock);
                if (lock.owns_lock()) {
                    HandlePacket(buffer, static_cast<size_t>(bytes), &from, from_len);
                    continue;
                }
            }
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (queue_.size() >= 4096) continue; // a frame that never comes: drop rather than grow
            QueuedPacket packet;
            packet.data.assign(buffer, buffer + bytes);
            std::memcpy(packet.addr, &from, std::min<size_t>(from_len, sizeof(packet.addr)));
            packet.addr_len = from_len;
            queue_.push_back(std::move(packet));
        }
    }
}

void NetworkManager::ProcessIncomingPackets() {
    if (socket_fd_ < 0) return;
    if (client_transport_) {
        std::vector<uint8_t> packet;
        for (unsigned n=0;n<128 && socket_fd_>=0 && client_transport_->Receive(packet);++n) {
            if(packet.empty()||packet.size()>2048) continue;
            rx_packets_.fetch_add(1,std::memory_order_relaxed);
            rx_bytes_.fetch_add(packet.size(),std::memory_order_relaxed);
            HandlePacket(packet.data(),packet.size(),server_sockaddr_,server_socklen_);
        }
        return;
    }
    if (net_running_.load(std::memory_order_acquire)) {
        std::deque<QueuedPacket> pending;
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            pending.swap(queue_);
        }
        const int socket = socket_fd_;
        for (auto& packet : pending) {
            // a packet that disconnected (a refusal, the server's Disconnect) ends the batch:
            // the rest belongs to the session that just closed
            if (socket_fd_ != socket || mode_ == NetMode::Offline) break;
            HandlePacket(packet.data.data(), packet.data.size(), packet.addr, packet.addr_len);
        }
        return;
    }

    uint8_t buffer[2048];
    sockaddr_storage sender_addr{};

    while (true) {
        socklen_t sender_len = sizeof(sender_addr);
        int bytes = recvfrom(socket_fd_, reinterpret_cast<char*>(buffer), sizeof(buffer), 0,
                             reinterpret_cast<sockaddr*>(&sender_addr), &sender_len);
        if (bytes <= 0) break; // No more data (non-blocking)
        rx_packets_.fetch_add(1, std::memory_order_relaxed);
        rx_bytes_.fetch_add(static_cast<uint64_t>(bytes), std::memory_order_relaxed);

        HandlePacket(buffer, static_cast<size_t>(bytes), &sender_addr, sender_len);
    }
}

void NetworkManager::HandlePacket(const uint8_t* data, size_t size, void* sender_addr, uint32_t addr_len) {
    if (size < sizeof(PacketHeader)) return;

    const auto* hdr = reinterpret_cast<const PacketHeader*>(data);
    if (hdr->magic != kProtocolMagic) return;

    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const auto* sa = reinterpret_cast<const sockaddr*>(sender_addr);

    MsgType type = static_cast<MsgType>(hdr->type);

    if (mode_ == NetMode::Host) {
        // HOST PACKET HANDLING
        if (type == MsgType::CoopReady || type == MsgType::CoopAck ||
            type == MsgType::CoopCommand || type == MsgType::CoopInput) {
            if (!coop_handler_) return;
            // A guest is identified by its registered endpoint, never by the
            // player_id in the packet. This is especially important for input:
            // a client must not be able to submit commands as another player.
            uint8_t sender_id = 0;
            bool known = false;
            for (size_t i = 1; i < kMaxPlayers; ++i) {
                const auto& client = host_clients_[i];
                if (!client.active || addr_len != client.addr_len ||
                    !SockAddrEqual(sa, reinterpret_cast<const sockaddr*>(client.raw_addr))) continue;
                if (client.id != i) return;
                sender_id = client.id;
                known = true;
                break;
            }
            if (!known) return;
            if (!AdmitPacket(host_clients_[sender_id], false)) return;
            // Any packet of the peer says it is there, not only the ping
            // and the state: in a mission the co-op packets are most of
            // what a guest sends.
            host_clients_[sender_id].last_seen = std::chrono::steady_clock::now();
            players_[sender_id].last_seen = host_clients_[sender_id].last_seen;
            if (type == MsgType::CoopReady) {
                coop_handler_->OnCoopReady(sender_id, data + sizeof(PacketHeader), size - sizeof(PacketHeader));
            } else if (type == MsgType::CoopCommand) {
                coop_handler_->OnCoopCommand(sender_id, data + sizeof(PacketHeader), size - sizeof(PacketHeader));
            } else if (type == MsgType::CoopAck) {
                coop_handler_->OnCoopAck(sender_id, data + sizeof(PacketHeader), size - sizeof(PacketHeader));
            } else {
                coop_handler_->OnCoopInput(sender_id, data + sizeof(PacketHeader), size - sizeof(PacketHeader));
            }
            return;
        }

        if (type == MsgType::InfoRequest) {
            if (size >= sizeof(PacketInfoRequest)) HandleInfoRequest(sender_addr, addr_len);
            return;
        }

        if (type == MsgType::JoinRequest) {
            if (size < offsetof(PacketJoinRequest, version)) return;
            // Clients ask twice a second while they wait; more than this, from
            // everyone together, is a flood and gets no answer at all.
            {
                // per address first (a waiting client asks twice a second), so one
                // sender cannot spend everyone's budget; then a cap for all together
                const uint32_t now = GetTimeMs();
                if (now - join_window_ms_ >= 1000) { join_window_ms_ = now; join_requests_ = 0; join_by_address_.clear(); }
                const std::string from = AddressOnly(SockAddrToString(sa));
                if (++join_by_address_[from] > 4) return;
                if (join_by_address_.size() > 256 || ++join_requests_ > 40) return;
            }
            const auto* req = reinterpret_cast<const PacketJoinRequest*>(data);
            // A request before the protocol had a version stops at the name.
            const bool versioned = size >= sizeof(PacketJoinRequest);
            const uint16_t version = versioned ? req->version : 0;
            if (version != kProtocolVersion) { SendJoinRefusal(JoinReject::Version, sender_addr, addr_len); return; }
            const std::string address = AddressOnly(SockAddrToString(sa));
            if (std::find(bans_.begin(), bans_.end(), address) != bans_.end()) {
                SendJoinRefusal(JoinReject::Banned, sender_addr, addr_len);
                return;
            }
            if (!password_.empty()) {
                if (PasswordLocked(address)) return; // guessing: no answer until the minute is over
                if (FieldString(req->password, sizeof(req->password)) != password_) {
                    NotePasswordFail(address);
                    SendJoinRefusal(JoinReject::Password, sender_addr, addr_len);
                    return;
                }
            }

            // Find existing or free slot for client
            int assigned_slot = -1;
            bool same_endpoint = false;
            for (size_t i = 1; i < kMaxPlayers; ++i) {
                if (host_clients_[i].active && SockAddrEqual(sa, reinterpret_cast<const sockaddr*>(host_clients_[i].raw_addr))) {
                    assigned_slot = static_cast<int>(i);
                    same_endpoint = true;
                    break;
                }
            }
            if (assigned_slot < 0) {
                for (size_t i = 1; i <= max_clients_ && i < kMaxPlayers; ++i) {
                    if (!host_clients_[i].active) {
                        assigned_slot = static_cast<int>(i);
                        break;
                    }
                }
            }
            if (assigned_slot < 0) { SendJoinRefusal(JoinReject::Full, sender_addr, addr_len); return; }

            if (assigned_slot > 0) {
                auto* mode = game::mp::ActiveMode();
                if (!same_endpoint && team_balance_.load(std::memory_order_relaxed) && mode && mode->IsTeamBased()) {
                    uint8_t active_mask = 0;
                    if (!dedicated_ && players_[0].active) active_mask |= 1u;
                    for (size_t i = 1; i < kMaxPlayers; ++i) {
                        if (host_clients_[i].active) active_mask |= static_cast<uint8_t>(1u << i);
                    }
                    mode->AssignTeamByOccupancy(static_cast<uint8_t>(assigned_slot), active_mask);
                }
                auto& client = host_clients_[assigned_slot];
                client.active = true;
                client.id = static_cast<uint8_t>(assigned_slot);
                // the name reaches every scoreboard, killfeed and log
                const std::string requested = CleanChat(req->player_name, sizeof(req->player_name));
                // A client that joins again from the same endpoint without a name
                // (the direct launch rejoins after the level loads) keeps its name.
                if (!requested.empty()) client.name = requested;
                else if (!same_endpoint || client.name.empty()) client.name = "Player " + std::to_string(assigned_slot + 1);
                join_count_[assigned_slot].fetch_add(1, std::memory_order_acq_rel);
                std::memcpy(client.raw_addr, sender_addr, addr_len);
                client.addr_len = addr_len;
                client.last_seen = std::chrono::steady_clock::now();
                if (!same_endpoint) {
                    client.joined_at = client.last_seen;
                    client.rx_packets = 0;
                }

                auto& player = players_[assigned_slot];
                const bool new_player = !player.active;
                player.active = true;
                player.id = client.id;
                player.name = client.name;
                player.endpoint_str = SockAddrToString(sa);
                player.last_seen = client.last_seen;
                if (new_player || same_endpoint) {
                    player.has_state = false;
                    player.state = PlayerStateData{};
                    player.state.health = 100.0f;
                    player.has_state_sequence = false;
                    player.last_state_sequence = 0;
                    player.last_state_timestamp_ms = 0;
                }

                // Send Join Ack
                PacketJoinAck ack{};
                ack.header.magic = kProtocolMagic;
                ack.header.type = static_cast<uint8_t>(MsgType::JoinAck);
                ack.header.player_id = 0;
                ack.header.sequence = ++sequence_counter_;
                ack.header.timestamp_ms = GetTimeMs();
                ack.assigned_id = client.id;
                ack.max_players = static_cast<uint8_t>(kMaxPlayers);
                CopyField(ack.server_name, GetServerName());
                ack.flags = dedicated_ ? kJoinAckDedicated : 0;
                ack.version = kProtocolVersion;
                ack.reject = static_cast<uint8_t>(JoinReject::None);
                ack.team_mask = mode ? mode->GetTeamMask() : 0xAAu;

                SendPacket(&ack, sizeof(ack), sender_addr, addr_len);
                roster_dirty_.store(true, std::memory_order_release);

                LogEvent(client.name + " joined from " + player.endpoint_str);
                LOGI("NetworkManager: Client %u (%s) joined from %s%s", client.id, client.name.c_str(),
                     player.endpoint_str.c_str(), same_endpoint ? " (rejoin)" : "");
                UpdateDiscoveryPlayers();
            }
            return;
        }

        // Validate client
        uint8_t sender_id = hdr->player_id;
        if (sender_id >= kMaxPlayers || !host_clients_[sender_id].active) return;
        if (addr_len != host_clients_[sender_id].addr_len ||
            !SockAddrEqual(sa, reinterpret_cast<const sockaddr*>(host_clients_[sender_id].raw_addr))) return;
        if (!AdmitPacket(host_clients_[sender_id], false)) return;
        if (type == MsgType::Chat && !AdmitPacket(host_clients_[sender_id], true)) return;
        host_clients_[sender_id].last_seen = std::chrono::steady_clock::now();
        ++host_clients_[sender_id].rx_packets;
        players_[sender_id].last_seen = host_clients_[sender_id].last_seen;

        if (type == MsgType::Ping) {
            PacketHeader pong{};
            pong.magic = kProtocolMagic;
            pong.type = static_cast<uint8_t>(MsgType::Pong);
            pong.player_id = 0;
            pong.sequence = hdr->sequence;
            pong.timestamp_ms = hdr->timestamp_ms;
            SendPacket(&pong, sizeof(pong), sender_addr, addr_len);
            return;
        }

        if (type == MsgType::Pong) {
            // the echo of the host's own ping: its clock, so the client cannot make it up
            const uint32_t now = GetTimeMs();
            const uint32_t rtt = now - hdr->timestamp_ms;
            if (rtt < 10000) {
                float& ping = players_[sender_id].ping_ms;
                ping = ping <= 0.0f ? static_cast<float>(rtt) : ping * 0.7f + static_cast<float>(rtt) * 0.3f;
            }
            return;
        }

        if (type == MsgType::StateUpdate) {
            if (size < sizeof(PacketState)) return;
            const auto* st = reinterpret_cast<const PacketState*>(data);
            if (!IsFiniteState(st->state)) return;

            auto& sender_player = players_[sender_id];
            if (sender_player.has_state_sequence) {
                if (!IsSequence16After(hdr->sequence, sender_player.last_state_sequence) &&
                    hdr->timestamp_ms <= sender_player.last_state_timestamp_ms) {
                    return; // Stale or out-of-order state packet, discard to prevent rubber-banding
                }
            }
            sender_player.last_state_sequence = hdr->sequence;
            sender_player.last_state_timestamp_ms = hdr->timestamp_ms;
            sender_player.has_state_sequence = true;

            // Interpolation buffer update
            ReceivePosition(sender_player, st->state.pos);

            // The host owns the life of a player: a client does not get to
            // report its own health.
            const float authoritative_health = self_reported_health_.load(std::memory_order_relaxed)
                                                   ? st->state.health
                                                   : sender_player.state.health;
            sender_player.state = st->state;
            sender_player.state.health = authoritative_health;

            // Replicate the authoritative life to the other clients. The
            // sender is not sent its own state back: its movement is its
            // own, and the life the echo carried is the one the host gave
            // it at the join, which nothing on the host changes.
            PacketState authoritative = *st;
            authoritative.state.health = sender_player.state.health;
            for (size_t i = 1; i < kMaxPlayers; ++i) {
                if (i != sender_id && host_clients_[i].active) {
                    SendPacket(&authoritative, sizeof(authoritative), host_clients_[i].raw_addr, host_clients_[i].addr_len);
                }
            }
            return;
        }

        if (type == MsgType::Shoot) {
            if (size < sizeof(PacketShoot)) return;
            const auto* shot = reinterpret_cast<const PacketShoot*>(data);
            if (!IsSaneShot(*shot)) {
                if (++dropped_shots_ <= 5 || dropped_shots_ % 100 == 0)
                    LOGW("NetworkManager: dropped a malformed shot from client %u (%u so far)", sender_id, dropped_shots_);
                return;
            }
            players_[sender_id].shot_sequence = hdr->sequence;
            std::memcpy(players_[sender_id].shot_origin, shot->origin, sizeof(shot->origin));
            std::memcpy(players_[sender_id].shot_direction, shot->dir, sizeof(shot->dir));
            players_[sender_id].just_fired = true;
            players_[sender_id].shot_flash_left = 0.12f;
            // Broadcast the shot to the other clients as the host rebuilt it,
            // not the sender's bytes: the fields it checked, the sender's id.
            PacketShoot relay = *shot;
            relay.header.player_id = sender_id;
            for (size_t i = 1; i < kMaxPlayers; ++i) {
                if (i != sender_id && host_clients_[i].active) {
                    SendPacket(&relay, sizeof(relay), host_clients_[i].raw_addr, host_clients_[i].addr_len);
                }
            }
            return;
        }

        if (type == MsgType::Disconnect) {
            LogEvent(players_[sender_id].name + " disconnected");
            LOGI("NetworkManager: Client %u left: %s", sender_id, DescribeLeave(sender_id).c_str());
            ReleaseClient(sender_id);
            return;
        }

        if (type == MsgType::Chat) {
            if (size < sizeof(PacketHeader) + 1) return;
            const auto* chat = reinterpret_cast<const PacketChat*>(data);
            const size_t max_msg = std::min(sizeof(chat->message), size - sizeof(PacketHeader));
            const std::string text = CleanChat(chat->message, max_msg);
            if (text.empty()) return;
            const std::string sender_name = players_[sender_id].name.empty() ? ("Player " + std::to_string(sender_id + 1)) : players_[sender_id].name;
            const bool is_team = (text.rfind("[TEAM] ", 0) == 0);
            LOGI("NetworkManager: chat from=%u (%s) team=%d text=%s", sender_id, sender_name.c_str(), is_team ? 1 : 0,
                 text.c_str());
            auto* active_mode = game::mp::ActiveMode();
            const bool team_based = active_mode && active_mode->IsTeamBased();

            if (!is_team || !team_based || active_mode->IsTeammate(sender_id, local_player_id_)) {
                LogEvent(sender_name + (is_team ? " (Team): " : ": ") + text);
                AddChatMessage(sender_id, sender_name, text, false, is_team);
            }

            // Forward the cleaned line, rebuilt by the host: ended inside the
            // field, the sender's own id in the header.
            PacketChat relay{};
            relay.header = chat->header;
            relay.header.player_id = sender_id;
            std::memcpy(relay.message, text.data(), std::min(text.size(), sizeof(relay.message) - 1));
            const size_t relay_size = sizeof(PacketHeader) + std::min(text.size(), sizeof(relay.message) - 1) + 1;
            for (size_t i = 1; i < kMaxPlayers; ++i) {
                if (i != sender_id && host_clients_[i].active) {
                    if (is_team && team_based && !active_mode->IsTeammate(sender_id, static_cast<uint8_t>(i))) {
                        continue; // Do not deliver team chat to opponent faction
                    }
                    SendPacket(&relay, relay_size, host_clients_[i].raw_addr, host_clients_[i].addr_len);
                }
            }
            return;
        }

    } else if (mode_ == NetMode::Client) {
        // CLIENT PACKET HANDLING
        if (!server_sockaddr_ || !SockAddrEqual(sa, reinterpret_cast<const sockaddr*>(server_sockaddr_))) return;
        // Any packet of the host says it is there: the room, the snapshot
        // and the events come much more often than its state.
        players_[0].last_seen = std::chrono::steady_clock::now();
        host_last_seen_ = players_[0].last_seen;
        if (type == MsgType::CoopRoom || type == MsgType::CoopSnapshot || type == MsgType::CoopEvent ||
            type == MsgType::CoopInputAccepted || type == MsgType::CoopPose || type == MsgType::CoopWorld) {
            if (!coop_handler_) return;
            if (type == MsgType::CoopRoom) {
                coop_handler_->OnCoopRoom(data + sizeof(PacketHeader), size - sizeof(PacketHeader));
            } else if (type == MsgType::CoopSnapshot) {
                coop_handler_->OnCoopSnapshot(data + sizeof(PacketHeader), size - sizeof(PacketHeader));
            } else if (type == MsgType::CoopEvent) {
                coop_handler_->OnCoopEvent(data + sizeof(PacketHeader), size - sizeof(PacketHeader));
            } else if (type == MsgType::CoopInputAccepted) {
                coop_handler_->OnCoopInputAccepted(data + sizeof(PacketHeader), size - sizeof(PacketHeader));
            } else if (type == MsgType::CoopWorld) {
                coop_handler_->OnCoopWorld(data + sizeof(PacketHeader), size - sizeof(PacketHeader));
            } else {
                coop_handler_->OnCoopPose(data + sizeof(PacketHeader), size - sizeof(PacketHeader));
            }
            return;
        }
        if (type == MsgType::JoinAck) {
            if (size < offsetof(PacketJoinAck, flags)) return;
            const auto* ack = reinterpret_cast<const PacketJoinAck*>(data);
            host_is_dedicated_ = size > offsetof(PacketJoinAck, flags) && (ack->flags & kJoinAckDedicated);
            if (size > offsetof(PacketJoinAck, reject) && ack->reject != static_cast<uint8_t>(JoinReject::None)) {
                if (local_player_id_ != 255) return; // a late answer to an earlier request
                join_reject_ = ack->reject <= static_cast<uint8_t>(JoinReject::Password)
                                   ? static_cast<JoinReject>(ack->reject) : JoinReject::Version;
                LOGW("NetworkManager: %s:%u refused the join (server version %u, ours %u): %s", host_ip_.c_str(), port_,
                     ack->version, kProtocolVersion, JoinRejectText(join_reject_));
                LogEvent(std::string("Join refused: ") + JoinRejectText(join_reject_));
                Disconnect();
                return;
            }
            if (ack->assigned_id == 0 || ack->assigned_id >= kMaxPlayers) return;
            if (size >= sizeof(PacketJoinAck)) {
                if (auto* mode = game::mp::ActiveMode()) mode->ApplyTeamMask(ack->team_mask);
            }
            local_player_id_ = ack->assigned_id;
            auto& local_player = players_[local_player_id_];
            local_player.active = true;
            local_player.id = local_player_id_;
            local_player.name = local_player_name_;
            local_player.endpoint_str = host_ip_ + ":" + std::to_string(port_);
            local_player.last_seen = std::chrono::steady_clock::now();
            if (local_player.state.health <= 0.0f) local_player.state.health = 100.0f;
            LogEvent("Connected! Assigned Player ID: " + std::to_string(local_player_id_));
            LOGI("NetworkManager: Joined as player ID %u", local_player_id_);
            return;
        }

        if (type == MsgType::Pong) {
            uint32_t now = GetTimeMs();
            if (now >= hdr->timestamp_ms) {
                // smoothed like the host's measure of us, so both rows of the scoreboard agree
                const float sample = static_cast<float>(now - hdr->timestamp_ms);
                current_ping_ms_ = current_ping_ms_ <= 0.0f ? sample : current_ping_ms_ * 0.7f + sample * 0.3f;
            }
            return;
        }

        if (type == MsgType::Disconnect) {
            // a kick, or the server going down: leave now instead of waiting for the timeout
            if (!IsConnected() || hdr->player_id != local_player_id_) return;
            LOGW("NetworkManager: the server closed the connection (kicked, banned or shutting down)");
            LogEvent("Disconnected by the server");
            Disconnect();
            if (on_player_disconnect_) on_player_disconnect_(0);
            return;
        }

        if (type == MsgType::Ping) {
            // the host measures our ping: its clock goes back untouched
            if (!IsConnected()) return;
            PacketHeader pong{};
            pong.magic = kProtocolMagic;
            pong.type = static_cast<uint8_t>(MsgType::Pong);
            pong.player_id = local_player_id_;
            pong.sequence = hdr->sequence;
            pong.timestamp_ms = hdr->timestamp_ms;
            SendPacket(&pong, sizeof(pong), server_sockaddr_, server_socklen_);
            return;
        }

        if (type == MsgType::Roster) {
            if (size < offsetof(PacketRoster, team_mask) || !IsConnected()) return;
            const auto* roster = reinterpret_cast<const PacketRoster*>(data);
            if (size >= sizeof(PacketRoster)) {
                if (auto* mode = game::mp::ActiveMode()) mode->ApplyTeamMask(roster->team_mask);
            }
            for (size_t i = 0; i < kMaxPlayers; ++i) {
                auto& player = players_[i];
                if (i == local_player_id_) {
                    player.ping_ms = current_ping_ms_;
                    continue;
                }
                if (roster->present_mask & (1u << i)) {
                    roster_missing_[i] = 0;
                    // A player who has sent no state yet stays out until it
                    // does: a body is made for every active slot.
                    if (!player.active) continue;
                    const std::string name = CleanChat(roster->entries[i].name, sizeof(roster->entries[i].name));
                    if (!name.empty()) player.name = name;
                    player.ping_ms = roster->entries[i].ping_ms;
                } else if (player.active && ++roster_missing_[i] >= 2) {
                    // gone from the host: without this its body stayed in the
                    // level, frozen where it was, until the client left too
                    LOGI("NetworkManager: player %zu (%s) left the session", i, player.name.c_str());
                    LogEvent(player.name + " left");
                    player = RemotePlayer{};
                    roster_missing_[i] = 0;
                }
            }
            return;
        }

        if (type == MsgType::StateUpdate) {
            if (size < sizeof(PacketState)) return;
            const auto* st = reinterpret_cast<const PacketState*>(data);
            uint8_t pid = st->header.player_id;
            if (!IsFiniteState(st->state)) return;
            if (pid < kMaxPlayers && pid == local_player_id_) {
                // Server echo: accept only the authoritative health; the
                // local movement state is the client's own.
                players_[pid].state.health = st->state.health;
            } else if (pid < kMaxPlayers) {
                auto& player = players_[pid];
                if (player.has_state_sequence) {
                    if (!IsSequence16After(hdr->sequence, player.last_state_sequence) &&
                        hdr->timestamp_ms <= player.last_state_timestamp_ms) {
                        return; // Stale or out-of-order state packet, discard to prevent rubber-banding
                    }
                }
                player.last_state_sequence = hdr->sequence;
                player.last_state_timestamp_ms = hdr->timestamp_ms;
                player.has_state_sequence = true;

                player.active = true;
                player.id = pid;
                if (player.name.empty()) {
                    player.name = (pid == 0) ? "Host" : ("Player " + std::to_string(pid + 1));
                }

                // Interpolation buffer update
                ReceivePosition(player, st->state.pos);

                player.state = st->state;
                player.last_seen = std::chrono::steady_clock::now();
            }
            return;
        }

        if (type == MsgType::Shoot) {
            if (size < sizeof(PacketShoot)) return;
            uint8_t pid = hdr->player_id;
            if (pid < kMaxPlayers && pid != local_player_id_) {
                players_[pid].shot_sequence = hdr->sequence;
                const auto* shot = reinterpret_cast<const PacketShoot*>(data);
                std::memcpy(players_[pid].shot_origin, shot->origin, sizeof(shot->origin));
                std::memcpy(players_[pid].shot_direction, shot->dir, sizeof(shot->dir));
                players_[pid].just_fired = true;
                players_[pid].shot_flash_left = 0.12f;
            }
            return;
        }

        if (type == MsgType::Chat) {
            if (size < sizeof(PacketHeader) + 1) return;
            const auto* chat = reinterpret_cast<const PacketChat*>(data);
            const size_t max_msg = std::min(sizeof(chat->message), size - sizeof(PacketHeader));
            const std::string text = FieldString(chat->message, max_msg);
            const bool is_team = (text.rfind("[TEAM] ", 0) == 0);
            auto* active_mode = game::mp::ActiveMode();
            const bool team_based = active_mode && active_mode->IsTeamBased();

            if (is_team && team_based && !active_mode->IsTeammate(hdr->player_id, local_player_id_)) {
                return; // Do not display team chat of opponent team
            }

            std::string sender_name;
            if (hdr->player_id == 0) {
                sender_name = host_is_dedicated_ ? "Server" : "Host";
            } else if (hdr->player_id < kMaxPlayers && !players_[hdr->player_id].name.empty()) {
                sender_name = players_[hdr->player_id].name;
            } else {
                sender_name = "Player " + std::to_string(hdr->player_id + 1);
            }
            LogEvent(sender_name + (is_team ? " (Team): " : ": ") + text);
            AddChatMessage(hdr->player_id, sender_name, text, false, is_team);
            if (hdr->player_id == 0) LOGI("NetworkManager: %s says: %s", sender_name.c_str(), CleanChat(text.data(), text.size()).c_str());
            return;
        }
    }
}

void NetworkManager::CheckTimeouts() {
    // the network thread writes last_seen and the slots under this lock
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    auto now = std::chrono::steady_clock::now();

    if (mode_ == NetMode::Host) {
        const uint8_t loaded = loaded_peers_.load(std::memory_order_acquire);
        for (size_t i = 1; i < kMaxPlayers; ++i) {
            if (host_clients_[i].active) {
                float elapsed = std::chrono::duration<float>(now - host_clients_[i].last_seen).count();
                const bool loading = !(loaded & (1u << i));
                const float limit = loading ? std::max(peer_timeout_, loading_peer_timeout_) : peer_timeout_;
                if (elapsed > limit) {
                    LogEvent(players_[i].name + " timed out");
                    LOGI("NetworkManager: Client %u timed out: %s, silent %.1f s", static_cast<uint32_t>(i),
                         DescribeLeave(i).c_str(), elapsed);
                    ReleaseClient(i);
                }
            }
        }
    } else if (mode_ == NetMode::Client && IsConnected()) {
        // The client gives the host twice the time: it cannot do anything
        // about a lost host but leave, and leaving is not undone.
        // Any packet of the host counts, not only its player's state: a
        // dedicated host never sends one, so its slot is never active here.
        float elapsed = std::chrono::duration<float>(now - host_last_seen_).count();
        if (elapsed > peer_timeout_ * 2.0f) {
            LogEvent("Connection to server lost (timeout)");
            LOGW("NetworkManager: lost the server %s:%u: nothing from it for %.1f s", host_ip_.c_str(), port_, elapsed);
            Disconnect();
            if (on_player_disconnect_) on_player_disconnect_(0);
        }
    }
}

void NetworkManager::SendLocalState(const PlayerStateData& state) {
    if (!IsConnected() || !IsFiniteState(state)) return;

    PacketState pkt{};
    pkt.header.magic = kProtocolMagic;
    pkt.header.type = static_cast<uint8_t>(MsgType::StateUpdate);
    pkt.header.player_id = local_player_id_;
    pkt.header.sequence = ++sequence_counter_;
    pkt.header.timestamp_ms = GetTimeMs();
    pkt.state = state;

    if (mode_ == NetMode::Host) {
        if (dedicated_) return; // Ghost host arbiter: never broadcast player 0 state!
        // Update local state in host's array
        const float authoritative_health =
            self_reported_health_.load(std::memory_order_relaxed) ? state.health : players_[0].state.health;
        players_[0].has_state = true;
        players_[0].state = state;
        players_[0].state.health = authoritative_health;
        pkt.state.health = authoritative_health;
        // Broadcast to all active clients
        for (size_t i = 1; i < kMaxPlayers; ++i) {
            if (host_clients_[i].active) {
                SendPacket(&pkt, sizeof(pkt), host_clients_[i].raw_addr, host_clients_[i].addr_len);
            }
        }
    } else if (mode_ == NetMode::Client) {
        auto& local_player = players_[local_player_id_];
        const float authoritative_health = local_player.state.health;
        local_player.has_state = true;
        local_player.state = state;
        local_player.state.health = authoritative_health;
        SendPacket(&pkt, sizeof(pkt), server_sockaddr_, server_socklen_);
    }
}

void NetworkManager::BroadcastShoot(const float origin[3], const float dir[3], uint32_t weapon_id) {
    if (!IsConnected()) return;

    PacketShoot pkt{};
    pkt.header.magic = kProtocolMagic;
    pkt.header.type = static_cast<uint8_t>(MsgType::Shoot);
    pkt.header.player_id = local_player_id_;
    pkt.header.sequence = ++sequence_counter_;
    pkt.header.timestamp_ms = GetTimeMs();
    std::memcpy(pkt.origin, origin, sizeof(pkt.origin));
    std::memcpy(pkt.dir, dir, sizeof(pkt.dir));
    pkt.weapon_id = weapon_id;

    if (mode_ == NetMode::Host) {
        for (size_t i = 1; i < kMaxPlayers; ++i) {
            if (host_clients_[i].active) {
                SendPacket(&pkt, sizeof(pkt), host_clients_[i].raw_addr, host_clients_[i].addr_len);
            }
        }
    } else if (mode_ == NetMode::Client) {
        SendPacket(&pkt, sizeof(pkt), server_sockaddr_, server_socklen_);
    }
}

void NetworkManager::SendChatMessage(const std::string& msg) {
    if (!IsConnected()) return;

    PacketChat pkt{};
    pkt.header.magic = kProtocolMagic;
    pkt.header.type = static_cast<uint8_t>(MsgType::Chat);
    pkt.header.player_id = local_player_id_;
    pkt.header.sequence = ++sequence_counter_;
    pkt.header.timestamp_ms = GetTimeMs();
    std::strncpy(pkt.message, msg.c_str(), sizeof(pkt.message) - 1);

    const bool is_team = (msg.rfind("[TEAM] ", 0) == 0);
    LogEvent(local_player_name_ + (is_team ? " (You Team): " : " (You): ") + msg);
    AddChatMessage(local_player_id_, local_player_name_.empty() ? "You" : local_player_name_, msg, true, is_team);

    if (mode_ == NetMode::Host) {
        auto* active_mode = game::mp::ActiveMode();
        const bool team_based = active_mode && active_mode->IsTeamBased();
        for (size_t i = 1; i < kMaxPlayers; ++i) {
            if (host_clients_[i].active) {
                if (is_team && team_based && !active_mode->IsTeammate(local_player_id_, static_cast<uint8_t>(i))) {
                    continue; // Do not deliver team chat to opponent faction
                }
                SendPacket(&pkt, sizeof(pkt), host_clients_[i].raw_addr, host_clients_[i].addr_len);
            }
        }
    } else if (mode_ == NetMode::Client) {
        SendPacket(&pkt, sizeof(pkt), server_sockaddr_, server_socklen_);
    }
}

} // namespace net
