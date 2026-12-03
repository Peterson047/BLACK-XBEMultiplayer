#ifdef __wasm__
static_assert(sizeof(void*) == 8, "Wasm64 test must use a 64-bit pointer ABI");
#endif
// Regression checks for Xbox aliasing and REP semantics, using the same CPU
// helpers included by generated recompilation units. Also compiled to Wasm.
#include "cpu/x86_ops.h"
#include "address_space.h"
#include <cassert>
#include <cstdio>
#include <stdexcept>

int main() {
    web::ResetMemory();
    web::MapMemory(0x10000, 0x1000);
    web::MapPhysical(64u << 20);
    uint8_t* base = nullptr;
    X86_MEM32(0x80000000) = 0x12345678;
    assert(X86_MEM32(0xf0000000) == 0x12345678);
    X86_MEM16(0xf0000001) = 0xabcd;
    assert(X86_MEM32(0x80000000) == 0x12abcd78);
    X86Context ctx{};
    X86_MEM8(0x80000000) = 7;
    X86_MEM8(0x80000001) = 9;
    ctx.esi = 0x80000000; ctx.edi = 0xf0000001; ctx.ecx = 4;
    x86_rep_movs(ctx, base, 1);
    // Guest addresses are far apart, but the physical buffers overlap. REP
    // propagates the first byte; memmove would preserve the original second.
    for (unsigned i = 0; i != 5; ++i) assert(X86_MEM8(0x80000000 + i) == 7);
    assert(ctx.ecx == 0 && ctx.esi == 0x80000004 && ctx.edi == 0xf0000005);
    ctx.eax = 0xaabbccdd; ctx.edi = 0x1000c; ctx.ecx = 4; ctx.df = 1;
    x86_rep_stos(ctx, base, 4);
    assert(X86_MEM32(0x10000) == 0xaabbccdd && X86_MEM32(0x1000c) == 0xaabbccdd);
    ctx.esi = 0x1000c; ctx.edi = 0x8000000c; ctx.ecx = 4;
    x86_rep_movs(ctx, base, 4);
    assert(X86_MEM32(0xf0000000) == 0xaabbccdd && ctx.esi == 0xfffc);
    bool fault = false;
    try { (void)X86_MEM32(0x10ffe); } catch (const std::runtime_error&) { fault = true; }
    assert(fault);
    fault = false;
    try { web::MapMemory(0x10800, 0x1000); } catch (const std::runtime_error&) { fault = true; }
    assert(fault);
    fault = false;
    try { web::MapMemory(0xfffffff0, 32); } catch (const std::runtime_error&) { fault = true; }
    assert(fault);
    web::ResetMemory();
    fault = false;
    try { (void)X86_MEM8(0x80000000); } catch (const std::runtime_error&) { fault = true; }
    assert(fault);
    std::puts("Xbox memory aliases / REP / bounds / reset: passed");
}
