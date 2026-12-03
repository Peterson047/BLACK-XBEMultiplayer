#include "net/tdm/discovery.h"
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>
#include <cstdio>

using namespace net::tdm::discovery;
namespace {
using Clock=std::chrono::steady_clock;
Result Next(Browser& browser,bool expired=false) {
    const auto deadline=Clock::now()+std::chrono::seconds(3);
    while(Clock::now()<deadline){if(auto result=browser.Poll()){if(result->expired==expired)return *result;}std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    assert(false&&"discovery result timeout");return {};
}
struct Socket {
    int fd=socket(AF_INET,SOCK_DGRAM,0);
    uint16_t port=0;
    explicit Socket(const char* ip="127.0.0.1",uint16_t wanted=0){
        assert(fd>=0);timeval timeout{2,0};assert(setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout)==0);
        sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(wanted);assert(inet_pton(AF_INET,ip,&address.sin_addr)==1);
        assert(bind(fd,reinterpret_cast<sockaddr*>(&address),sizeof address)==0);socklen_t size=sizeof address;assert(getsockname(fd,reinterpret_cast<sockaddr*>(&address),&size)==0);port=ntohs(address.sin_port);
    }
    ~Socket(){close(fd);}
};
void Send(Socket& socket,const sockaddr_in& target,std::span<const uint8_t> bytes){assert(sendto(socket.fd,bytes.data(),bytes.size(),0,reinterpret_cast<const sockaddr*>(&target),sizeof target)==ssize_t(bytes.size()));}
}
int main(){
    const auto query=*EncodeQuery(0x0807060504030201ULL);assert(query[8]==1&&query[15]==8&&DecodeQuery(query)==0x0807060504030201ULL);
    assert(!EncodeQuery(0));for(unsigned i=0;i<8;++i){auto bad=query;bad[i]^=128;assert(!DecodeQuery(bad));}
    Metadata metadata{"Servidor São Paulo",1,8,3,1508};const auto response=*EncodeResponse({42,metadata});
    const auto decoded=DecodeResponse(response.Bytes());assert(decoded&&decoded->nonce==42&&decoded->metadata==metadata);
    auto cemetery=metadata;cemetery.map=2;
    const auto cemetery_wire=EncodeResponse({43,cemetery});assert(cemetery_wire);
    const auto cemetery_decoded=DecodeResponse(cemetery_wire->Bytes());
    assert(cemetery_decoded&&cemetery_decoded->metadata==cemetery);
    for(const uint8_t id:{uint8_t(0),uint8_t(3),uint8_t(255)}){
        auto unknown=metadata;unknown.map=id;assert(!EncodeResponse({1,unknown}));
        auto bad=response;bad.bytes[7]=id;assert(!DecodeResponse(bad.Bytes()));
    }
    for(size_t index:{size_t(0),size_t(4),size_t(5),size_t(6),size_t(7),size_t(18),size_t(19)}){auto bad=response;bad.bytes[index]=255;assert(!DecodeResponse(bad.Bytes()));}
    assert(!DecodeResponse(response.Bytes().first(response.size-1)));
    for(const std::string& name:{std::string(65,'x'),std::string("bad\nname"),std::string("bad\x1b[31m"),std::string("\xc0\xaf"),std::string("\xe2\x80\xae")}){auto bad=metadata;bad.name=name;assert(!EncodeResponse({1,bad}));}
    assert(Normalize({"127.0.0.1",1508})==Endpoint({"127.0.0.1",1508}));assert(!Normalize({"localhost",1508})&&!Normalize({"127.0.0.1",0}));
    {
        const auto folder=std::filesystem::temp_directory_path()/("tdm-favorites-"+std::to_string(getpid()));
        std::filesystem::create_directory(folder);const auto path=folder/"favorites.txt";
        Favorites favorites(path.string());std::string error;
        assert(favorites.Add({"127.0.0.1",1508})&&!favorites.Add({"127.0.0.1",1508})&&!favorites.Add({"example.com",1508}));
        assert(favorites.Save(error));Favorites loaded(path.string());assert(loaded.Load(error)&&loaded.Entries()==favorites.Entries());
        for(const std::string& bad:{std::string("bad\n"),std::string("TDM-FAVORITES 1\n127.0.0.1:1508\n127.0.0.1:1508\n"),std::string("TDM-FAVORITES 1\n127.0.0.1:65536\n"),std::string(65537,'x')}){
            {std::ofstream file(path);file<<bad;}assert(!loaded.Load(error)&&loaded.Entries()==favorites.Entries());
        }
        for(unsigned i=1;i<128;++i)assert(favorites.Add({"127.0.0.1",uint16_t(1508+i)}));
        assert(!favorites.Add({"127.0.0.2",1508}));assert(favorites.Save(error)&&loaded.Load(error)&&loaded.Entries().size()==128);
        assert(loaded.Remove({"127.0.0.1",1508})&&!loaded.Remove({"127.0.0.1",1508}));
        assert(std::distance(std::filesystem::directory_iterator(folder),std::filesystem::directory_iterator{})==1);std::filesystem::remove_all(folder);
    }
    {
        Responder responder({"127.0.0.1",0,metadata});Browser browser({200,300});std::string error;
        assert(responder.Start(error)&&browser.Start(error));const Endpoint endpoint{"127.0.0.1",responder.Port()};
        assert(browser.Query(endpoint));const auto result=Next(browser);assert(result.metadata==metadata&&result.endpoint==Endpoint({"127.0.0.1",1508})&&result.ping_ms<=200&&result.nonce);
        auto updated=metadata;updated.players=4;assert(responder.SetMetadata(updated)&&browser.Query(endpoint));assert(Next(browser).metadata.players==4);
        const auto expired=Next(browser,true);assert(expired.endpoint==result.endpoint);
        const auto before=Clock::now();browser.Stop();responder.Stop();assert(Clock::now()-before<std::chrono::seconds(1));
        assert(!browser.Query(endpoint));assert(responder.Start(error)&&browser.Start(error));assert(browser.Query({"127.0.0.1",responder.Port()}));assert(Next(browser).metadata.players==4);
        browser.Stop();responder.Stop();
    }
    {
        // Direct replies must match both nonce and the original UDP endpoint.
        Socket fake,wrong,wrong_ip("127.0.0.2",fake.port);Browser browser({400,1000});std::string error;assert(browser.Start(error)&&browser.Query({"127.0.0.1",fake.port}));
        std::array<uint8_t,256> received{};sockaddr_in from{};socklen_t size=sizeof from;
        const auto count=recvfrom(fake.fd,received.data(),received.size(),0,reinterpret_cast<sockaddr*>(&from),&size);assert(count==16);
        const auto nonce=*DecodeQuery(std::span(received).first(size_t(count)));
        const auto advertised=*EncodeResponse({nonce,metadata});const auto wrong_nonce=*EncodeResponse({nonce+1,metadata});
        Send(wrong,from,advertised.Bytes());Send(wrong_ip,from,advertised.Bytes());Send(fake,from,wrong_nonce.Bytes());std::this_thread::sleep_for(std::chrono::milliseconds(40));assert(!browser.Poll());
        Send(fake,from,advertised.Bytes());assert(Next(browser).nonce==nonce);browser.Stop();
    }
    {
        // Broadcast correlation remains open for different responding addresses.
        Socket first("127.0.0.1"),second("127.0.0.2",first.port);Browser browser({400,1000});std::string error;
        assert(browser.Start(error)&&browser.Query({"127.0.0.1",first.port},true));
        std::array<uint8_t,256> received{};sockaddr_in from{};socklen_t size=sizeof from;
        const auto count=recvfrom(first.fd,received.data(),received.size(),0,reinterpret_cast<sockaddr*>(&from),&size);assert(count==16);
        const auto nonce=*DecodeQuery(std::span(received).first(size_t(count)));const auto reply=*EncodeResponse({nonce,metadata});
        Send(first,from,reply.Bytes());Send(second,from,reply.Bytes());const auto a=Next(browser),b=Next(browser);
        assert(a.endpoint.address!=b.endpoint.address&&a.nonce==nonce&&b.nonce==nonce);browser.Stop();
    }
    {
        // Exercise an actual limited broadcast on loopback, not the user's LAN.
        Responder responder({"0.0.0.0",0,metadata});Browser browser({500,1000});std::string error;
        assert(responder.Start(error)&&browser.Start(error));assert(browser.Query({"127.255.255.255",responder.Port()},true));
        assert(Next(browser).metadata==metadata);browser.Stop();responder.Stop();
    }
    {
        Responder responder({"127.0.0.1",0,metadata});std::string error;assert(responder.Start(error));Socket client;
        timeval timeout{0,250000};assert(setsockopt(client.fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout)==0);
        sockaddr_in target{};target.sin_family=AF_INET;target.sin_port=htons(responder.Port());target.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        for(uint64_t nonce=1;nonce<=10;++nonce)Send(client,target,*EncodeQuery(nonce));
        unsigned replies=0;std::array<uint8_t,256> bytes{};
        for(;;){const auto count=recv(client.fd,bytes.data(),bytes.size(),0);if(count<0)break;assert(DecodeResponse(std::span(bytes).first(size_t(count))));++replies;}
        assert(replies==4);responder.Stop(); // Per-source fixed window rate bound.
    }
    std::puts("TDM discovery: strict public codec, atomic favorites, asynchronous UDP/direct/broadcast, origin checks, expiry and worker lifecycle passed");
}
