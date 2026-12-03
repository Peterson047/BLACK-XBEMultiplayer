#include "net/tdm/tls_transport.h"
#include <openssl/ssl.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cassert>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <thread>
#include <vector>

using namespace net::tdm;
namespace transport=net::tdm::tls;
namespace wire=net::tdm::gameplay;
namespace {
using Clock=std::chrono::steady_clock;
struct Client {
    SSL_CTX* context=nullptr;SSL* ssl=nullptr;int fd=-1;
    Client(uint16_t port,char** argv) {
        context=SSL_CTX_new(TLS_client_method());assert(context);
        assert(SSL_CTX_set_min_proto_version(context,TLS1_3_VERSION)==1);
        assert(SSL_CTX_load_verify_locations(context,argv[1],nullptr)==1);
        assert(SSL_CTX_use_certificate_chain_file(context,argv[4])==1);
        assert(SSL_CTX_use_PrivateKey_file(context,argv[5],SSL_FILETYPE_PEM)==1);
        SSL_CTX_set_verify(context,SSL_VERIFY_PEER,nullptr);
        fd=socket(AF_INET,SOCK_STREAM,0);assert(fd>=0);
        timeval timeout{3,0};assert(setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout)==0);
        assert(setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof timeout)==0);
        sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(port);address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        assert(connect(fd,reinterpret_cast<sockaddr*>(&address),sizeof address)==0);
        ssl=SSL_new(context);assert(ssl&&SSL_set_fd(ssl,fd)==1&&SSL_set1_host(ssl,"localhost")==1);
        assert(SSL_connect(ssl)==1);
    }
    ~Client(){if(ssl)SSL_free(ssl);if(context)SSL_CTX_free(context);if(fd>=0)close(fd);}
    bool Write(std::span<const uint8_t> bytes) {
        while(!bytes.empty()){size_t count=0;if(SSL_write_ex(ssl,bytes.data(),bytes.size(),&count)!=1)return false;bytes=bytes.subspan(count);}return true;
    }
    wire::Frame Read() {
        wire::Reader reader;
        for(;;){std::array<uint8_t,648> bytes{};size_t count=0;assert(SSL_read_ex(ssl,bytes.data(),reader.Needed(),&count)==1);auto result=reader.Feed(std::span(bytes).first(count));assert(!result.rejected);if(result.frame)return *result.frame;}
    }
};
transport::Event Next(transport::Server& server) {
    const auto deadline=Clock::now()+std::chrono::seconds(3);
    while(Clock::now()<deadline){if(auto event=server.Poll())return *event;std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    assert(false&&"transport event timeout");return {};
}
}
int main(int argc,char** argv){
    assert(argc==6); // ca, server cert, server key, client cert, client key
    std::signal(SIGPIPE,SIG_IGN); // Test-client OpenSSL writes only.
    transport::Server server({"127.0.0.1",0,argv[2],argv[3],argv[1]});
    std::string error;assert(server.Start(error)&&server.Port()!=0);
    Client first(server.Port(),argv),second(server.Port(),argv);
    const auto connected_a=Next(server),connected_b=Next(server);
    assert(connected_a.kind==transport::EventKind::Connected&&connected_b.kind==transport::EventKind::Connected);
    assert(connected_a.id&&connected_b.id>connected_a.id&&connected_a.principal.Valid()&&connected_a.principal==connected_b.principal);
    const auto hello=*wire::Encode(wire::Kind::Hello,wire::EncodeHello());
    for(const auto byte:hello.Bytes()){const std::array<uint8_t,1> part{byte};assert(first.Write(part));}
    auto event=Next(server);assert(event.kind==transport::EventKind::Frame&&event.id==connected_a.id&&wire::CompatibleHello(event.frame.Payload()));
    const auto nonce=wire::EncodeNonce(42);const auto ping=*wire::Encode(wire::Kind::Ping,nonce);
    std::vector<uint8_t> coalesced(ping.Bytes().begin(),ping.Bytes().end());coalesced.insert(coalesced.end(),ping.Bytes().begin(),ping.Bytes().end());
    assert(second.Write(coalesced));
    for(unsigned i=0;i<2;++i){event=Next(server);assert(event.kind==transport::EventKind::Frame&&event.id==connected_b.id&&event.frame.kind==wire::Kind::Ping);}
    auto malformed=hello;malformed.bytes[0]='X';assert(first.Write(malformed.Bytes()));
    event=Next(server);assert(event.kind==transport::EventKind::Disconnected&&event.id==connected_a.id);
    assert(second.Write(ping.Bytes()));event=Next(server);assert(event.kind==transport::EventKind::Frame&&event.id==connected_b.id);
    const auto pong=*wire::Encode(wire::Kind::Pong,nonce);assert(server.Send(connected_b.id,pong));server.Close(connected_b.id);
    const auto reply=second.Read();assert(reply.kind==wire::Kind::Pong&&wire::DecodeNonce(reply.Payload())==42);
    event=Next(server);assert(event.kind==transport::EventKind::Disconnected&&event.id==connected_b.id);
    assert(!server.Send(connected_b.id,pong));
    // Fill the bounded event backlog without polling. The terminal event must
    // survive overflow after an already delivered Connected event.
    Client flooded(server.Port(),argv);const auto connected_c=Next(server);assert(connected_c.kind==transport::EventKind::Connected);
    std::vector<uint8_t> flood;for(unsigned i=0;i<300;++i)flood.insert(flood.end(),ping.Bytes().begin(),ping.Bytes().end());
    (void)flooded.Write(flood);std::this_thread::sleep_for(std::chrono::milliseconds(150));
    unsigned frame_count=0,disconnect_count=0;
    const auto deadline=Clock::now()+std::chrono::seconds(3);
    while(Clock::now()<deadline&&!disconnect_count){event=Next(server);assert(event.id==connected_c.id);if(event.kind==transport::EventKind::Frame)++frame_count;else{assert(event.kind==transport::EventKind::Disconnected);++disconnect_count;}}
    assert(frame_count<=256&&disconnect_count==1);
    Client stopped(server.Port(),argv);const auto connected_d=Next(server);assert(connected_d.kind==transport::EventKind::Connected);
    server.Stop();event=Next(server);assert(event.kind==transport::EventKind::Disconnected&&event.id==connected_d.id);
    assert(!server.Poll());
    std::puts("TDM TLS transport: concurrent peers, fragmented/coalesced frames, isolation, drain and reserved terminal events passed");
}
