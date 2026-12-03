#pragma once
// Cache generated HLSL by complete semantic inputs, never guest resource address.
#include "gpu/draw_constants.h"
#include "gpu/vertex.h"
#include <atomic>
#include <algorithm>
#include <array>
#include <span>
#include <type_traits>
#include <limits>
#include <stdexcept>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace gpu::webshader {
inline uint32_t NextSourceId() {
    // One process-wide counter across all cache instances and translation units.
    // Never wrap or reuse an ID: a stale JS entry must never name new content.
    static std::atomic<uint32_t> last{0};
    uint32_t previous = last.load(std::memory_order_relaxed);
    for (;;) {
        if (previous == std::numeric_limits<uint32_t>::max())
            throw std::runtime_error("Web shader source IDs exhausted");
        if (last.compare_exchange_weak(previous, previous + 1, std::memory_order_relaxed))
            return previous + 1;
    }
}
struct ShaderSource : std::string {
    const uint32_t id;
    explicit ShaderSource(std::string text) : std::string(std::move(text)), id(NextSourceId()) {}
};
class Cache {
    using Key = std::vector<uint32_t>;
    // Views live only for the synchronous lookup. Misses own a complete copy;
    // shader program length is unrestricted by the fixed header storage.
    struct KeyView {
        std::span<const uint32_t> head, tail;
    };
    struct KeyLess {
        using is_transparent = void;
        static int Compare(const Key& owned, KeyView view) {
            const size_t n = std::min(owned.size(), view.head.size());
            const auto mismatch = std::mismatch(owned.begin(), owned.begin() + n, view.head.begin());
            if (mismatch.first != owned.begin() + n)
                return *mismatch.first < *mismatch.second ? -1 : 1;
            if (owned.size() < view.head.size()) return -1;
            const auto order = std::lexicographical_compare_three_way(
                owned.begin() + n, owned.end(), view.tail.begin(), view.tail.end());
            return order < 0 ? -1 : order > 0 ? 1 : 0;
        }
        bool operator()(const Key& a, const Key& b) const { return a < b; }
        bool operator()(const Key& a, KeyView b) const { return Compare(a, b) < 0; }
        bool operator()(KeyView a, const Key& b) const { return Compare(b, a) > 0; }
    };
    using Source = std::shared_ptr<const ShaderSource>;
    struct Entry {
        Source source;
        std::list<const Key*>::iterator recent;
        size_t bytes;
    };
    std::map<Key, Entry, KeyLess> entries_;
    std::list<const Key*> recent_;
    size_t bytes_ = 0;
    const size_t maxBytes_, maxEntries_;
    std::mutex mutex_;

    template<class Generate> Source Get(KeyView view, Generate generate) {
        // Custom virtual shader hooks can change their output without changing
        // identity. Bypass caching rather than assume pointer identity is state.
        if (g_shader_hooks) return std::make_shared<const ShaderSource>(generate());
        std::lock_guard lock(mutex_);
        if (auto found = entries_.find(view); found != entries_.end()) {
            recent_.splice(recent_.end(), recent_, found->second.recent);
            return found->second.source;
        }
        Key key;
        key.reserve(view.head.size() + view.tail.size());
        key.insert(key.end(), view.head.begin(), view.head.end());
        key.insert(key.end(), view.tail.begin(), view.tail.end());
        Source source = std::make_shared<const ShaderSource>(generate());
        const size_t cost = key.capacity() * sizeof(uint32_t) + source->capacity() + sizeof(ShaderSource);
        // The byte budget covers retained source/key payloads. The entry limit
        // also bounds map/list/shared_ptr overhead. Callers may retain returned
        // sources across eviction until their synchronous RPC has consumed them.
        if (!maxEntries_ || cost > maxBytes_) return source;
        while (!recent_.empty() && (entries_.size() >= maxEntries_ || bytes_ > maxBytes_ - cost)) {
            auto oldest = entries_.find(*recent_.front());
            bytes_ -= oldest->second.bytes;
            recent_.pop_front();
            entries_.erase(oldest);
        }
        auto [entry, inserted] = entries_.emplace(std::move(key), Entry{source, {}, cost});
        (void)inserted;
        recent_.push_back(&entry->first);
        entry->second.recent = std::prev(recent_.end());
        bytes_ += cost;
        return source;
    }

    struct VertexMru {
        bool valid = false;
        bool program = false;
        std::array<uint32_t, 12> key{};
        std::vector<uint32_t> prog{};
        Source source{};
    };
    struct PixelMru {
        bool valid = false;
        PixelKey key{};
        Source source{};
    };
    static constexpr size_t kMruSize = 8;

public:
    explicit Cache(size_t maxBytes = 16u * 1024 * 1024, size_t maxEntries = 512)
        : maxBytes_(maxBytes), maxEntries_(maxEntries) {}

    Source Vertex(const State& state, const Assembled& assembled) {
        static thread_local std::array<VertexMru, kMruSize> vertex_mru_{};
        const bool program = (state.vs_handle & 1) && state.vs && !state.vs->program.empty();
        std::array<uint32_t, 12> key{0, uint32_t(program), assembled.regs, uint32_t(assembled.decode), uint32_t(assembled.decode >> 32)};
        FixedKey fixed{};
        if (!program) {
            fixed = MakeFixedKey(state);
            key[5] = uint32_t(assembled.pretransformed);
            key[6] = fixed.light;
            key[7] = fixed.types;
            std::copy(std::begin(fixed.tex), std::end(fixed.tex), key.begin() + 8);
        }

        if (!g_shader_hooks && maxBytes_ > 4096 && maxEntries_ > 1) {
            for (size_t i = 0; i < kMruSize; ++i) {
                auto& m = vertex_mru_[i];
                if (!m.valid || m.program != program) continue;
                if (!program) {
                    if (key == m.key) {
                        if (i > 0) {
                            auto hit = m;
                            for (size_t j = i; j > 0; --j) vertex_mru_[j] = vertex_mru_[j - 1];
                            vertex_mru_[0] = hit;
                        }
                        return vertex_mru_[0].source;
                    }
                } else {
                    if (std::equal(key.begin(), key.begin() + 5, m.key.begin()) &&
                        state.vs->program == m.prog) {
                        if (i > 0) {
                            auto hit = m;
                            for (size_t j = i; j > 0; --j) vertex_mru_[j] = vertex_mru_[j - 1];
                            vertex_mru_[0] = hit;
                        }
                        return vertex_mru_[0].source;
                    }
                }
            }
        }

        if (program) {
            auto res = Get({std::span(key).first(5), state.vs->program}, [&] { return draw::VertexProgram(*state.vs, assembled.regs, assembled.decode); });
            if (!g_shader_hooks && maxBytes_ > 4096 && maxEntries_ > 1) {
                for (size_t j = kMruSize - 1; j > 0; --j) vertex_mru_[j] = vertex_mru_[j - 1];
                vertex_mru_[0] = {true, true, key, state.vs->program, res};
            }
            return res;
        }
        auto res = Get({key, {}}, [&] {
            return FixedVertexHlsl(assembled.regs, assembled.pretransformed, assembled.decode, fixed);
        });
        if (!g_shader_hooks && maxBytes_ > 4096 && maxEntries_ > 1) {
            for (size_t j = kMruSize - 1; j > 0; --j) vertex_mru_[j] = vertex_mru_[j - 1];
            vertex_mru_[0] = {true, false, key, {}, res};
        }
        return res;
    }

    Source Pixel(const PixelKey& pixel) {
        static thread_local std::array<PixelMru, kMruSize> pixel_mru_{};
        if (!g_shader_hooks && maxBytes_ > 4096 && maxEntries_ > 1) {
            for (size_t i = 0; i < kMruSize; ++i) {
                if (pixel_mru_[i].valid && std::memcmp(&pixel, &pixel_mru_[i].key, sizeof(PixelKey)) == 0) {
                    if (i > 0) {
                        auto hit = pixel_mru_[i];
                        for (size_t j = i; j > 0; --j) pixel_mru_[j] = pixel_mru_[j - 1];
                        pixel_mru_[0] = hit;
                    }
                    return pixel_mru_[0].source;
                }
            }
        }

        // Explicit fields avoid padding/representation bytes and retain full
        // content equality. A hash collision cannot select another shader.
        constexpr size_t words = 3 + std::extent_v<decltype(PixelKey::rgb_in)>
            + std::extent_v<decltype(PixelKey::rgb_out)> + std::extent_v<decltype(PixelKey::a_in)>
            + std::extent_v<decltype(PixelKey::a_out)> + 6
            + std::extent_v<decltype(PixelKey::ff), 0> * std::extent_v<decltype(PixelKey::ff), 1>
            + std::extent_v<decltype(PixelKey::tex)> * 4 + 5;
        std::array<uint32_t, words> key{1, pixel.programmable, pixel.count};
        size_t next = 3;
        auto push = [&](uint32_t word) { key[next++] = word; };
        auto append = [&](const auto& array) { for (uint32_t word : array) push(word); };
        append(pixel.rgb_in); append(pixel.rgb_out); append(pixel.a_in); append(pixel.a_out);
        push(pixel.final_abcd); push(pixel.final_efg);
        push(pixel.tex_modes); push(pixel.dot_mapping);
        push(pixel.input_texture); push(pixel.compare_mode);
        for (const auto& stage : pixel.ff) append(stage);
        for (const auto& texture : pixel.tex) {
            push(texture.kind); push(texture.rect);
            push(texture.shadow); push(texture.flags);
        }
        push(pixel.alphakill); push(pixel.flat); push(pixel.two_sided);
        push(pixel.proj); push(pixel.quad);
        auto res = Get({key, {}}, [&] { return PixelHlsl(pixel); });
        if (!g_shader_hooks && maxBytes_ > 4096 && maxEntries_ > 1) {
            for (size_t j = kMruSize - 1; j > 0; --j) pixel_mru_[j] = pixel_mru_[j - 1];
            pixel_mru_[0] = {true, pixel, res};
        }
        return res;
    }
};
inline Cache& SharedCache() { static Cache cache; return cache; }
inline std::shared_ptr<const ShaderSource> Vertex(const State& state, const Assembled& assembled) {
    return SharedCache().Vertex(state, assembled);
}
inline std::shared_ptr<const ShaderSource> Pixel(const PixelKey& key) { return SharedCache().Pixel(key); }
} // namespace gpu::webshader
