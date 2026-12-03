#include "target_registry.h"
#include <cassert>
#include <thread>
int main() {
    gpu::webtarget::Registry registry;
    registry.Note({},false);
    assert(!registry.HasTarget(0x80000000,false));
    // Exceed the 16-entry fast table: later targets must still alias GPU data.
    for(unsigned i=0;i<40;++i) {
        gpu::Surface surface{0x100+i,0x1000+i*0x100,0,0};
        registry.Note(surface,i%2);
        assert(registry.HasTarget(gpu::webtarget::CanonicalAddress(surface.data),i%2));
        assert(!registry.HasTarget(gpu::webtarget::CanonicalAddress(surface.data),!(i%2)));
    }
    registry.Note({1,0x1000,0,0},true);
    assert(registry.HasTarget(0x80001000,true));
    assert(registry.HasTarget(0x80001000,false));
    assert(!registry.HasTarget(0xf0001000,false)); // Distinct from the physical alias.
    std::thread writer([&] {
        for(unsigned i=0;i<100;++i)registry.Note({1,0x90000000+i*256,0,0},false);
    });
    for(unsigned i=0;i<10000;++i)assert(registry.HasTarget(0x80001000,false));
    writer.join();
    for(unsigned i=0;i<100;++i)assert(registry.HasTarget(0x90000000+i*256,false));
}
