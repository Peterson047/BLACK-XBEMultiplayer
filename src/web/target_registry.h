#pragma once
// CPU mirror of GuestRenderer.describe/hasTarget. Targets persist for the
// runtime, just as GuestTargets retains its address/format map until teardown.
#include "gpu/state.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_set>

namespace gpu::webtarget {
inline uint32_t CanonicalAddress(uint32_t address) {
    return address < 64u * 1024 * 1024 ? address | 0x80000000u : address;
}
class Registry {
    mutable std::mutex mutex_;
    std::unordered_set<uint64_t> targets_;
    static constexpr size_t kMaxFlat = 64;
    std::array<uint64_t, kMaxFlat> flatTargets_{};
    std::atomic<uint32_t> flatCount_{0};
public:
    void Note(const Surface& surface, bool depth) {
        if (!surface.header && !surface.data) return;
        const uint64_t key = uint64_t(CanonicalAddress(surface.data)) * 2 + uint32_t(depth);
        std::lock_guard lock(mutex_);
        if (targets_.insert(key).second) {
            uint32_t count = flatCount_.load(std::memory_order_relaxed);
            if (count < kMaxFlat) {
                flatTargets_[count] = key;
                flatCount_.store(count + 1, std::memory_order_release);
            }
        }
    }
    bool HasTarget(uint32_t address, bool depth) const {
        const uint64_t key = uint64_t(CanonicalAddress(address)) * 2 + uint32_t(depth);
        const uint32_t count = flatCount_.load(std::memory_order_acquire);
        for (uint32_t i = 0; i < count; ++i) {
            if (flatTargets_[i] == key) return true;
        }
        // The flat table accelerates common targets; it is not a capacity
        // limit. Later surfaces must still sample GPU results, not stale RAM.
        if (count >= kMaxFlat) {
            std::lock_guard lock(mutex_);
            return targets_.contains(key);
        }
        return false;
    }
};
inline Registry& SharedRegistry() { static Registry registry; return registry; }
inline void Note(const Surface& surface, bool depth) { SharedRegistry().Note(surface, depth); }
inline bool HasTarget(uint32_t address, bool depth) { return SharedRegistry().HasTarget(address, depth); }
} // namespace gpu::webtarget
