#include "mp_character_bank.h"
#include "core/log.h"
#include "xdk/hle.h"
#include <array>
#include <cstring>
#include <vector>

namespace game::coop {
namespace {
uint32_t memory = 0, textures = 0, models = 0;
uint32_t black_ops_resource = 0, black_ops_definition = 0;
bool ready = false, failed = false;

bool Dictionary(const std::vector<uint8_t>& data, uint32_t root) {
    auto word = [&](size_t at) { uint32_t v; std::memcpy(&v, data.data() + at, 4); return v; };
    if (root > data.size() - 128 || root % 128) return false;
    const auto count = word(root + 8), table = word(root + 12);
    if (!count || count > 256 || table < 16 || table > data.size() - root ||
        count > (data.size() - root - table) / 16) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const auto at = root + table + i * 16;
        const auto object = word(at + 8);
        if (!(word(at) | word(at + 4)) || object < 16 || object > data.size() - root - 128) return false;
    }
    return true;
}
}

bool EnsureBlackOpsBodyResource(uint32_t manager) {
    using namespace kernel;
    const uint32_t world = R32(0x002D45D8);
    if (!world || !manager || failed) return false;

    if (!ready) {
        LOGI("pvp: character_bank loading=BlackOps source=Level_00/Stg_0001/StLevel.bin");
        std::vector<uint8_t> data;
        if (!ReadGameFile("D:\\Levels\\Level_00\\Stg_0001\\StLevel.bin", data) ||
            data.size() < 128 || data.size() > 16 * 1024 * 1024) {
            failed = true; LOGE("pvp: character_bank failed=source_missing"); return false;
        }
        auto word = [&](size_t at) { uint32_t v; std::memcpy(&v, data.data() + at, 4); return v; };
        const auto stage = word(12);
        if (stage > data.size() - 0x40) { failed = true; return false; }
        std::array<uint32_t, 3> roots{};
        for (size_t i = 0; i < roots.size(); ++i) {
            const auto offset = word(stage + 0x1C + i * 4);
            if (offset > data.size() - stage) { failed = true; return false; }
            roots[i] = stage + offset;
            if (!Dictionary(data, roots[i])) { failed = true; LOGE("pvp: character_bank failed=dictionary"); return false; }
        }
        memory = mem::AllocContiguous(uint32_t(data.size()), 0, 0xFFFFFFFFu, 128);
        if (!memory) { failed = true; return false; }
        std::memcpy(HostPtr(memory), data.data(), data.size());
        textures = memory + roots[0]; models = memory + roots[1];
        const auto definitions = memory + roots[2];

        // Same unrestricted material-linking mode as the remote weapon banks.
        // Relocate only immutable dictionaries, not the level/world/script.
        std::array<uint32_t, 11> saved_textures{};
        for (uint32_t i = 0; i < 11; ++i) {
            saved_textures[i] = R32(world + 0xC64 + i * 4);
            W32(world + 0xC64 + i * 4, 0);
        }
        const auto load_mode = R32(0x002D1654);
        W32(0x002D1654, 13);
        auto& ctx = CurrentContext(); const auto saved = ctx;
        ctx.esi = textures; CallGuest(ctx, 0x00014AD0, {});
        W32(world + 0xC64, textures);
        ctx.esi = models; CallGuest(ctx, 0x00014B50, {});
        ctx.eax = definitions; CallGuest(ctx, 0x000C08D0, {});
        // Descriptor 30's immutable type key, from the native character table.
        ctx.ecx = definitions;
        black_ops_definition = CallGuest(ctx, 0x00017FC0, {R32(0x00288A10 + 30 * 8), R32(0x00288A14 + 30 * 8)});
        if (black_ops_definition) {
            ctx.ecx = models;
            black_ops_resource = CallGuest(ctx, 0x00017FC0, {R32(black_ops_definition), R32(black_ops_definition + 4)});
        }
        ctx = saved;
        W32(0x002D1654, load_mode);
        for (uint32_t i = 0; i < 11; ++i) W32(world + 0xC64 + i * 4, saved_textures[i]);
        if (!black_ops_resource || !mem::IsCommitted(black_ops_resource) ||
            !black_ops_definition || R32(black_ops_resource + 0x24) != 3) {
            failed = true; LOGE("pvp: character_bank failed=black_ops_descriptor"); return false;
        }
        ready = true;
    }
    // The actor descriptor and linked materials retain direct pointers.
    // Unlike hash-looked-up weapon banks, no permanent world dictionary
    // slot is needed (all eleven slots can already be occupied on map 5).
    const auto descriptor = manager + 0x7A20 + 30 * 0x40;
    // +3C is the manager-owned animation/detail binding context. It must
    // survive initialization and must never be copied from another world.
    if (!R32(descriptor + 0x3C)) return false;
    W32(descriptor, black_ops_resource); W32(descriptor + 4, 30);
    auto& ctx = CurrentContext(); const auto saved = ctx;
    ctx.edi = descriptor; CallGuest(ctx, 0x001BDE80, {}); ctx = saved;
    W32(descriptor + 8, 6); W32(descriptor + 0x38, black_ops_definition);
    LOGI("pvp: character_bank registered=BlackOps descriptor=30 resource=%08X", black_ops_resource);
    return true;
}
} // namespace game::coop
