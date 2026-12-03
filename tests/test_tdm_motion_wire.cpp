#include "net/tdm/motion_wire.h"
#include <cassert>
#include <cstdio>
#include <limits>

using namespace net::tdm;
namespace wire=net::tdm::motion;
namespace {
ServerRunId Run(){ServerRunId run;run.bytes[0]=0x11;run.bytes[15]=0x22;return run;}
ParticipantRef Owner(uint8_t slot,uint64_t connection=1){return {Run(),connection,slot};}
void Put64(auto& bytes,size_t at,uint64_t value){for(unsigned i=0;i<8;++i)bytes[at+i]=uint8_t(value>>(i*8));}
void Float(auto& bytes,size_t at,float value){const auto bits=std::bit_cast<uint32_t>(value);for(unsigned i=0;i<4;++i)bytes[at+i]=uint8_t(bits>>(i*8));}
}
int main(){
    wire::Input input{{{0x0807060504030201ULL},0x1817161514131211ULL},0x2827262524232221ULL,{.6f,.8f},wire::kPi,-wire::kPi/2,7};
    const auto encoded=*wire::EncodeInput(input);assert(encoded.size()==44&&encoded[0]==1&&encoded[7]==8&&encoded[8]==0x11&&encoded[16]==0x21&&encoded[23]==0x28);
    assert(encoded[40]==7&&encoded[41]==0&&encoded[42]==0&&encoded[43]==0);
    const auto decoded=wire::DecodeInput(encoded);assert(decoded&&decoded->expected_life==input.expected_life&&decoded->sequence==input.sequence&&decoded->axes==input.axes&&decoded->yaw==input.yaw&&decoded->pitch==input.pitch&&decoded->flags==7);
    assert(wire::EncodeInput(*decoded)==encoded);
    for(size_t size=0;size<44;++size)assert(!wire::DecodeInput(std::span(encoded).first(size)));
    std::array<uint8_t,45> extended{};std::copy(encoded.begin(),encoded.end(),extended.begin());assert(!wire::DecodeInput(extended));
    for(size_t at:{size_t(0),size_t(8),size_t(16)}){auto bad=encoded;Put64(bad,at,0);assert(!wire::DecodeInput(bad));}
    for(size_t at:{size_t(24),size_t(28),size_t(32),size_t(36)})for(float value:{std::numeric_limits<float>::quiet_NaN(),std::numeric_limits<float>::infinity(),-std::numeric_limits<float>::infinity()}){
        auto bad=encoded;Float(bad,at,value);assert(!wire::DecodeInput(bad));
    }
    {auto bad=input;bad.axes={1,1};assert(!wire::EncodeInput(bad));bad.axes={1.0004f,0};assert(wire::EncodeInput(bad));bad.axes={1.001f,0};assert(!wire::EncodeInput(bad));}
    for(float yaw:{-wire::kPi,wire::kPi}){auto edge=input;edge.yaw=yaw;assert(wire::EncodeInput(edge));}
    {auto bad=input;bad.yaw=std::nextafter(wire::kPi,std::numeric_limits<float>::infinity());assert(!wire::EncodeInput(bad));bad=input;bad.pitch=std::nextafter(-wire::kPi/2,-std::numeric_limits<float>::infinity());assert(!wire::EncodeInput(bad));bad=input;bad.flags=8;assert(!wire::EncodeInput(bad));}
    for(uint32_t flags=0;flags<=7;++flags){auto valid=input;valid.flags=flags;assert(wire::EncodeInput(valid));}
    {auto maximum=input;maximum.sequence=std::numeric_limits<uint64_t>::max();maximum.expected_life.entity.value=maximum.sequence;maximum.expected_life.generation=maximum.sequence;assert(wire::DecodeInput(*wire::EncodeInput(maximum)));}

    wire::RootState state;state.run=Run();state.map_epoch=0x0807060504030201ULL;state.revision=7;
    state.entries[0]=wire::RootEntry{Owner(7,70),{{8},2},{1000000,-4,20},wire::kPi,wire::kPi/2,7};
    state.entries[6]=wire::RootEntry{Owner(1,10),{{2},3},{-2,0,1.5f},-wire::kPi,-wire::kPi/2,0};
    const auto roots=*wire::EncodeRootState(state);assert(roots.size()==553&&roots[16]==1&&roots[23]==8&&roots[32]==2);
    assert(roots[33+24]==1&&roots[33+65+24]==7); // Canonical slots independent of input array positions.
    const auto root_decoded=wire::DecodeRootState(roots);assert(root_decoded&&root_decoded->entries[1]&&root_decoded->entries[7]&&!root_decoded->entries[0]);
    assert(root_decoded->entries[1]->owner==Owner(1,10)&&root_decoded->entries[7]->position[0]==1000000&&root_decoded->map_epoch==state.map_epoch&&root_decoded->revision==7);
    assert(wire::EncodeRootState(*root_decoded)==roots);
    for(size_t size:{size_t(0),size_t(32),size_t(552)})assert(!wire::DecodeRootState(std::span(roots).first(size)));
    {auto bad=roots;bad[32]=9;assert(!wire::DecodeRootState(bad));bad=roots;bad.back()=1;assert(!wire::DecodeRootState(bad));bad=roots;bad[33+65+24]=1;assert(!wire::DecodeRootState(bad));bad=roots;bad[33+24]=8;assert(!wire::DecodeRootState(bad));bad=roots;bad[33]=0x33;assert(!wire::DecodeRootState(bad));}
    for(size_t at:{size_t(16),size_t(24),size_t(33+16),size_t(33+25),size_t(33+33)}){auto bad=roots;Put64(bad,at,0);assert(!wire::DecodeRootState(bad));}
    for(size_t at:{size_t(33+41),size_t(33+45),size_t(33+49),size_t(33+53),size_t(33+57)}){auto bad=roots;Float(bad,at,std::numeric_limits<float>::quiet_NaN());assert(!wire::DecodeRootState(bad));}
    {auto bad=state;bad.entries[0]->owner=Owner(1,70);assert(!wire::EncodeRootState(bad));bad=state;bad.entries[0]->flags=8;assert(!wire::EncodeRootState(bad));bad=state;bad.entries[0]->owner.run={};assert(!wire::EncodeRootState(bad));bad=state;bad.run={};assert(!wire::EncodeRootState(bad));}
    wire::RootState full;full.run=Run();for(uint8_t slot=0;slot<8;++slot)full.entries[slot]=wire::RootEntry{Owner(slot,uint64_t(slot)+1),{{uint64_t(slot)+1},1},{float(slot),0,0},0,0,slot&7u};
    const auto full_bytes=*wire::EncodeRootState(full);assert(full_bytes[32]==8&&wire::DecodeRootState(full_bytes));
    wire::RootState empty;empty.run=Run();const auto empty_bytes=*wire::EncodeRootState(empty);assert(empty_bytes[32]==0&&wire::DecodeRootState(empty_bytes));
    {auto bad=empty_bytes;bad[33]=1;assert(!wire::DecodeRootState(bad));}
    // A reconnect uses the same slot with a new connection and life, all wire
    // values preserved exactly; interpreting stale identities belongs to session.
    auto reconnect=full;reconnect.entries[3]->owner.connection=100;reconnect.entries[3]->life={{1000},1};
    const auto reconnected=*wire::DecodeRootState(*wire::EncodeRootState(reconnect));
    assert(reconnected.entries[3]->owner!=full.entries[3]->owner&&reconnected.entries[3]->life!=full.entries[3]->life);
    std::puts("TDM motion wire: explicit LE input/root snapshots, identity bounds, finite vectors, angles, flags and canonical slots passed");
}
