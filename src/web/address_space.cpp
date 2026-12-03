#include "core/log.h"
#include "kernel/kernel.h"
#include "address_space.h"
#include "wasm_memory.h"
#include <memory>
#include <array>
#include <atomic>
#include <mutex>
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <vector>

// Direct 4GB LUT: 1,048,576 entries mapping every 4KB Xbox guest page.
// Initialized to 0 (unmapped).
uintptr_t g_guest_lut[1048576] = {0};

namespace web::wasm {
#ifdef BLACK_WEB_MEMORY_PROFILE
constinit thread_local MemoryProfile memoryProfile{};
#endif
}

namespace {
#ifdef BLACK_WEB_MEMORY_PROFILE
using web::wasm::memoryProfile;
#endif
struct Region {
    uint32_t address, size;
    std::shared_ptr<uint8_t[]> bytes;
    std::vector<uint8_t> committed;
};
// Map metadata is synchronized; reset requires the guest threads to be stopped.
std::vector<Region> regions;
std::recursive_mutex regionsLock;

void CheckRange(uint32_t address, uint32_t size) {
    if (!size || uint64_t(address) + size > (1ull << 32))
        throw std::runtime_error("Invalid Xbox memory range");
    for (const auto& region : regions)
        if (uint64_t(address) < uint64_t(region.address) + region.size &&
            uint64_t(region.address) < uint64_t(address) + size)
            throw std::runtime_error("Overlapping Xbox memory ranges");
}
}

namespace web {
void ResetMemory() {
    std::lock_guard lock(regionsLock);
    std::memset(g_guest_lut, 0, sizeof(g_guest_lut));
    regions.clear();
}

void ReserveMemory(uint32_t address, uint32_t size) {
    std::lock_guard lock(regionsLock);
    CheckRange(address, size);
    if (size > 256u * 1024 * 1024) throw std::runtime_error("Web region exceeds 256 MiB");
    auto bytes = std::shared_ptr<uint8_t[]>(new uint8_t[size]);
    regions.push_back({address, size, bytes,
                       std::vector<uint8_t>((uint64_t(size) + 4095) / 4096, 0)});
    const uint32_t first = address >> 12;
    const uint32_t count = (size + 4095) >> 12;
    const uintptr_t base = reinterpret_cast<uintptr_t>(bytes.get()) - uint64_t(address);
    for (uint32_t i = 0; i < count; ++i) {
        g_guest_lut[first + i] = base;
    }
}

void CommitMemory(uint32_t address, uint32_t size) {
    std::lock_guard lock(regionsLock);
    if (!size) return;
    for (auto& region : regions) {
        if (address < region.address || uint64_t(address) + size > uint64_t(region.address) + region.size) continue;
        const uint32_t first = (address - region.address) / 4096;
        const uint32_t end = (uint64_t(address - region.address) + size + 4095) / 4096;
        for (uint32_t page = first; page < end; ++page) {
            if (!region.committed[page]) {
                std::memset(region.bytes.get() + page * 4096, 0, std::min(4096u, region.size - page * 4096));
                region.committed[page] = 1;
            }
        }
        return;
    }
    throw std::runtime_error("Commit outside reserved Xbox region");
}

void DecommitMemory(uint32_t address, uint32_t size) {
    std::lock_guard lock(regionsLock);
    if (!size) return;
    for (auto& region : regions) {
        if (address < region.address || uint64_t(address) + size > uint64_t(region.address) + region.size) continue;
        const uint32_t first = (address - region.address) / 4096;
        const uint32_t end = (uint64_t(address - region.address) + size + 4095) / 4096;
        std::fill(region.committed.begin() + first, region.committed.begin() + end, 0);
        return;
    }
    throw std::runtime_error("Decommit outside reserved Xbox region");
}

void ReleaseMemory(uint32_t address) {
    std::lock_guard lock(regionsLock);
    auto entry = std::find_if(regions.begin(), regions.end(), [=](const Region& region) { return region.address == address; });
    if (entry == regions.end()) throw std::runtime_error("Release of unknown Xbox region");
    const uint32_t first = entry->address >> 12;
    const uint32_t count = (entry->size + 4095) >> 12;
    for (uint32_t i = 0; i < count; ++i) {
        g_guest_lut[first + i] = 0;
    }
    regions.erase(entry);
}

void MapMemory(uint32_t address, uint32_t size) {
    std::lock_guard lock(regionsLock);
    if (size > 128u * 1024 * 1024) throw std::runtime_error("Bootstrap region exceeds 128 MiB");
    ReserveMemory(address, size);
    CommitMemory(address, size);
}

void MapPhysical(uint32_t size) {
    std::lock_guard lock(regionsLock);
    if (size != (64u << 20)) throw std::runtime_error("Xbox physical memory must be 64 MiB");
    CheckRange(0x80000000, size);
    CheckRange(0xf0000000, size);
    auto bytes = std::shared_ptr<uint8_t[]>(new uint8_t[size]());
    regions.reserve(regions.size() + 2);
    regions.push_back({0x80000000, size, bytes, std::vector<uint8_t>(size / 4096, 1)});
    regions.push_back({0xf0000000, size, bytes, std::vector<uint8_t>(size / 4096, 1)});

    const uint32_t count = size >> 12;
    const uintptr_t base1 = reinterpret_cast<uintptr_t>(bytes.get()) - 0x80000000ull;
    const uint32_t first1 = 0x80000000u >> 12;
    for (uint32_t i = 0; i < count; ++i) g_guest_lut[first1 + i] = base1;

    const uintptr_t base2 = reinterpret_cast<uintptr_t>(bytes.get()) - 0xF0000000ull;
    const uint32_t first2 = 0xF0000000u >> 12;
    for (uint32_t i = 0; i < count; ++i) g_guest_lut[first2 + i] = base2;
}
} // namespace web

uint8_t* x86_guest_pointer(uint32_t address, uint32_t size) {
    return web::wasm::Pointer(address, size);
}

uint8_t* web::wasm::ResolveSlow(uint32_t address, uint32_t size) {
    std::lock_guard lock(regionsLock);
    for (const auto& region : regions) {
        if (address >= region.address && uint64_t(address) + size <= uint64_t(region.address) + region.size) {
            const uint32_t first = region.address >> 12;
            const uint32_t count = (region.size + 4095) >> 12;
            const uintptr_t base = reinterpret_cast<uintptr_t>(region.bytes.get()) - uint64_t(region.address);
            for (uint32_t i = 0; i < count; ++i) {
                g_guest_lut[first + i] = base;
            }
            return region.bytes.get() + (address - region.address);
        }
    }
    // The desktop host reserves the whole 4 GiB: a stale pointer there reads
    // and writes memory nobody uses, and the game goes on (seen on a level
    // change, cemetery -> Veblensk). The browser maps only the real regions,
    // so the same access gets a block of scratch memory instead of a fault.
    // The scratch stays out of the lookup table: pages there could belong to
    // a real region the access only runs past, and the fast path checks only
    // an access's first page, so a 4 KiB page of its own would let the next
    // longer access write past it into the Wasm heap.
    static std::atomic<uint32_t> told{0};
    if (told.fetch_add(1) < 8)
        LOGW("web memory: unmapped access address=%08X size=%u last_icall=%08X esp=%08X (scratch)", address, size,
             kernel::CurrentContext().last_icall, kernel::CurrentContext().esp);
    constexpr uint32_t kScratch = 1u << 20;
    if (size <= kScratch) {
        alignas(64) static uint8_t scratch[kScratch];
        return scratch;
    }
    throw std::runtime_error("Unmapped Xbox memory access");
}

#ifdef BLACK_WEB_MEMORY_PROFILE
extern "C" void black_web_memory_profile(uint64_t* counters, uint32_t reset) {
    if (counters) {
        counters[0] = memoryProfile.hits;
        counters[1] = memoryProfile.misses;
        counters[2] = memoryProfile.invalidations;
    }
    if (reset) memoryProfile = {};
}
#endif
