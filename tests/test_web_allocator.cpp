#ifdef __wasm__
static_assert(sizeof(void*) == 8, "Wasm64 test must use a 64-bit pointer ABI");
#endif
#include "address_space.h"
#include "kernel/memory.h"
#include <cassert>
#include <cstring>
#include <cstdio>
#include <stdexcept>

static bool Faults(uint32_t address) {
    try { (void)x86_guest_pointer(address, 1); return false; }
    catch (const std::runtime_error&) { return true; }
}
int main() {
    assert(mem::Init());
    mem::ReserveImage(0x10000, 0x2000);
    uint32_t address = 0, size = 0x20000;
    assert(mem::AllocateVirtual(address, size, mem::kMemReserve, 4) == 0);
    assert(address >= 0x20000 && Faults(address));
    auto first = address;
    auto invalidBase = address + 0x1000; auto invalidSize = 0x40000u;
    assert(mem::FreeVirtual(invalidBase, invalidSize, mem::kMemDecommit) != 0);
    invalidBase = 0; invalidSize = 0xffffffff;
    assert(mem::AllocateVirtual(invalidBase, invalidSize, mem::kMemReserve, 4) != 0);
    assert(mem::AllocContiguous(0xffffffff, 0, 0xffffffff, 4096) == 0);
    assert(mem::AllocSystem(0xffffffff) == 0 && mem::AllocStack(0xffffffff) == 0);
    size = 0x1000;
    assert(mem::AllocateVirtual(address, size, mem::kMemCommit, 4) == 0);
    assert(!Faults(address) && Faults(address + 0x1000));
    std::memset(x86_guest_pointer(address, 4096), 0xab, 4096);
    mem::RegionInfo info{};
    assert(mem::QueryVirtual(address, info) && info.state == mem::kMemCommit && info.size == 0x1000);
    assert(mem::QueryVirtual(address + 0x1000, info) && info.state == mem::kMemReserve);
    bool spanFault = false;
    try { (void)x86_guest_pointer(address + 4094, 4); }
    catch (const std::runtime_error&) { spanFault = true; }
    assert(spanFault);
    auto secondPage = address + 0x1000; auto secondSize = 0x1000u;
    assert(mem::AllocateVirtual(secondPage, secondSize, mem::kMemCommit, 4) == 0);
    assert(x86_guest_pointer(address, 1)[0] == 0xab); // committing neighbor preserves existing bytes
    size = 0x1000;
    assert(mem::FreeVirtual(address, size, mem::kMemDecommit) == 0 && Faults(address));
    assert(mem::AllocateVirtual(address, size, mem::kMemCommit, 4) == 0);
    assert(x86_guest_pointer(address, 1)[0] == 0);
    size = 0;
    assert(mem::FreeVirtual(address, size, mem::kMemRelease) == 0 && Faults(first));
    assert(mem::QueryVirtual(first, info) && info.state == 0x10000);
    auto pool = mem::AllocSystem(32);
    auto other = mem::AllocSystem(32);
    assert(pool && other && pool != other);
    x86_guest_pointer(pool, 32)[0] = 0x42;
    assert(x86_guest_pointer(other, 32)[0] == 0);
    mem::FreeSystem(pool);
    auto reused = mem::AllocSystem(32);
    assert(reused == pool && x86_guest_pointer(reused, 32)[0] == 0);
    auto stack = mem::AllocStack(0x10000);
    assert(stack && !Faults(stack - 1) && Faults(stack - 0x10001));
    mem::FreeStack(stack);
    assert(Faults(stack - 1));
    auto contiguous = mem::AllocContiguous(0x1000, 0, 0xffffffff, 0x1000);
    assert(contiguous && !(contiguous & 4095));
    x86_guest_pointer(contiguous, 1)[0] = 0x71;
    assert(x86_guest_pointer(0xf0000000 | mem::PhysicalFromVirtual(contiguous), 1)[0] == 0x71);
    mem::FreeContiguous(contiguous);
    // Reset must clear both native allocator bookkeeping and translated regions.
    assert(mem::Init());
    assert(Faults(first) && Faults(reused));
    assert(mem::AllocSystem(32) == mem::kSystemBase);
    std::puts("Real kernel allocator on translated memory: reserve/commit/decommit/release/pool/guard/physical/reset passed");
}
