#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace net::tdm::discovery {
struct Endpoint {
    std::string address;
    uint16_t port=1508;
    bool operator==(const Endpoint&)const=default;
};
std::optional<Endpoint> Normalize(const Endpoint& endpoint);
struct Metadata {
    std::string name="BLACK TDM";
    uint8_t map=1,capacity=8,players=0;
    uint16_t game_port=1508;
    bool operator==(const Metadata&)const=default;
};
struct Advertisement {uint64_t nonce=0;Metadata metadata;};
struct ResponseBytes {
    std::array<uint8_t,84> bytes{};size_t size=0;
    std::span<const uint8_t> Bytes()const{return {bytes.data(),size};}
};
std::optional<std::array<uint8_t,16>> EncodeQuery(uint64_t nonce);
std::optional<uint64_t> DecodeQuery(std::span<const uint8_t> bytes);
std::optional<ResponseBytes> EncodeResponse(const Advertisement& response);
std::optional<Advertisement> DecodeResponse(std::span<const uint8_t> bytes);
struct ResponderOptions {std::string bind_address="0.0.0.0";uint16_t port=1508;Metadata metadata;};
class Responder {
public:
    explicit Responder(ResponderOptions options);
    ~Responder();
    Responder(const Responder&)=delete;Responder& operator=(const Responder&)=delete;
    bool Start(std::string& error);void Stop();uint16_t Port()const;
    bool SetMetadata(const Metadata& metadata);
private:struct Impl;std::unique_ptr<Impl> impl_;
};
struct BrowserOptions {uint32_t query_timeout_ms=1000,expiry_ms=5000;};
struct Result {Endpoint endpoint;Metadata metadata;uint64_t nonce=0;uint32_t ping_ms=0;bool expired=false;};
class Browser {
public:
    explicit Browser(BrowserOptions options={});~Browser();
    Browser(const Browser&)=delete;Browser& operator=(const Browser&)=delete;
    bool Start(std::string& error);void Stop();
    bool Query(const Endpoint& target,bool broadcast=false);
    std::optional<Result> Poll();
private:struct Impl;std::unique_ptr<Impl> impl_;
};
// Versioned numeric endpoints only. Loading is transactional and leaves the
// current list unchanged on malformed/oversized files. Save uses atomic rename.
class Favorites {
public:
    explicit Favorites(std::string path):path_(std::move(path)){}
    bool Add(const Endpoint& endpoint);bool Remove(const Endpoint& endpoint);
    const std::vector<Endpoint>& Entries()const{return entries_;}
    bool Load(std::string& error);bool Save(std::string& error)const;
private:std::string path_;std::vector<Endpoint> entries_;
};
}
