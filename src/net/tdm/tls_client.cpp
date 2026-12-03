#include "net/tdm/tls_client.h"
#include "net/tdm/socket_compat.h"

#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#ifndef _WIN32
#include <pthread.h>
#include <signal.h>
#endif
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>

namespace net::tdm::tls {
namespace {
using Clock = std::chrono::steady_clock;
constexpr size_t kEvents = 256, kOutput = 64 * 1024;
struct Socket {
    NativeSocket fd = kInvalidSocket;
    ~Socket() { if (fd != kInvalidSocket) CloseSocket(fd); }
};
bool ValidText(const std::string& value) {
    return !value.empty() && value.find('\0') == std::string::npos;
}
PrincipalId ServerPrincipal(SSL* ssl) {
    PrincipalId principal;
    std::unique_ptr<X509, decltype(&X509_free)> certificate(SSL_get1_peer_certificate(ssl), X509_free);
    if (!certificate || SSL_get_verify_result(ssl) != X509_V_OK) return principal;
    EVP_PKEY* key = X509_get0_pubkey(certificate.get());
    unsigned char* der = nullptr;
    const int length = key ? i2d_PUBKEY(key, &der) : 0;
    unsigned int digest_size = 0;
    if (length <= 0 || EVP_Digest(der, size_t(length), principal.bytes.data(), &digest_size,
                                EVP_sha256(), nullptr) != 1 || digest_size != principal.bytes.size()) principal = {};
    OPENSSL_free(der);
    return principal;
}
// Bounded polling also bounds Stop latency, including an idle/stalled peer.
bool Wait(NativeSocket fd, short events) {
    PollFd descriptor{fd, events, 0};
    const int result = Poll(&descriptor, 1, 20);
    return result >= 0 || LastError() == kInterrupted;
}
} // namespace

struct Client::Impl {
    explicit Impl(ClientOptions value) : options(std::move(value)) {}
    ClientOptions options;
    std::thread worker;
    std::atomic<bool> stopping{false};
    std::mutex mutex;
    bool connected = false, running = false, terminal = false;
    size_t pending_bytes = 0;
    std::deque<gameplay::Encoded> commands;
    std::deque<ClientEvent> events;
    PrincipalId principal;

    bool PublishConnected(const PrincipalId& verified) {
        std::lock_guard lock(mutex);
        if (events.size() >= kEvents - 1) return false;
        principal = verified;
        connected = true;
        events.push_back({ClientEventKind::Connected, verified, {}, {}});
        return true;
    }
    bool PublishFrame(const gameplay::Frame& frame) {
        std::lock_guard lock(mutex);
        // One slot is always retained for Error/Disconnected, even if the
        // embedding UI stops polling while this worker continues receiving.
        if (events.size() >= kEvents - 1) return false;
        events.push_back({ClientEventKind::Frame, principal, frame, {}});
        return true;
    }
    void Finish(const char* error = nullptr) {
        std::lock_guard lock(mutex);
        if (terminal) return;
        terminal = true;
        running = connected = false;
        commands.clear();
        pending_bytes = 0;
        events.push_back({error ? ClientEventKind::Error : ClientEventKind::Disconnected,
                          principal, {}, error ? error : ""});
    }
    void Written(size_t count) {
        std::lock_guard lock(mutex);
        pending_bytes -= count;
    }
    void Run() {
#ifndef _WIN32
        // OpenSSL may send without MSG_NOSIGNAL. Change only this worker's
        // mask, never the application's process-wide SIGPIPE handler.
        sigset_t blocked;
        sigemptyset(&blocked); sigaddset(&blocked, SIGPIPE);
        if (pthread_sigmask(SIG_BLOCK, &blocked, nullptr) != 0) {
            Finish("worker signal mask failed"); return;
        }
#endif
        if (!StartSockets()) { Finish("socket subsystem startup failed"); return; }
        ERR_clear_error();
        std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> context(SSL_CTX_new(TLS_client_method()), SSL_CTX_free);
        if (!context || SSL_CTX_set_min_proto_version(context.get(), TLS1_3_VERSION) != 1 ||
            SSL_CTX_set_max_proto_version(context.get(), TLS1_3_VERSION) != 1 ||
            SSL_CTX_load_verify_locations(context.get(), options.ca.c_str(), nullptr) != 1 ||
            SSL_CTX_use_certificate_chain_file(context.get(), options.certificate.c_str()) != 1 ||
            SSL_CTX_use_PrivateKey_file(context.get(), options.private_key.c_str(), SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_check_private_key(context.get()) != 1) {
            Finish("TLS credential/context setup failed"); return;
        }
        SSL_CTX_set_verify(context.get(), SSL_VERIFY_PEER, nullptr);
        SSL_CTX_set_session_cache_mode(context.get(), SSL_SESS_CACHE_OFF);
        SSL_CTX_set_mode(context.get(), SSL_MODE_ENABLE_PARTIAL_WRITE);
        Socket socket;
        socket.fd = ::socket(AF_INET, kStreamType, 0);
        if (socket.fd == kInvalidSocket || !Nonblocking(socket.fd)) {
            Finish("socket setup failed"); return;
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(options.port);
        if (inet_pton(AF_INET, options.address.c_str(), &address.sin_addr) != 1) {
            Finish("invalid numeric IPv4 address"); return;
        }
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        const int result = ::connect(socket.fd, reinterpret_cast<sockaddr*>(&address), sizeof address);
        if (result != 0 && LastError() != kInProgress) { Finish("connection failed"); return; }
        if (result != 0) {
            for (;;) {
                if (stopping.load()) { Finish(); return; }
                if (Clock::now() >= deadline) { Finish("connection/TLS handshake timed out"); return; }
                PollFd descriptor{socket.fd, POLLOUT, 0};
                // Qualified: inside Impl, unqualified Poll finds the enclosing Client::Poll()
                // (the public event-queue API) before the free socket_compat.h Poll() here.
                const int ready = net::tdm::Poll(&descriptor, 1, 20);
                if (ready < 0 && LastError() != kInterrupted) { Finish("connection poll failed"); return; }
                if (ready <= 0) continue;
                int socket_error = 0;
                socklen_t size = sizeof socket_error;
                if (getsockopt(socket.fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&socket_error), &size) != 0 || socket_error) {
                    Finish("connection failed"); return;
                }
                break;
            }
        }
        std::unique_ptr<SSL, decltype(&SSL_free)> channel(SSL_new(context.get()), SSL_free);
        if (!channel || SSL_set_fd(channel.get(), static_cast<int>(socket.fd)) != 1 ||
            SSL_set1_host(channel.get(), options.expected_hostname.c_str()) != 1 ||
            SSL_set_tlsext_host_name(channel.get(), options.expected_hostname.c_str()) != 1) {
            Finish("TLS channel setup failed"); return;
        }
        for (;;) {
            if (stopping.load()) { Finish(); return; }
            if (Clock::now() >= deadline) { Finish("connection/TLS handshake timed out"); return; }
            ERR_clear_error();
            const int handshake = SSL_connect(channel.get());
            if (handshake == 1) break;
            const int error = SSL_get_error(channel.get(), handshake);
            if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) {
                Finish("TLS handshake/identity verification failed"); return;
            }
            if (!Wait(socket.fd, error == SSL_ERROR_WANT_WRITE ? POLLOUT : POLLIN)) {
                Finish("TLS handshake poll failed"); return;
            }
        }
        const auto verified = ServerPrincipal(channel.get());
        if (!verified.Valid() || CRYPTO_memcmp(verified.bytes.data(), options.expected_server_pin.bytes.data(),
                                             verified.bytes.size()) != 0) {
            Finish("server SPKI pin rejected"); return;
        }
        if (!PublishConnected(verified)) { Finish("event queue full"); return; }

        gameplay::Reader reader;
        std::deque<gameplay::Encoded> output;
        size_t offset = 0;
        std::array<uint8_t, 4096> input{};
        bool read_wants_write = false, write_retry = false;
        short write_wait = POLLOUT;
        auto read = [&]() -> bool {
            for (unsigned step = 0; step < 16; ++step) {
                size_t count = 0;
                ERR_clear_error();
                const int received = SSL_read_ex(channel.get(), input.data(), input.size(), &count);
                if (received != 1) {
                    const int error = SSL_get_error(channel.get(), received);
                    read_wants_write = error == SSL_ERROR_WANT_WRITE;
                    if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) return true;
                    if (error == SSL_ERROR_ZERO_RETURN && !reader.Incomplete()) Finish();
                    else Finish(reader.Incomplete() ? "truncated frame/TLS stream" : "TLS read failed");
                    return false;
                }
                read_wants_write = false;
                std::span<const uint8_t> remaining(input.data(), count);
                while (!remaining.empty()) {
                    const auto decoded = reader.Feed(remaining);
                    if (decoded.rejected || !decoded.consumed) { Finish("invalid server frame"); return false; }
                    remaining = remaining.subspan(decoded.consumed);
                    if (decoded.frame) {
                        if (!gameplay::ServerCanSend(decoded.frame->kind)) { Finish("forbidden server frame direction"); return false; }
                        if (!PublishFrame(*decoded.frame)) { Finish("event queue full"); return false; }
                    }
                }
            }
            return true;
        };
        while (!stopping.load()) {
            {
                std::lock_guard lock(mutex);
                // deque end insertion preserves references used by a pending
                // SSL_write retry. Its bytes/length stay identical until success.
                while (!commands.empty()) {
                    output.push_back(std::move(commands.front())); commands.pop_front();
                }
            }
            if (read_wants_write) {
                if (!read()) return;
                if (read_wants_write) {
                    if (!Wait(socket.fd, POLLOUT)) { Finish("transport poll failed"); return; }
                    continue;
                }
            }
            for (unsigned step = 0; step < 16 && !output.empty(); ++step) {
                const auto& encoded = output.front();
                size_t count = 0;
                ERR_clear_error();
                const int sent = SSL_write_ex(channel.get(), encoded.bytes.data() + offset,
                                              encoded.size - offset, &count);
                if (sent != 1) {
                    const int error = SSL_get_error(channel.get(), sent);
                    if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) {
                        Finish("TLS write failed"); return;
                    }
                    write_retry = true;
                    write_wait = error == SSL_ERROR_WANT_WRITE ? POLLOUT : POLLIN;
                    break;
                }
                write_retry = false;
                offset += count;
                Written(count);
                if (offset == encoded.size) { output.pop_front(); offset = 0; }
            }
            if (!write_retry && !read()) return;
            if (!Wait(socket.fd, write_retry ? write_wait : short(POLLIN | ((!output.empty() || read_wants_write) ? POLLOUT : 0)))) {
                Finish("transport poll failed"); return;
            }
        }
        Finish();
    }
};

Client::Client(ClientOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
Client::~Client() { Stop(); }
bool Client::Start(std::string& error) {
    error.clear();
    if (impl_->worker.joinable()) { error = "client already started; Stop before restart"; return false; }
    const auto& options = impl_->options;
    in_addr address{};
    if (!options.port || inet_pton(AF_INET, options.address.c_str(), &address) != 1 ||
        !ValidText(options.address) || !ValidText(options.expected_hostname) ||
        !ValidText(options.certificate) || !ValidText(options.private_key) || !ValidText(options.ca) ||
        !options.expected_server_pin.Valid()) { error = "invalid client options or missing server pin"; return false; }
    {
        std::lock_guard lock(impl_->mutex);
        if (!impl_->events.empty()) { error = "drain previous client events before restart"; return false; }
        impl_->stopping = false;
        impl_->running = true;
        impl_->connected = impl_->terminal = false;
        impl_->principal = {};
        impl_->pending_bytes = 0;
        impl_->commands.clear();
    }
    try {
        impl_->worker = std::thread([this] {
            try { impl_->Run(); }
            catch (...) { impl_->Finish("client worker failed"); }
        });
    } catch (...) {
        std::lock_guard lock(impl_->mutex);
        impl_->running = false;
        error = "client worker creation failed";
        return false;
    }
    return true;
}
void Client::Stop() {
    impl_->stopping = true;
    if (impl_->worker.joinable()) impl_->worker.join();
}
std::optional<ClientEvent> Client::Poll() {
    std::lock_guard lock(impl_->mutex);
    if (impl_->events.empty()) return {};
    auto event = std::move(impl_->events.front());
    impl_->events.pop_front();
    return event;
}
bool Client::Send(const gameplay::Encoded& encoded) {
    if (encoded.size < gameplay::kHeaderBytes || encoded.size > encoded.bytes.size()) return false;
    gameplay::Reader reader;
    const auto decoded = reader.Feed(encoded.Bytes());
    if (decoded.rejected || !decoded.frame || decoded.consumed != encoded.size || reader.Incomplete() ||
        !gameplay::ClientCanSend(decoded.frame->kind)) return false;
    std::lock_guard lock(impl_->mutex);
    if (!impl_->running || !impl_->connected || impl_->stopping.load() ||
        impl_->pending_bytes + encoded.size > kOutput) return false;
    impl_->commands.push_back(encoded);
    impl_->pending_bytes += encoded.size;
    return true;
}
} // namespace net::tdm::tls
