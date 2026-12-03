#pragma once
// Wasm target ABI: Direct 4GB page LUT for zero-overhead guest memory access.
// Guest addresses remain 32-bit; host pointers use the native Wasm64 ABI.
#include <cstdint>

#if defined(BLACK_WASM_TARGET) && BLACK_WASM_TARGET && defined(__wasm__)
static_assert(sizeof(void*) == 8, "BLACK_WASM_TARGET requires native Wasm64 pointers");
#endif

extern uintptr_t g_guest_lut[1048576];

namespace web::wasm {
#ifdef BLACK_WEB_MEMORY_PROFILE
struct MemoryProfile { uint64_t hits=0, misses=0, invalidations=0; };
extern constinit thread_local MemoryProfile memoryProfile;
#endif

uint8_t* ResolveSlow(uint32_t address, uint32_t size);

[[gnu::always_inline]] inline uint8_t* Pointer(uint32_t address, uint32_t size) {
    const uintptr_t base = g_guest_lut[address >> 12];
    if (__builtin_expect(base != 0, 1)) {
#ifdef BLACK_WEB_MEMORY_PROFILE
        ++memoryProfile.hits;
#endif
        return reinterpret_cast<uint8_t*>(base + uint64_t(address));
    }
#ifdef BLACK_WEB_MEMORY_PROFILE
    ++memoryProfile.misses;
#endif
    return ResolveSlow(address, size);
}
} // namespace web::wasm
