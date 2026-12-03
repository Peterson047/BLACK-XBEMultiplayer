#pragma once

#include <memory>
#include <optional>
#include <string>
#include "net/tdm/gameplay_wire.h"

namespace net::tdm::tls {
struct ClientOptions {
    std::string address = "127.0.0.1";
    uint16_t port = 1508;
    std::string expected_hostname = "localhost";
    std::string certificate, private_key, ca;
    PrincipalId expected_server_pin; // Mandatory SHA-256 of verified DER SPKI.
};
enum class ClientEventKind { Connected, Frame, Disconnected, Error };
struct ClientEvent {
    ClientEventKind kind = ClientEventKind::Disconnected;
    PrincipalId principal;
    gameplay::Frame frame;
    std::string error; // Diagnostic category only; no credentials or TLS secrets.
};

// Linux/OpenSSL transport only. No Participants registry or guest memory.
// Start/Stop are serialized by the owner; Start does not wait for network/TLS.
// Poll and Send may be used concurrently. Each run emits one terminal event;
// Stop joins the worker. Drain old events before restarting the same object.
class Client {
public:
    explicit Client(ClientOptions options);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    Client(Client&&) = delete;
    Client& operator=(Client&&) = delete;
    bool Start(std::string& error);
    void Stop();
    std::optional<ClientEvent> Poll();
    // Requires verified Connected; checks framing/direction and 64-KiB output
    // bound. False never queues a partial message. Hello is sent by the owner.
    bool Send(const gameplay::Encoded& encoded);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace net::tdm::tls
