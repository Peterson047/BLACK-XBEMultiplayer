#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include "net/tdm/gameplay_wire.h"

namespace net::tdm::tls {
using TransportId=uint64_t;
enum class EventKind {Connected,Frame,Disconnected};
struct Event {
    EventKind kind=EventKind::Disconnected;
    TransportId id=0;
    PrincipalId principal;
    gameplay::Frame frame;
};
struct Options {
    std::string bind_address="127.0.0.1";
    uint16_t port=0;
    std::string certificate,private_key,ca;
};
// Linux/OpenSSL worker. No game memory or Participants registry is touched here.
// Event/command/output bounds are fixed; caller serializes Start/Stop lifecycle.
class Server {
public:
    explicit Server(Options options);
    ~Server();
    Server(const Server&)=delete;
    Server& operator=(const Server&)=delete;
    Server(Server&&)=delete;
    Server& operator=(Server&&)=delete;
    bool Start(std::string& error);
    void Stop();
    std::optional<Event> Poll();
    bool Send(TransportId id,const gameplay::Encoded& encoded);
    void Close(TransportId id); // Drain queued output, at most one second.
    uint16_t Port() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
