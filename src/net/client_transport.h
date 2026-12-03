#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
namespace net {
// Optional client-only packet transport. Each message is one unchanged native
// datagram. Peer identity is bound by Open, never supplied by packet contents.
class ClientTransport {
public:
    virtual ~ClientTransport() = default;
    virtual bool Open(const std::string& host, uint16_t port) = 0;
    virtual void Close() = 0;
    virtual bool Send(const void* bytes, size_t size) = 0;
    virtual bool Receive(std::vector<uint8_t>& bytes) = 0;
};
}
