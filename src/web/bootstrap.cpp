#include "address_space.h"
#include "cpu/x86_ops.h"
#include <cstring>
#include <stdexcept>
#include <string>
#include <emscripten/emscripten.h>

#ifdef __wasm__
static_assert(sizeof(void*) == 8, "The browser target requires native Wasm64 / Memory64");
#endif

namespace {
std::string error;
uint32_t Read32(const uint8_t* bytes, uint32_t at) {
    uint32_t value;
    std::memcpy(&value, bytes + at, 4);
    return value;
}
}
extern "C" {
EMSCRIPTEN_KEEPALIVE unsigned black_pointer_bits() { return sizeof(void*) * 8; }
EMSCRIPTEN_KEEPALIVE const char* black_error() { return error.c_str(); }
// Loads sections only. Never jump to the Xbox entry point without generated
// functions and implemented kernel services.
EMSCRIPTEN_KEEPALIVE int black_load_xbe(const uint8_t* bytes, uint32_t size) {
    web::ResetMemory();
    error.clear();
    try {
        if (size < 0x178 || Read32(bytes, 0) != 0x48454258) throw std::runtime_error("Invalid XBE header");
        uint32_t base = Read32(bytes, 0x104), headers = Read32(bytes, 0x108), image = Read32(bytes, 0x10c);
        uint32_t count = Read32(bytes, 0x11c), table = Read32(bytes, 0x120);
        if (base < 0x10000 || uint64_t(base) + image > 0x80000000 || headers > size || headers > image || headers < 0x178 ||
            count > 256 || table < base || uint64_t(table - base) + uint64_t(count) * 56 > headers)
            throw std::runtime_error("Invalid XBE image layout");
        web::MapMemory(base, image);
        std::memcpy(x86_guest_pointer(base, headers), bytes, headers);
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t at = table - base + i * 56;
            uint32_t va = Read32(bytes, at + 4), virtualSize = Read32(bytes, at + 8);
            uint32_t raw = Read32(bytes, at + 12), rawSize = Read32(bytes, at + 16);
            if (va < base || uint64_t(va) + virtualSize > uint64_t(base) + image || rawSize > virtualSize || uint64_t(raw) + rawSize > size)
                throw std::runtime_error("Invalid XBE section");
            if (rawSize) std::memcpy(x86_guest_pointer(va, rawSize), bytes + raw, rawSize);
        }
        web::MapPhysical(64u << 20);
        return 1;
    } catch (const std::exception& ex) {
        error = ex.what();
        web::ResetMemory();
        return 0;
    }
}
EMSCRIPTEN_KEEPALIVE void black_reset() { web::ResetMemory(); error.clear(); }
}
