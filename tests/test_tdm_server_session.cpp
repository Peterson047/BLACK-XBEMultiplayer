#include <cassert>
#include <cstdio>
#include "net/tdm/server_session.h"
using namespace net::tdm;
static gameplay::Frame Frame(gameplay::Kind kind,std::span<const uint8_t> payload) {
    gameplay::Reader reader;const auto encoded=gameplay::Encode(kind,payload);assert(encoded);
    const auto read=reader.Feed(encoded->Bytes());assert(read.frame);return *read.frame;
}
static gameplay::Frame Decode(const ServerSession::Result& result) {
    assert(result.reply);gameplay::Reader reader;return *reader.Feed(result.reply->Bytes()).frame;
}
int main() {
    ServerRunId run;run.bytes[0]=1;ServerSession server(run,false);
    auto backend=[](const combat::ShotQuery&)->std::optional<combat::Contact>{return combat::Contact{};};
    std::array<gameplay::Assigned,8> assigned;
    for (uint64_t i=0;i<8;++i) {
        PrincipalId principal;principal.bytes[0]=uint8_t(i+1);
        assert(server.Connected(i+1,principal,10));assert(!server.Owner(i+1));
        const auto reply=server.Receive(i+1,Frame(gameplay::Kind::Hello,gameplay::EncodeHello()),20,backend);
        assert(!reply.close);assigned[i]=*gameplay::DecodeAssigned(Decode(reply).Payload());
        assert(assigned[i].owner.slot==i);
        assert(assigned[i].team==(i%2?combat::Team::SeventhWave:combat::Team::BlackOps));
    }
    assert(server.Size()==8);
    PrincipalId ninth;ninth.bytes[0]=9;assert(server.Connected(9,ninth,20));
    auto full=server.Receive(9,Frame(gameplay::Kind::Hello,gameplay::EncodeHello()),21,backend);
    assert(full.close && Decode(full).payload[0]==2 && server.Size()==8);
    const auto first=assigned[0];
    assert(server.Equip(first.owner,{1,100,1000,10,40},2));
    assert(server.SetAcceptedPose(first.owner,{{0,0,0},{0,0,1},100}));
    size_t calls=0;
    auto hit=[&](const combat::ShotQuery& query)->std::optional<combat::Contact>{
        ++calls;assert(query.source==first.life);return combat::Contact{combat::Impact::Hit,assigned[1].life,2};
    };
    auto shoot=[&](uint64_t token,combat::LifeRef life,uint64_t seq,uint64_t now) {
        return server.Receive(token,Frame(gameplay::Kind::Shot,*gameplay::EncodeShot({life,seq})),now,hit);
    };
    // Forging another player's life cannot change sender identity or consume ammo.
    auto forged=gameplay::DecodeReply(Decode(shoot(1,assigned[1].life,1,100)).Payload());
    assert(forged->status==combat::PipelineStatus::StaleLife && calls==0 && forged->ammo==2);
    auto shot=gameplay::DecodeReply(Decode(shoot(1,first.life,1,100)).Payload());
    assert(shot->combat==combat::ShotStatus::Hit && shot->ammo==1 && calls==1);
    assert(server.State(assigned[1].owner)->health==90);
    assert(gameplay::DecodeReply(Decode(shoot(1,first.life,1,200)).Payload())->status==combat::PipelineStatus::InvalidSequence);
    assert(calls==1);
    assert(server.ResetMap());assert(server.Size()==8);
    const auto next=*server.Assignment(1);assert(next.owner==first.owner && next.life!=first.life);
    assert(server.Snapshot().map_epoch==2 && !server.Snapshot().entries[0]->has_pose);
    assert(gameplay::DecodeReply(Decode(shoot(1,first.life,2,300)).Payload())->status==combat::PipelineStatus::StaleLife);
    assert(server.Disconnected(1));assert(!server.Disconnected(1));assert(!server.State(first.owner));
    PrincipalId again;again.bytes[0]=1;assert(server.Connected(10,again,400));
    auto reconnect=server.Receive(10,Frame(gameplay::Kind::Hello,gameplay::EncodeHello()),401,backend);
    const auto replacement=*gameplay::DecodeAssigned(Decode(reconnect).Payload());
    assert(replacement.owner.slot==first.owner.slot && replacement.owner!=first.owner && replacement.life!=next.life);
    assert(!server.Disconnected(1));assert(server.State(replacement.owner));
    assert(!server.Connected(10,again,500));
    // A second connection with an already active principal is refused.
    assert(server.Connected(11,again,500));
    auto duplicate=server.Receive(11,Frame(gameplay::Kind::Hello,gameplay::EncodeHello()),501,backend);
    assert(duplicate.close && Decode(duplicate).payload[0]==3 && server.Size()==8);
    const std::array<uint8_t,1> zero{0};
    auto state=server.Receive(10,Frame(gameplay::Kind::StateRequest,zero),502,backend);
    assert(gameplay::DecodeSnapshot(Decode(state).Payload())->entries[0]->owner==replacement.owner);
    // Server-only frames and duplicate Hello terminate only their channel.
    auto bad=server.Receive(10,Frame(gameplay::Kind::Hello,gameplay::EncodeHello()),503,backend);
    assert(bad.close && server.Size()==7 && server.State(assigned[1].owner));
    PrincipalId pending;pending.bytes[0]=12;assert(server.Connected(12,pending,600));
    assert(!server.HelloExpired(12,599));assert(!server.HelloExpired(12,3599));assert(server.HelloExpired(12,3600));
    // TLS handshakes may complete in a different order from socket acceptance.
    ServerSession reordered(run,false);PrincipalId p1,p2;p1.bytes[0]=1;p2.bytes[0]=2;
    assert(reordered.Connected(200,p1,0));assert(reordered.Connected(100,p2,0));
    assert(!reordered.Connected(100,p2,0));
    auto late=server.Receive(12,Frame(gameplay::Kind::Hello,gameplay::EncodeHello()),3600,backend);
    assert(late.close && !server.Owner(12) && server.Size()==7);
    const auto pong=server.Receive(2,Frame(gameplay::Kind::Ping,gameplay::EncodeNonce(123)),4000,backend);
    assert(gameplay::DecodeNonce(Decode(pong).Payload())==123);
    ServerSession reentrant(run,false);assert(reentrant.Connected(1,p1,0));
    auto joined=reentrant.Receive(1,Frame(gameplay::Kind::Hello,gameplay::EncodeHello()),1,backend);
    auto owned=*gameplay::DecodeAssigned(Decode(joined).Payload());
    assert(reentrant.Equip(owned.owner,{1,100,1000,10,40},1));
    assert(reentrant.SetAcceptedPose(owned.owner,{{0,0,0},{0,0,1},10}));
    auto removed=reentrant.Receive(1,Frame(gameplay::Kind::Shot,*gameplay::EncodeShot({owned.life,1})),10,
        [&](const combat::ShotQuery&)->std::optional<combat::Contact>{
            assert(reentrant.Disconnected(1));return combat::Contact{};
        });
    auto revoked=*gameplay::DecodeReply(Decode(removed).Payload());
    assert(revoked.status==combat::PipelineStatus::Committed);
    assert(revoked.binding==combat::BindingStatus::InvalidParticipant && !revoked.combat && reentrant.Size()==0);
    std::puts("TDM session: eight owners, routed shots, reconnect, map reset and channel isolation passed");
}
