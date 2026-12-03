#ifdef __wasm__
static_assert(sizeof(void*) == 8, "Wasm64 test must use a 64-bit pointer ABI");
#endif
// Execute one genuine, isolated BLACK vector routine from locally generated
// code. This validates a narrow CPU slice, not the entry point or gameplay.
#include "cpu/x86_ops.h"
#include "address_space.h"
#include <cassert>
#include <cstdio>
X86_EXTERN_FUNC(sub_00011000);
int main() {
    web::MapMemory(0x10000, 0x1000);
    web::MapMemory(0xd0000000, 0x2000);
    uint8_t* base = nullptr;
    X86Context ctx{};
    ctx.esp = 0xd0001000;
    ctx.ecx = 0x10000;
    X86_MEM32(ctx.esp) = 0xfffffff0;
    X86_MEM32(ctx.esp + 4) = 0x10040;
    for (unsigned i = 0; i < 4; ++i) X86_MEMF32(0x10000 + i * 4) = float(i + 1);
    sub_00011000(ctx, base);
    for (unsigned i = 0; i < 4; ++i) {
        assert(X86_MEMF32(0x10040 + i * 4) == -float(i + 1));
        assert(X86_MEMF32(0x10000 + i * 4) == float(i + 1));
    }
    assert(ctx.esp == 0xd0001008);
    web::ResetMemory();
    std::puts("Real recompiled BLACK sub_00011000 executed in Wasm: passed (isolated vector routine only)");
}
