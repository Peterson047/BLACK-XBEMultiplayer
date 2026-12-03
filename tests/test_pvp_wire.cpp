#include "net/coop_protocol.h"
#include <array>
#include <cassert>
#include <cstdio>
using namespace net::coop;
int main(){
    Ready ready{};ready.state.start_epoch=1;ready.state.ready=1;
    ready.state.reserved=ReadyModeTag(GameMode::PvpArena)<<kReadyModeShift;
    std::array<uint8_t,sizeof(EventState)> bytes{};
    Ready decoded{};
    assert(DecodeReady(bytes.data(),EncodeReady(ready,bytes.data(),bytes.size()),&decoded));
    assert(ReadyModeMatches(GameMode::PvpArena,decoded.state.reserved));
    assert(!ReadyModeMatches(GameMode::PvpArena,0x8B<<kReadyModeShift));
    assert(!ReadyModeMatches(GameMode::PvpArena,0x8A<<kReadyModeShift));
    assert(ReadyModeMatches(GameMode::PvpArena,decoded.state.reserved|1));
    Event shot{};shot.state.event_type=uint8_t(EventType::PvpShot);
    shot.state.start_epoch=1;shot.state.generation=2;shot.state.extra=16;
    Event received{};
    assert(DecodeEvent(bytes.data(),EncodeEvent(shot,bytes.data(),bytes.size()),&received));
    assert(received.state.extra==16&&received.state.generation==2);
    Event death{};death.state.event_type=uint8_t(EventType::PvpPlayer);
    death.state.flags=2;death.state.native_b=256;death.state.reserved=0xFFFF;
    assert(DecodeEvent(bytes.data(),EncodeEvent(death,bytes.data(),bytes.size()),&received));
    assert(received.state.native_b==256&&received.state.reserved==0xFFFF);
    std::puts("PvP wire: new Ready required; shot weapon and environment death preserved");
}
