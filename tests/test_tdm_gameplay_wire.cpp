#include "net/tdm/gameplay_wire.h"
#include <cassert>
#include <cstdio>
#include <limits>
#include <vector>

using namespace net::tdm;
namespace wire=net::tdm::gameplay;
using namespace net::tdm::combat;
namespace {
ServerRunId Run(){ServerRunId run;run.bytes[0]=9;return run;}
ParticipantRef Owner(uint8_t slot){return {Run(),uint64_t(slot)+1,slot};}
void Put64(auto& bytes,size_t at,uint64_t value){for(unsigned i=0;i<8;++i)bytes[at+i]=uint8_t(value>>(8*i));}
}
int main(){
    const auto hello=wire::EncodeHello();
    assert(wire::CompatibleHello(hello)&&hello[4]==5&&hello[8]==63);
    assert(!wire::CompatibleHello(net::tdm::EncodeHello()));
    auto version4=hello;version4[4]=4;version4[8]=31;assert(!wire::CompatibleHello(version4));
    auto version3=hello;version3[4]=3;version3[8]=15;assert(!wire::CompatibleHello(version3));
    auto version2=hello;version2[4]=2;version2[8]=7;assert(!wire::CompatibleHello(version2));
    assert(wire::PayloadSize(wire::Kind::Input)==44&&wire::PayloadSize(wire::Kind::RootState)==553&&wire::PayloadSize(wire::Kind::RootRequest)==1);
    for(size_t i=0;i<hello.size();++i){auto bad=hello;bad[i]^=0x80;assert(!wire::CompatibleHello(bad));}
    assert(!wire::CompatibleHello(std::span(hello).first(15)));
    for(unsigned raw=0;raw<256;++raw){
        const auto kind=wire::Kind(raw);const auto size=wire::PayloadSize(kind);
        std::array<uint8_t,640> payload{};const auto encoded=wire::Encode(kind,std::span(payload).first(size));
        if(raw<1||raw>26){assert(!size&&!encoded);continue;}
        assert(encoded&&encoded->size==size+8&&encoded->bytes[0]=='T'&&encoded->bytes[3]=='2');
        assert(!wire::Encode(kind,std::span(payload).first(size-1)));
        wire::Reader reader;assert(reader.Needed()==8&&!reader.Incomplete());
        for(size_t i=0;i<encoded->size;++i){
            const auto result=reader.Feed(encoded->Bytes().subspan(i,1));
            assert(result.consumed==1&&!result.rejected);
            assert(bool(result.frame)==(i+1==encoded->size));
            if(result.frame)assert(result.frame->kind==kind&&result.frame->Payload().size()==size);
        }
        assert(reader.Needed()==8&&!reader.Incomplete());
        assert(wire::ClientCanSend(kind)!=wire::ServerCanSend(kind));
    }
    auto frame=*wire::Encode(wire::Kind::Hello,hello);
    std::vector<uint8_t> together(frame.Bytes().begin(),frame.Bytes().end());together.insert(together.end(),frame.Bytes().begin(),frame.Bytes().end());
    wire::Reader reader;auto first=reader.Feed(together);assert(first.frame&&first.consumed==frame.size);
    assert(reader.Feed(std::span(together).subspan(first.consumed)).frame);
    for(size_t index: {size_t(0),size_t(3),size_t(4),size_t(5),size_t(6),size_t(7)}){
        auto bad=frame;bad.bytes[index]=255;wire::Reader rejected;auto result=rejected.Feed(bad.Bytes());assert(result.rejected&&!result.frame);
        result=rejected.Feed(frame.Bytes());assert(result.rejected&&!result.consumed&&!result.frame&&rejected.Needed()==0);
    }
    wire::Assigned assigned{Owner(3),{{0x0807060504030201ULL},0x1817161514131211ULL},Team::SeventhWave};
    auto assigned_bytes=*wire::EncodeAssigned(assigned);assert(assigned_bytes[24]==3&&assigned_bytes[25]==1&&assigned_bytes[32]==8&&assigned_bytes[33]==0x11);
    auto decoded=wire::DecodeAssigned(assigned_bytes);assert(decoded&&decoded->owner==assigned.owner&&decoded->life==assigned.life&&decoded->team==assigned.team);
    assigned_bytes[41]=2;assert(!wire::DecodeAssigned(assigned_bytes));assigned_bytes=*wire::EncodeAssigned(assigned);assigned_bytes[24]=8;assert(!wire::DecodeAssigned(assigned_bytes));
    ShotIntent intent{assigned.life,0xffffffffffffffffULL};const auto shot=*wire::EncodeShot(intent);assert(shot[0]==1&&shot[7]==8&&shot[16]==255);
    const auto decoded_shot=wire::DecodeShot(shot);assert(decoded_shot&&decoded_shot->expected_life==intent.expected_life&&decoded_shot->sequence==intent.sequence);
    for(size_t at:{size_t(0),size_t(8),size_t(16)}){auto bad=shot;Put64(bad,at,0);assert(!wire::DecodeShot(bad));}
    assert(!wire::EncodeShot({intent.expected_life,0})&&!wire::DecodeShot(std::span(shot).first(23)));
    wire::Reply reply{1,PipelineStatus::Committed,BindingStatus::Resolved,ShotStatus::Hit,3};
    auto reply_bytes=*wire::EncodeReply(reply);auto decoded_reply=wire::DecodeReply(reply_bytes);
    assert(decoded_reply&&decoded_reply->sequence==1&&decoded_reply->status==reply.status&&decoded_reply->binding==reply.binding&&decoded_reply->combat==reply.combat&&decoded_reply->ammo==3);
    for(size_t at:{size_t(8),size_t(9),size_t(10)}){auto bad=reply_bytes;bad[at]=254;assert(!wire::DecodeReply(bad));}
    reply.status=PipelineStatus::Cooldown;assert(!wire::EncodeReply(reply));reply.binding.reset();reply.combat.reset();reply.sequence=0;assert(wire::EncodeReply(reply));
    reply.status=PipelineStatus::Committed;assert(!wire::EncodeReply(reply));reply.binding=BindingStatus::StaleLife;reply.combat=ShotStatus::Hit;assert(!wire::EncodeReply(reply));reply.combat.reset();assert(wire::EncodeReply(reply));
    reply.status=static_cast<PipelineStatus>(256);assert(!wire::EncodeReply(reply));reply.status=PipelineStatus::Committed;reply.binding=static_cast<BindingStatus>(256);assert(!wire::EncodeReply(reply));reply.binding=BindingStatus::Resolved;reply.combat=static_cast<ShotStatus>(-1);assert(!wire::EncodeReply(reply));
    wire::SnapshotState state;state.run=Run();state.map_epoch=0x0807060504030201ULL;state.revision=9;
    state.entries[5]=wire::SnapshotEntry{Owner(5),{{6},1},Team::SeventhWave,0,0,false,{},{}};
    state.entries[1]=wire::SnapshotEntry{Owner(1),{{2},3},Team::BlackOps,75.5f,12,true,{1,2,3},{0,0,1}};
    const auto snapshot=*wire::EncodeSnapshot(state);assert(snapshot.size()==505&&snapshot[16]==1&&snapshot[23]==8&&snapshot[32]==2&&snapshot[33]==1&&snapshot[92]==5);
    const auto decoded_state=wire::DecodeSnapshot(snapshot);assert(decoded_state&&decoded_state->map_epoch==state.map_epoch&&decoded_state->revision==9&&decoded_state->entries[1]->health==75.5f&&decoded_state->entries[5]->health==0);
    assert(wire::EncodeSnapshot(*decoded_state)==snapshot);
    for(size_t at:{size_t(32),size_t(33),size_t(33+25),size_t(33+58)}){auto bad=snapshot;bad[at]=255;assert(!wire::DecodeSnapshot(bad));}
    {auto bad=snapshot;bad[92]=1;assert(!wire::DecodeSnapshot(bad));bad=snapshot;bad.back()=1;assert(!wire::DecodeSnapshot(bad));}
    {auto bad=snapshot;Put64(bad,16,0);assert(!wire::DecodeSnapshot(bad));Put64(bad,16,1);Put64(bad,24,0);assert(!wire::DecodeSnapshot(bad));}
    {auto bad=state;bad.entries[1]->health=std::numeric_limits<float>::infinity();assert(!wire::EncodeSnapshot(bad));bad=state;bad.entries[1]->health=-1;assert(!wire::EncodeSnapshot(bad));bad=state;bad.entries[1]->direction={0,0,0};assert(!wire::EncodeSnapshot(bad));bad=state;bad.entries[5]->origin[0]=1;assert(!wire::EncodeSnapshot(bad));bad=state;bad.entries[5]->owner.run.bytes[0]=2;assert(!wire::EncodeSnapshot(bad));bad=state;bad.entries[5]->owner=Owner(1);assert(!wire::EncodeSnapshot(bad));}
    for(size_t at:{size_t(33+1),size_t(33+9),size_t(33+17)}){auto bad=snapshot;Put64(bad,at,0);assert(!wire::DecodeSnapshot(bad));}
    // Full capacity, sparse snapshots, and exact empty tail are all canonical.
    wire::SnapshotState full;full.run=Run();for(uint8_t i=0;i<8;++i)full.entries[i]=wire::SnapshotEntry{Owner(i),{{uint64_t(i)+1},1},Team::BlackOps,100,1,false,{},{}};
    const auto full_bytes=*wire::EncodeSnapshot(full);assert(full_bytes[32]==8&&wire::DecodeSnapshot(full_bytes));
    wire::SnapshotState empty;empty.run=Run();assert(wire::DecodeSnapshot(*wire::EncodeSnapshot(empty)));
    constexpr uint64_t nonce=0x0807060504030201ULL;const auto nonce_bytes=wire::EncodeNonce(nonce);assert(nonce_bytes[0]==1&&nonce_bytes[7]==8&&wire::DecodeNonce(nonce_bytes)==nonce&&!wire::DecodeNonce(std::span(nonce_bytes).first(7)));
    std::puts("TDM gameplay wire: bounded strict framing, v5 negotiation, intents/replies and canonical snapshots passed");
}
