// The co-op's "online" backend in the browser: the page's WebSocket relay
// (server/web_bridge.py, /coop) in place of the mod's EOS. A browser cannot
// open a UDP port, so a room is a relay room: the host's page creates it and
// gets a code, a joining page names the code. Every peer is a relay peer id
// in net::Peer::online (the host is 1, joiners 2..8); the relay prefixes each
// datagram with the 4-byte peer id, little-endian, the other end's on the way
// in and the target's on the way out.
//
// The game thread calls everything here; the page's callbacks come on the
// runtime's main thread, so the two meet in queues under a lock, and what goes
// to the page is proxied to the main thread (as src/web/network_transport.cpp).
#if defined(BLACK_WEB_MULTIPLAYER)

#include <emscripten.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/log.h"
#include "game/seamless/coop.h"
#include "game/seamless/coop_online.h"

namespace coop::online {

namespace {

constexpr uint64_t kHostPeer = 1;
constexpr size_t kMaxDatagram = 2048;

struct Packet {
    uint64_t peer = 0;
    std::vector<uint8_t> bytes;
};

std::mutex g_mutex;
// under g_mutex: what the page said
std::deque<Packet> g_in;
size_t g_in_bytes = 0;
bool g_open = false;      // the relay said the room is ours
bool g_host = false;
std::string g_code, g_error, g_status = "ONLINE";
std::vector<uint64_t> g_peers;  // a joining page: the host; the host: its joiners
std::atomic<uint32_t> g_generation{0};
std::atomic<bool> g_started{false};

void OnMain(std::function<void()> fn) {
    if (emscripten_is_main_runtime_thread()) {
        fn();
        return;
    }
    static auto* queue = em_proxying_queue_create();
    auto* task = new std::function<void()>(std::move(fn));
    if (!emscripten_proxy_async(queue, emscripten_main_runtime_thread_id(),
                                [](void* p) {
                                    std::unique_ptr<std::function<void()>> task(static_cast<std::function<void()>*>(p));
                                    (*task)();
                                },
                                task))
        delete task;
}

}  // namespace

bool Built() { return true; }

bool Start(bool host, const std::string& code, const std::string& build) {
    Stop();
    {
        std::lock_guard lock(g_mutex);
        g_host = host;
        g_open = false;
        g_code = host ? std::string{} : code;
        g_error.clear();
        g_status = host ? "CREATING ROOM" : "JOINING ROOM";
        g_peers.clear();
        g_in.clear();
        g_in_bytes = 0;
    }
    const uint32_t token = ++g_generation;
    g_started = true;
    auto room = std::make_shared<std::string>(code), version = std::make_shared<std::string>(build);
    OnMain([host, room, version, token] {
        if (token != g_generation.load()) return;
        const int ok = EM_ASM_INT(
            {
                try {
                    return Module.blackCoopRelay && Module.blackCoopRelay.open(!!$0, UTF8ToString($1), UTF8ToString($2)) ? 1 : 0;
                } catch (error) {
                    return 0;
                }
            },
            host ? 1 : 0, room->c_str(), version->c_str());
        if (!ok) {
            std::lock_guard lock(g_mutex);
            g_error = "This page has no co-op relay.";
        }
    });
    LOGR("coop: relay %s%s", host ? "creating a room" : "joining room ", host ? "" : code.c_str());
    return true;
}

void Stop() {
    if (!g_started.exchange(false)) return;
    ++g_generation;
    {
        std::lock_guard lock(g_mutex);
        g_open = false;
        g_peers.clear();
        g_in.clear();
        g_in_bytes = 0;
        g_code.clear();
    }
    OnMain([] { EM_ASM({ Module.blackCoopRelay && Module.blackCoopRelay.close(); }); });
}

void Tick() {}

bool Pumping() { return g_started.load(); }

bool Active() {
    std::lock_guard lock(g_mutex);
    return g_started && g_open;
}

net::Peer Partner() {
    std::lock_guard lock(g_mutex);
    if (!g_open || g_host || g_peers.empty()) return {};
    return {0, 0, g_peers.front()};
}

std::string Code() {
    std::lock_guard lock(g_mutex);
    return g_open ? g_code : std::string{};
}

std::string Status() {
    std::lock_guard lock(g_mutex);
    return g_status;
}

std::string Error() {
    std::lock_guard lock(g_mutex);
    return g_error;
}

bool Send(uint64_t peer, const void* data, int bytes) {
    if (!peer || peer > 0xFFFFFFFFu || bytes <= 0 || size_t(bytes) > kMaxDatagram || !Active()) return false;
    auto frame = std::make_shared<std::vector<uint8_t>>(4 + size_t(bytes));
    const uint32_t id = uint32_t(peer);
    for (int i = 0; i < 4; i++) (*frame)[size_t(i)] = uint8_t(id >> (8 * i));
    std::memcpy(frame->data() + 4, data, size_t(bytes));
    const uint32_t token = g_generation.load();
    OnMain([frame, token] {
        if (token != g_generation.load()) return;
        EM_ASM({ Module.blackCoopRelay && Module.blackCoopRelay.send(HEAPU8.slice(Number($0), Number($0) + Number($1))); },
               frame->data(), uint32_t(frame->size()));
    });
    return true;
}

int Receive(net::Peer& peer, void* data, int cap) {
    std::lock_guard lock(g_mutex);
    if (g_in.empty()) return -1;
    Packet p = std::move(g_in.front());
    g_in.pop_front();
    g_in_bytes -= p.bytes.size();
    if (p.bytes.size() > size_t(cap)) return 0;  // lost, as a datagram too big for the buffer
    peer = {0, 0, p.peer};
    std::memcpy(data, p.bytes.data(), p.bytes.size());
    return int(p.bytes.size());
}

std::string PeerName(uint64_t peer) { return peer == kHostPeer ? "relay host" : "relay #" + std::to_string(peer); }

}  // namespace coop::online

// The page's side (web/coop-relay.mjs), on the runtime's main thread.
extern "C" {

// One datagram: the 4-byte peer id, then the game's bytes.
EMSCRIPTEN_KEEPALIVE void black_web_coop_receive(const uint8_t* data, uint32_t size) {
    using namespace coop::online;
    if (size < 4 + 12 || size > 4 + kMaxDatagram) return;
    uint32_t id = 0;
    for (int i = 0; i < 4; i++) id |= uint32_t(data[i]) << (8 * i);
    if (!id) return;
    std::lock_guard lock(g_mutex);
    if (!g_open || g_in.size() >= 1024 || g_in_bytes + size > (2u << 20)) return;
    g_in.push_back({id, std::vector<uint8_t>(data + 4, data + size)});
    g_in_bytes += size - 4;
}

// What the relay said: 1 the room is open (code, this page's peer), 2 a peer
// came, 3 a peer left, 4 an error or the end (text).
EMSCRIPTEN_KEEPALIVE void black_web_coop_event(int kind, uint32_t peer, const char* text) {
    using namespace coop::online;
    std::lock_guard lock(g_mutex);
    const std::string message = text ? text : "";
    switch (kind) {
    case 1:
        g_open = true;
        g_code = message;
        g_status = g_host ? "ROOM " + message : "IN ROOM " + message;
        if (!g_host) g_peers = {kHostPeer};
        LOGR("coop: relay room %s open, this page is peer %u", message.c_str(), peer);
        break;
    case 2:
        if (std::find(g_peers.begin(), g_peers.end(), peer) == g_peers.end()) g_peers.push_back(peer);
        LOGR("coop: relay peer %u came", peer);
        break;
    case 3:
        g_peers.erase(std::remove(g_peers.begin(), g_peers.end(), uint64_t(peer)), g_peers.end());
        LOGR("coop: relay peer %u left", peer);
        break;
    case 4:
        g_open = false;
        g_error = message.empty() ? "The co-op relay closed the room." : message;
        LOGR("coop: relay: %s", g_error.c_str());
        break;
    default:
        break;
    }
}

}  // extern "C"

#endif  // BLACK_WEB_MULTIPLAYER
