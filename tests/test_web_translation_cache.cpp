#include "address_space.h"
#include <cassert>
#include <barrier>
#include <cstring>
#include <stdexcept>
#include <thread>
static bool rejects(uint32_t address,uint32_t size){try{(void)x86_guest_pointer(address,size);return false;}catch(const std::runtime_error&){return true;}}
int main(){
    web::MapMemory(0x10000,8192);
    auto* initial=x86_guest_pointer(0x10000,4);*initial=42;
    assert(*x86_guest_pointer(0x10000,4)==42); // warm the translation
    web::DecommitMemory(0x10000,4096);assert(rejects(0x10000,4));
    web::CommitMemory(0x10000,4096);assert(*x86_guest_pointer(0x10000,4)==0);
    (void)x86_guest_pointer(0x10ffe,2);web::DecommitMemory(0x11000,4096);
    assert(rejects(0x10ffe,4)); // cannot cache away checks on a second page
    assert(!rejects(0x10ffe,2));
    web::ReleaseMemory(0x10000);assert(rejects(0x10000,4));
    web::MapMemory(0x10000,4096);assert(*x86_guest_pointer(0x10000,4)==0);
    assert(rejects(0x10fff,2));assert(rejects(0xfffffff0,32));
    // A mutation on another thread invalidates an already warmed local entry.
    std::barrier gate(2);
    std::thread reader([&]{
        *x86_guest_pointer(0x10000,1)=99;gate.arrive_and_wait();gate.arrive_and_wait();
        assert(rejects(0x10000,1));gate.arrive_and_wait();gate.arrive_and_wait();
        assert(*x86_guest_pointer(0x10000,1)==0);
    });
    gate.arrive_and_wait();web::DecommitMemory(0x10000,4096);gate.arrive_and_wait();
    gate.arrive_and_wait();web::CommitMemory(0x10000,4096);gate.arrive_and_wait();reader.join();
    web::ResetMemory();assert(rejects(0x10000,1));
    // Non-page-aligned regions and short tail pages keep their exact bounds.
    web::MapMemory(0x12345,5000);*x86_guest_pointer(0x12345+4999,1)=12;
    assert(*x86_guest_pointer(0x12345+4999,1)==12);assert(rejects(0x12345+4999,2));
    assert(rejects(0x12344,1));web::ResetMemory();
    web::MapPhysical(64u<<20);*x86_guest_pointer(0x80000000,1)=77;
    assert(*x86_guest_pointer(0xf0000000,1)==77);web::ResetMemory();
}
