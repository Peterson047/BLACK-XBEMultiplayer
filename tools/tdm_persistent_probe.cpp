// Development-only Linux transport/session harness. No native game backend.
#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <thread>
#include <openssl/rand.h>
#include "net/tdm/tls_transport.h"
#include "net/tdm/server_session.h"
namespace {
volatile std::sig_atomic_t stopping=0;
void Stop(int) {stopping=1;}
uint64_t Now() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
}
int main(int argc,char** argv) {
    if(argc!=4) {std::cerr<<"usage: probe certificate private_key ca\n";return 2;}
    using namespace net::tdm;
    ServerRunId run;if(RAND_bytes(run.bytes.data(),int(run.bytes.size()))!=1)return 3;
    ServerSession session(run,false);
    tls::Options options;options.certificate=argv[1];options.private_key=argv[2];options.ca=argv[3];
    tls::Server transport(options);std::string error;
    if(!transport.Start(error)) {std::cerr<<error<<'\n';return 4;}
    std::signal(SIGTERM,Stop);std::signal(SIGINT,Stop);
    std::cout<<"PORT "<<transport.Port()<<std::endl;
    std::array<uint64_t,10> tokens{};
    while(!stopping) {
        while(const auto event=transport.Poll()) {
            const auto now=Now();
            if(event->kind==tls::EventKind::Connected) {
                if(!session.Connected(event->id,event->principal,now))transport.Close(event->id);
                else for(auto& token:tokens)if(!token){token=event->id;break;}
            } else if(event->kind==tls::EventKind::Disconnected) {
                session.Disconnected(event->id);for(auto& token:tokens)if(token==event->id)token=0;
            } else {
                if(event->frame.kind==gameplay::Kind::RootRequest) {
                    const auto owner=session.Owner(event->id);
                    if(!owner||!session.State(*owner)||event->frame.payload[0]) {
                        session.Disconnected(event->id);transport.Close(event->id);continue;
                    }
                    // Protocol fixture only: no native movement/root authority.
                    const auto snapshot=session.Snapshot();motion::RootState roots;
                    roots.run=snapshot.run;roots.map_epoch=snapshot.map_epoch;roots.revision=snapshot.revision;
                    for(const auto& entry:snapshot.entries)if(entry)
                        roots.entries[entry->owner.slot]=motion::RootEntry{entry->owner,entry->life,{0,0,0},0,0,0};
                    const auto payload=motion::EncodeRootState(roots);
                    const auto encoded=payload?gameplay::Encode(gameplay::Kind::RootState,*payload):std::nullopt;
                    if(!encoded||!transport.Send(event->id,*encoded))transport.Close(event->id);
                    continue;
                }
                if(event->frame.kind==gameplay::Kind::Input) {
                    // The reusable protocol fixture does not simulate movement.
                    session.Disconnected(event->id);transport.Close(event->id);continue;
                }
                const auto result=session.Receive(event->id,event->frame,now,
                    [](const combat::ShotQuery&)->std::optional<combat::Contact>{return combat::Contact{};});
                if(result.reply && !transport.Send(event->id,*result.reply))transport.Close(event->id);
                if(result.close)transport.Close(event->id);
                // Explicit development fixture, not production equipment/movement.
                if(event->frame.kind==gameplay::Kind::Hello)if(const auto owner=session.Owner(event->id)) {
                    session.Equip(*owner,{9201,100,60000,10,40},3);
                    session.SetAcceptedPose(*owner,{{0,0,0},{0,0,1},now});
                }
            }
        }
        for(auto& token:tokens)if(token && session.HelloExpired(token,Now())) {
            session.Disconnected(token);transport.Close(token);token=0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    transport.Stop();
}
