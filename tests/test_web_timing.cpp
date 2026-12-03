// Run through tests/run_web_timing.py, which extracts the two original guest
// timer bodies from locally generated sources. No guest code is stored here.
#include "game/engine/layout.h"
#include "address_space.h"
#include <cassert>
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../src/web/timing.cpp"
[[noreturn]] void x86_trap(X86Context&, uint32_t, const char*) { std::abort(); }
static void init(uint32_t t, unsigned divisor) {
    std::memset(x86_guest_pointer(t, 0x30),0,0x30);
    W32(t+0x18,divisor); W32(t+0x24,divisor);
    G<uint8_t>(t+0x28)=1;
}
static X86Context call(uint32_t t,bool wrapped) {
    X86Context c{}; c.ecx=t; c.esp=0x700000; c.ebx=0x123; c.esi=0x456; c.edi=0x789;
    if(wrapped) sub_000BE3F0(c,nullptr); else __imp__sub_000BE3F0(c,nullptr);
    return c;
}
int main() {
    web::ResetMemory(); web::MapMemory(0x10000,0x700000);
    G<float>(kGameFrameTime)=1.0f/30; W32(kFrameCount,1);
    init(0x400000,1); init(0x400100,1);
    auto a=call(0x400000,true),b=call(0x400100,false);
    b.ecx=a.ecx; assert(!std::memcmp(&a,&b,sizeof(a))); // Wrapper retains actual routine's register/stack effects.
    float previous=G<float>(0x400020);
    auto start=std::chrono::steady_clock::now();
    for(unsigned i=0;i<12;i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
        W32(kFrameCount,R32(kFrameCount)+1);
        call(0x400000,true);
        float dt=G<float>(0x40001c);
        assert(dt>0 && dt<=1.0f/30);
        float time=G<float>(0x400020);
        assert(std::abs(time-previous-dt)<1e-5f); previous=time;
        float cached=FrameTime(); call(0x400000,true);
        assert(G<float>(0x400020)==time && FrameTime()==cached);
    }
    float elapsed=std::chrono::duration<float>(std::chrono::steady_clock::now()-start).count();
    float advanced=previous-1.0f/30;
    // A scheduling stall can intentionally hit the 33ms safety cap. Avoid
    // interpreting that documented clamp as failed clock accuracy on busy CI.
    if (elapsed < 0.15f) assert(advanced>elapsed*0.85f && advanced<elapsed*1.15f);
    init(0x400200,2); call(0x400200,true);
    assert(std::abs(G<float>(0x40021c)*2-FrameTime())<1e-6f);
    float paused=G<float>(0x400220); G<uint8_t>(0x400228)=0;
    W32(kFrameCount,R32(kFrameCount)+1); call(0x400200,true);
    assert(G<float>(0x400220)==paused);
    std::this_thread::sleep_for(std::chrono::milliseconds(55));
    W32(kFrameCount,R32(kFrameCount)+1); call(0x400000,true);
    assert(G<float>(0x40001c)==G<float>(kGameFrameTime));
    X86Context menu{}; MenuTick(menu,nullptr); assert(menu.eax==33);
    auto mstart=std::chrono::steady_clock::now(); unsigned ms=0;
    for(unsigned i=0;i<8;i++) { std::this_thread::sleep_for(std::chrono::milliseconds(8)); MenuTick(menu,nullptr); ms+=menu.eax; }
    float realms=std::chrono::duration<float,std::milli>(std::chrono::steady_clock::now()-mstart).count();
    assert(std::abs(float(ms)-realms)<3);
    printf("Real guest timer: advanced %.4fs over %.4fs; register/stack parity, divisor, pause, same-frame cache, 33ms safety clamp and menu carry passed.\n",advanced,elapsed);
}
