#include "net/tdm/tls_client.h"
#include "net/tdm/tls_transport.h"

#include <openssl/ssl.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

using namespace net::tdm;
namespace tls = net::tdm::tls;
namespace wire = net::tdm::gameplay;
namespace {
using Clock = std::chrono::steady_clock;
tls::ClientEvent Next(tls::Client& client) {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (Clock::now() < deadline) {
        if (auto event = client.Poll()) return *event;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(false && "client event timeout"); return {};
}
tls::Event Next(tls::Server& server) {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (Clock::now() < deadline) {
        if (auto event = server.Poll()) return *event;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(false && "server event timeout"); return {};
}
PrincipalId ParsePin(const std::string& hex) {
    assert(hex.size() == 64);
    PrincipalId pin;
    for (size_t i = 0; i < pin.bytes.size(); ++i)
        pin.bytes[i] = uint8_t(std::stoul(hex.substr(i * 2, 2), nullptr, 16));
    return pin;
}
// Deliberate fragmentation/truncation from a verified peer; the production
// Server API does not expose partial-frame writes.
struct RawServer {
    int listener = -1;
    uint16_t port = 0;
    std::thread worker;
    RawServer(char** argv, std::vector<uint8_t> bytes, bool fragmented = false) {
        listener = socket(AF_INET, SOCK_STREAM, 0); assert(listener >= 0);
        sockaddr_in address{}; address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        assert(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
        assert(listen(listener, 1) == 0);
        socklen_t size = sizeof address;
        assert(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) == 0);
        port = ntohs(address.sin_port);
        worker = std::thread([this, argv, bytes = std::move(bytes), fragmented] {
            sigset_t blocked; sigemptyset(&blocked); sigaddset(&blocked, SIGPIPE);
            assert(pthread_sigmask(SIG_BLOCK, &blocked, nullptr) == 0);
            SSL_CTX* context = SSL_CTX_new(TLS_server_method()); assert(context);
            assert(SSL_CTX_set_min_proto_version(context, TLS1_3_VERSION) == 1);
            assert(SSL_CTX_set_max_proto_version(context, TLS1_3_VERSION) == 1);
            assert(SSL_CTX_load_verify_locations(context, argv[1], nullptr) == 1);
            assert(SSL_CTX_use_certificate_chain_file(context, argv[2]) == 1);
            assert(SSL_CTX_use_PrivateKey_file(context, argv[3], SSL_FILETYPE_PEM) == 1);
            SSL_CTX_set_verify(context, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
            const int fd = accept(listener, nullptr, nullptr); assert(fd >= 0);
            timeval timeout{3, 0};
            assert(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) == 0);
            assert(setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout) == 0);
            SSL* ssl = SSL_new(context); assert(ssl && SSL_set_fd(ssl, fd) == 1);
            assert(SSL_accept(ssl) == 1);
            size_t offset = 0;
            while (offset < bytes.size()) {
                size_t written = 0;
                const size_t count = fragmented ? 1 : bytes.size() - offset;
                assert(SSL_write_ex(ssl, bytes.data() + offset, count, &written) == 1 && written);
                offset += written;
            }
            (void)SSL_shutdown(ssl); // One-way close_notify; never wait for peer.
            SSL_free(ssl); close(fd); SSL_CTX_free(context);
        });
    }
    ~RawServer() { worker.join(); close(listener); }
};
} // namespace

int main(int argc, char** argv) {
    assert(argc == 7); // ca, server cert/key, client cert/key, server SPKI hex
    tls::Server server({"127.0.0.1", 0, argv[2], argv[3], argv[1]});
    std::string error;
    assert(server.Start(error));
    tls::ClientOptions options;
    options.port = server.Port(); options.certificate = argv[4];
    options.private_key = argv[5]; options.ca = argv[1];
    options.expected_server_pin = ParsePin(argv[6]);
    tls::Client first(options), second(options);
    assert(!first.Send(*wire::Encode(wire::Kind::Hello, wire::EncodeHello())));
    const auto before_start = Clock::now();
    assert(first.Start(error) && second.Start(error));
    assert(Clock::now() - before_start < std::chrono::milliseconds(250));
    assert(!first.Start(error));
    assert(Next(first).kind == tls::ClientEventKind::Connected);
    assert(Next(second).kind == tls::ClientEventKind::Connected);
    const auto peer_a = Next(server), peer_b = Next(server);
    assert(peer_a.kind == tls::EventKind::Connected && peer_b.kind == tls::EventKind::Connected);
    const auto hello = *wire::Encode(wire::Kind::Hello, wire::EncodeHello());
    assert(first.Send(hello) && second.Send(hello));
    for (unsigned i = 0; i < 2; ++i) assert(Next(server).frame.kind == wire::Kind::Hello);
    const auto nonce = wire::EncodeNonce(42);
    const auto ping = *wire::Encode(wire::Kind::Ping, nonce);
    const auto pong = *wire::Encode(wire::Kind::Pong, nonce);
    assert(!first.Send(pong)); // Direction is not determined by valid encoding alone.
    auto malformed = hello; malformed.bytes[6]++;
    assert(!first.Send(malformed));
    // Transport IDs need not follow client Start order. Identify by ping.
    assert(first.Send(ping));
    const auto first_ping = Next(server);
    assert(first_ping.kind == tls::EventKind::Frame && first_ping.frame.kind == wire::Kind::Ping);
    const auto second_id = first_ping.id == peer_a.id ? peer_b.id : peer_a.id;
    for (unsigned i = 0; i < 4; ++i) assert(server.Send(first_ping.id, pong));
    for (unsigned i = 0; i < 4; ++i) {
        const auto frame = Next(first);
        assert(frame.kind == tls::ClientEventKind::Frame && frame.frame.kind == wire::Kind::Pong);
        assert(wire::DecodeNonce(frame.frame.Payload()) == 42);
    }
    first.Stop();
    assert(Next(first).kind == tls::ClientEventKind::Disconnected && !first.Poll());
    assert(!first.Send(ping));
    // Stopping A must not interrupt the independently connected B.
    assert(second.Send(ping));
    auto remaining = Next(server);
    if (remaining.kind == tls::EventKind::Disconnected) remaining = Next(server);
    assert(remaining.kind == tls::EventKind::Frame && remaining.id == second_id);
    // A malicious but authenticated server sends client-only Hello.
    assert(server.Send(second_id, hello));
    auto direction = Next(second);
    assert(direction.kind == tls::ClientEventKind::Error && direction.error == "forbidden server frame direction");
    second.Stop(); assert(!second.Poll());

    for (unsigned bad = 0; bad < 2; ++bad) {
        auto rejected_options = options;
        if (bad == 0) rejected_options.expected_server_pin.bytes[0] ^= 1;
        else rejected_options.expected_hostname = "unexpected.invalid";
        tls::Client rejected(rejected_options);
        assert(rejected.Start(error));
        const auto event = Next(rejected);
        assert(event.kind == tls::ClientEventKind::Error && !rejected.Send(hello));
        rejected.Stop(); assert(!rejected.Poll());
    }
    // Restart has no stale events or outgoing bytes from a previous connection.
    assert(first.Start(error));
    assert(Next(first).kind == tls::ClientEventKind::Connected);
    first.Stop(); assert(Next(first).kind == tls::ClientEventKind::Disconnected);
    server.Stop();

    for (unsigned mode = 0; mode < 3; ++mode) {
        std::vector<uint8_t> bytes(pong.Bytes().begin(), pong.Bytes().end());
        if (mode == 0) bytes.insert(bytes.end(), pong.Bytes().begin(), pong.Bytes().end());
        if (mode == 1) bytes.pop_back();
        if (mode == 2) bytes[0] = 'X';
        RawServer raw(argv, bytes, mode == 0);
        auto raw_options = options; raw_options.port = raw.port;
        tls::Client client(raw_options); assert(client.Start(error));
        assert(Next(client).kind == tls::ClientEventKind::Connected);
        if (mode == 0) {
            for (unsigned i = 0; i < 2; ++i) {
                const auto frame = Next(client);
                assert(frame.kind == tls::ClientEventKind::Frame && frame.frame.kind == wire::Kind::Pong);
            }
            assert(Next(client).kind == tls::ClientEventKind::Disconnected);
        } else assert(Next(client).kind == tls::ClientEventKind::Error);
        client.Stop(); assert(!client.Poll());
    }
    // Queue overload must preserve exactly one terminal event within 256 total.
    std::vector<uint8_t> flood;
    for (unsigned i = 0; i < 300; ++i) flood.insert(flood.end(), pong.Bytes().begin(), pong.Bytes().end());
    // One coalesced TLS write avoids deliberate writes after client shutdown.
    RawServer flooding(argv, flood);
    auto flood_options = options; flood_options.port = flooding.port;
    tls::Client flooded(flood_options); assert(flooded.Start(error));
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    unsigned events = 0, terminal = 0;
    bool overflow = false;
    while (auto event = flooded.Poll()) {
        ++events;
        if (event->kind == tls::ClientEventKind::Error || event->kind == tls::ClientEventKind::Disconnected) {
            ++terminal; overflow = event->error == "event queue full";
        }
    }
    assert(events == 256 && terminal == 1 && overflow);
    flooded.Stop(); assert(!flooded.Poll());

    // A TCP peer that never speaks TLS must not freeze Start or Stop, and
    // cannot hold a handshake beyond the shared connect/handshake deadline.
    const int stalled = socket(AF_INET, SOCK_STREAM, 0); assert(stalled >= 0);
    sockaddr_in stalled_address{}; stalled_address.sin_family = AF_INET;
    stalled_address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(stalled, reinterpret_cast<sockaddr*>(&stalled_address), sizeof stalled_address) == 0);
    assert(listen(stalled, 2) == 0);
    socklen_t stalled_size = sizeof stalled_address;
    assert(getsockname(stalled, reinterpret_cast<sockaddr*>(&stalled_address), &stalled_size) == 0);
    auto stalled_options = options; stalled_options.port = ntohs(stalled_address.sin_port);
    tls::Client timeout(stalled_options);
    auto started = Clock::now(); assert(timeout.Start(error));
    const auto timed_out = Next(timeout);
    const auto duration = Clock::now() - started;
    assert(timed_out.kind == tls::ClientEventKind::Error &&
           timed_out.error == "connection/TLS handshake timed out");
    assert(duration >= std::chrono::seconds(2) && duration < std::chrono::seconds(5));
    timeout.Stop();
    tls::Client cancelled(stalled_options); assert(cancelled.Start(error));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    started = Clock::now(); cancelled.Stop();
    assert(Clock::now() - started < std::chrono::milliseconds(500));
    assert(Next(cancelled).kind == tls::ClientEventKind::Disconnected && !cancelled.Poll());
    close(stalled);

    // Invalid options fail synchronously without starting a worker.
    auto missing_pin = options; missing_pin.expected_server_pin = {};
    tls::Client invalid(missing_pin); assert(!invalid.Start(error)); assert(!invalid.Poll());
    std::puts("TDM TLS client: async mTLS/pin/name, persistent peers, direction, fragmentation, truncation, bounded events and restart passed");
}
