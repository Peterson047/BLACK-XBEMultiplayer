// Isolated Linux/OpenSSL spike. Not linked into BLACK or a shipping server.
#include "net/tdm/control_frame.h"
#include "net/tdm/server_config.h"
#include "net/tdm/combat_binding.h"
#include "net/tdm/shot_pipeline.h"
#include <openssl/err.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <unistd.h>
#include <csignal>
#include <iostream>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>

using namespace net::tdm;
using Context = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;
using Channel = std::unique_ptr<SSL, decltype(&SSL_free)>;
using Certificate = std::unique_ptr<X509, decltype(&X509_free)>;
struct Socket {
    int fd = -1;
    ~Socket() { if (fd >= 0) close(fd); }
};
void Require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
PrincipalId PeerPrincipal(SSL* ssl) {
    Certificate cert(SSL_get1_peer_certificate(ssl), X509_free);
    Require(cert && SSL_get_verify_result(ssl) == X509_V_OK, "unverified peer");
    EVP_PKEY* key = X509_get0_pubkey(cert.get());
    Require(key != nullptr, "missing public key");
    unsigned char* der = nullptr;
    int size = i2d_PUBKEY(key, &der);
    Require(size > 0, "public key encoding failed");
    PrincipalId principal;
    unsigned int length = 0;
    const int result = EVP_Digest(der, size_t(size), principal.bytes.data(), &length, EVP_sha256(), nullptr);
    OPENSSL_free(der);
    Require(result == 1 && length == principal.bytes.size() && principal.Valid(), "fingerprint failed");
    return principal;
}
std::string Hex(const PrincipalId& principal) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    for (auto b : principal.bytes) { result += digits[b >> 4]; result += digits[b & 15]; }
    return result;
}
Context MakeContext(bool server, const char* cert, const char* key, const char* ca) {
    Context context(SSL_CTX_new(server ? TLS_server_method() : TLS_client_method()), SSL_CTX_free);
    Require(bool(context), "SSL_CTX_new failed");
    Require(SSL_CTX_set_min_proto_version(context.get(), TLS1_3_VERSION) == 1, "TLS minimum failed");
    Require(SSL_CTX_set_max_proto_version(context.get(), TLS1_3_VERSION) == 1, "TLS maximum failed");
    Require(SSL_CTX_load_verify_locations(context.get(), ca, nullptr) == 1, "CA load failed");
    SSL_CTX_set_verify(context.get(), SSL_VERIFY_PEER | (server ? SSL_VERIFY_FAIL_IF_NO_PEER_CERT : 0), nullptr);
    SSL_CTX_set_session_cache_mode(context.get(), SSL_SESS_CACHE_OFF);
    SSL_CTX_set_num_tickets(context.get(), 0);
    if (std::string(cert) != "-") {
        Require(SSL_CTX_use_certificate_chain_file(context.get(), cert) == 1, "certificate failed");
        Require(SSL_CTX_use_PrivateKey_file(context.get(), key, SSL_FILETYPE_PEM) == 1, "private key failed");
        Require(SSL_CTX_check_private_key(context.get()) == 1, "key mismatch");
    }
    return context;
}
void SetTimeout(int fd) {
    timeval timeout{3, 0};
    Require(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) == 0, "receive timeout failed");
    Require(setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout) == 0, "send timeout failed");
}
bool ReadExact(SSL* ssl, std::span<uint8_t> bytes) {
    size_t offset = 0;
    while (offset < bytes.size()) {
        size_t read = 0;
        if (SSL_read_ex(ssl, bytes.data() + offset, bytes.size() - offset, &read) != 1 || !read) return false;
        offset += read;
    }
    return true;
}
bool WriteExact(SSL* ssl, std::span<const uint8_t> bytes) {
    size_t offset = 0;
    while (offset < bytes.size()) {
        size_t written = 0;
        if (SSL_write_ex(ssl, bytes.data() + offset, bytes.size() - offset, &written) != 1 || !written) return false;
        offset += written;
    }
    return true;
}
std::optional<ControlFrame> ReadControl(SSL* ssl) {
    ControlReader reader;
    ControlBytes bytes{};
    while (reader.Needed()) {
        const size_t needed = reader.Needed();
        if (!ReadExact(ssl, std::span(bytes).first(needed))) return {};
        auto result = reader.Feed(std::span(bytes).first(needed));
        if (result.rejected) return {};
        if (result.frame) return result.frame;
    }
    return {};
}
std::string ReadConfig(const char* path) {
    std::ifstream stream(path, std::ios::binary);
    Require(bool(stream), "config read failed");
    std::string text;
    char buffer[4096];
    while (stream.read(buffer, sizeof buffer) || stream.gcount()) {
        text.append(buffer, size_t(stream.gcount()));
        Require(text.size() <= 65536, "config too large");
    }
    Require(stream.eof(), "config read failed");
    return text;
}
int Server(char** argv) {
    ServerConfigStore configuration;
    Require(configuration.Load(ReadConfig(argv[6])).empty(), "initial config rejected");
    const auto initial = *configuration.Current();
    Require(initial.certificate == argv[2] && initial.private_key == argv[3] && initial.client_ca == argv[4],
            "config credential paths mismatch");
    auto context = MakeContext(true, argv[2], argv[3], argv[4]);
    Socket listener{socket(AF_INET, SOCK_STREAM, 0)};
    Require(listener.fd >= 0, "socket failed");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Require(bind(listener.fd, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0, "bind failed");
    Require(listen(listener.fd, 8) == 0, "listen failed");
    socklen_t size = sizeof address;
    Require(getsockname(listener.fd, reinterpret_cast<sockaddr*>(&address), &size) == 0, "getsockname failed");
    ServerRunId run;
    Require(RAND_bytes(run.bytes.data(), int(run.bytes.size())) == 1 && run.Valid(), "run random failed");
    Participants participants(run);
    combat::Bindings bindings(participants);
    combat::ShotPipeline firing(bindings);
    std::optional<ParticipantRef> previous_owner;
    std::optional<combat::LifeRef> previous_life;
    const auto require_empty_bindings=[&] {
        for (const auto& binding:bindings.Snapshot()) Require(!binding,"orphan binding exposed");
    };
    std::cout << "PORT " << ntohs(address.sin_port) << std::endl;
    const int attempts = std::stoi(argv[5]);
    for (int i = 0; i < attempts; ++i) {
        fd_set ready;
        FD_ZERO(&ready); FD_SET(listener.fd, &ready);
        timeval wait{10, 0};
        Require(select(listener.fd + 1, &ready, nullptr, nullptr, &wait) == 1, "accept timeout");
        Socket socket{accept(listener.fd, nullptr, nullptr)};
        Require(socket.fd >= 0, "accept failed");
        SetTimeout(socket.fd);
        Channel channel(SSL_new(context.get()), SSL_free);
        Require(bool(channel) && SSL_set_fd(channel.get(), socket.fd) == 1, "SSL fd failed");
        if (SSL_accept(channel.get()) != 1) {
            require_empty_bindings();
            std::cout << "TLS_REJECT participants=" << participants.Size() << " entities=0" << std::endl;
            ERR_clear_error();
            continue;
        }
        const auto principal = PeerPrincipal(channel.get());
        const auto request = ReadControl(channel.get());
        if (!request || request->kind != ControlKind::Hello) {
            require_empty_bindings();
            std::cout << "CONTROL_REJECT participants=" << participants.Size() << " entities=0" << std::endl;
            continue;
        }
        const bool reload_valid = configuration.Load(ReadConfig(argv[6])).empty();
        const auto result = AdmitControlPeer(participants, principal, request->Payload());
        if (!result.ref) {
            const std::array<uint8_t, 1> rejected{0};
            const auto reply = EncodeControl(ControlKind::Refused, rejected);
            WriteExact(channel.get(), reply->Bytes());
            require_empty_bindings();
            std::cout << "VERSION_REJECT participants=" << participants.Size() << " entities=0" << std::endl;
            continue;
        }
        // The sender comes from this verified TLS exchange, not request bytes.
        const auto life=bindings.SpawnBinding(*result.ref,combat::Team::BlackOps,100);
        Require(bool(life),"authenticated entity binding failed");
        const auto bound=bindings.Resolve(*result.ref);
        Require(bound && bound->life==*life && bound->last_sequence==0,"binding not fresh");
        if (previous_owner && previous_life) {
            Require(life->entity!=previous_life->entity,"reconnect inherited entity");
            Require(!bindings.Unbind(*previous_owner) && bool(bindings.Resolve(*result.ref)),
                    "delayed disconnect removed replacement");
            const auto stale_owner=bindings.ApplyResolvedShot(*previous_owner,
                {*life,1,combat::Impact::Miss,{},0});
            Require(stale_owner.binding==combat::BindingStatus::InvalidParticipant && !stale_owner.combat,
                    "previous authenticated exchange retained control");
            const auto stale_life=bindings.ApplyResolvedShot(*result.ref,
                {*previous_life,1,combat::Impact::Miss,{},0});
            Require(stale_life.binding==combat::BindingStatus::StaleLife && !stale_life.combat,
                    "new channel promoted old entity reference");
        }
        // Server-only fixture: no weapon, origin, target or damage is read
        // from Hello. The backend is explicitly empty, not native geometry.
        const uint64_t server_ms=result.ref->connection*1000;
        const combat::WeaponProfile profile{9001,100,1000,10,40};
        const combat::AcceptedPose pose{{1,2,3},{0,0,1},server_ms};
        Require(firing.Equip(*result.ref,*life,profile,2) &&
                firing.SetAcceptedPose(*result.ref,*life,pose),"server shot state rejected");
        unsigned queries=0;
        const auto empty_scene=[&](const combat::ShotQuery& query)->std::optional<combat::Contact> {
            ++queries;
            Require(query.source==*life && query.weapon==profile.weapon && query.origin==pose.origin &&
                    query.direction==pose.direction && query.max_distance==profile.max_distance,
                    "query did not use server state");
            return combat::Contact{};
        };
        const auto expect_miss=[&](const combat::PipelineResult& decision) {
            Require(decision.status==combat::PipelineStatus::Committed && decision.outcome &&
                    decision.outcome->binding==combat::BindingStatus::Resolved &&
                    decision.outcome->combat==combat::ShotStatus::Miss,"server miss not committed");
        };
        expect_miss(firing.Fire(*result.ref,{*life,1},server_ms,empty_scene));
        Require(firing.Fire(*result.ref,{*life,1},server_ms+1,empty_scene).status==combat::PipelineStatus::InvalidSequence,
                "duplicate intent reached backend");
        Require(firing.Fire(*result.ref,{*life,2},server_ms+50,empty_scene).status==combat::PipelineStatus::Cooldown,
                "cadence not enforced");
        Require(firing.Fire(*result.ref,{*life,2},server_ms+100,empty_scene).status==combat::PipelineStatus::InvalidSequence,
                "cooldown refusal became valid by replay");
        expect_miss(firing.Fire(*result.ref,{*life,3},server_ms+100,empty_scene));
        Require(firing.Fire(*result.ref,{*life,4},server_ms+200,empty_scene).status==combat::PipelineStatus::NoAmmo,
                "empty weapon reached backend");
        const auto fire_state=firing.Inspect(*result.ref);
        Require(fire_state && fire_state->ammo==0 && fire_state->last_attempt==4 && queries==2,
                "shot resources or backend query count incorrect");
        const auto wire = EncodeParticipant(*result.ref);
        Require(bool(wire), "reference encoding failed");
        const auto reply = EncodeControl(ControlKind::Assigned, *wire);
        Require(reply && WriteExact(channel.get(), reply->Bytes().first(3)) &&
                WriteExact(channel.get(), reply->Bytes().subspan(3)), "reply failed");
        const bool admin = configuration.AllowsAdmin(participants, *result.ref);
        // Ending this authenticated exchange removes only its own participant.
        Require(participants.Remove(*result.ref), "remove failed");
        Require(!bindings.Resolve(*result.ref),"disconnected entity remained accessible before sweep");
        const auto revoked=bindings.ApplyResolvedShot(*result.ref,{*life,2,combat::Impact::Miss,{},0});
        Require(revoked.binding==combat::BindingStatus::InvalidParticipant && !revoked.combat,
                "removed channel retained entity control");
        Require(!firing.Inspect(*result.ref) &&
                firing.Fire(*result.ref,{*life,5},server_ms+201,empty_scene).status==combat::PipelineStatus::InvalidParticipant,
                "removed channel retained firing state");
        Require(bindings.SweepDisconnected()==1 && bindings.SweepDisconnected()==0,"binding cleanup failed");
        require_empty_bindings();
        previous_owner=result.ref;
        previous_life=life;
        std::cout << "ADMITTED principal=" << Hex(principal) << " connection=" << result.ref->connection
                  << " slot=" << unsigned(result.ref->slot) << " remaining=" << participants.Size()
                  << " admin=" << admin << " config_revision=" << configuration.Revision()
                  << " reload=" << (reload_valid ? "valid" : "invalid")
                  << " entity=" << life->entity.value << " generation=" << life->generation
                  << " binding_revoked=1 entities=0 pipeline_queries=" << queries
                  << " ammo=0 replay_refused=1 cooldown_refused=1 pipeline_revoked=1" << std::endl;
    }
    return 0;
}
int Client(char** argv) {
    auto context = MakeContext(false, argv[2], argv[3], argv[4]);
    Socket socket{::socket(AF_INET, SOCK_STREAM, 0)};
    Require(socket.fd >= 0, "socket failed");
    SetTimeout(socket.fd);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(uint16_t(std::stoi(argv[5])));
    Require(connect(socket.fd, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0, "connect failed");
    Channel channel(SSL_new(context.get()), SSL_free);
    Require(bool(channel) && SSL_set_fd(channel.get(), socket.fd) == 1, "SSL fd failed");
    Require(SSL_set1_host(channel.get(), argv[6]) == 1, "hostname configuration failed");
    Require(SSL_connect(channel.get()) == 1, "TLS handshake rejected");
    Require(Hex(PeerPrincipal(channel.get())) == argv[7], "server pin rejected");
    auto hello = EncodeHello();
    if (std::string(argv[8]) == "old-version") hello[4] = 0;
    auto request = EncodeControl(ControlKind::Hello, hello);
    Require(bool(request), "hello encoding failed");
    if (std::string(argv[8]) == "invalid-frame") request->bytes[7] = 255;
    if (std::string(argv[8]) == "fragmented") {
        for (const auto byte : request->Bytes()) {
            const std::array<uint8_t, 1> part{byte};
            Require(WriteExact(channel.get(), part), "hello fragment failed");
        }
    } else Require(WriteExact(channel.get(), request->Bytes()), "hello write failed");
    const auto reply = ReadControl(channel.get());
    Require(bool(reply), "admission read failed");
    Require(reply->kind == ControlKind::Assigned, "version rejected");
    auto ref = DecodeParticipant(reply->Payload());
    Require(bool(ref), "invalid reference");
    std::cout << "ACCEPTED connection=" << ref->connection << " slot=" << unsigned(ref->slot) << std::endl;
    return 0;
}
int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);
    try {
        if (argc == 7 && std::string(argv[1]) == "server") return Server(argv);
        if (argc == 9 && std::string(argv[1]) == "client") return Client(argv);
        throw std::runtime_error("invalid probe arguments");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
