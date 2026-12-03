// PvP-only catalogue and bank. Native loader retains ownership of decoding,
// sample handles and playback; process-owned buffers survive async load retries.
#include "mp_match.h"
#include "xdk/hle.h"
#include "core/log.h"
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

using namespace kernel;
namespace {
constexpr uint32_t kCount = 11, kStride = 0xBC;
uint32_t catalogue = 0, path = 0, header = 0;
uint32_t header_bytes = 0, payload_bytes = 0;
bool attempted = false, bank_ready = false;
uint32_t U32(const std::vector<uint8_t>& data, size_t at) {
    uint32_t value; std::memcpy(&value, data.data() + at, 4); return value;
}
bool Prepare() {
    if (attempted) return catalogue != 0;
    attempted = true;
    std::vector<uint8_t> definitions, bank;
    if (!ReadGameFile("D:\\pvp_audio\\arsenal.bin", definitions) ||
        !ReadGameFile("D:\\pvp_audio\\arsenal.awd", bank) ||
        definitions.size() != 16 + kCount * kStride || bank.size() < 2048 ||
        std::memcmp(definitions.data(), "PVA1", 4) || U32(definitions, 4) != 1 ||
        U32(definitions, 8) != kCount || U32(definitions, 12) != kStride || U32(bank, 0) != 0x809) {
        LOGE("pvp: audio_bank result=invalid run=tools/prepare_pvp_weapons.py"); return false;
    }
    constexpr std::array<uint32_t, kCount> ids{1,3,4,5,6,9,10,12,13,15,16};
    for (uint32_t i = 0; i < kCount; ++i) {
        const size_t at = 16 + i * kStride;
        float minimum, maximum;
        std::memcpy(&minimum, definitions.data() + at + 12 + 0x9C, 4);
        std::memcpy(&maximum, definitions.data() + at + 12 + 0xA0, 4);
        const uint32_t samples = U32(definitions, at + 12 + 0x90);
        if (U32(definitions, at) != ids[i] || samples < 1 || samples > 10 ||
            !std::isfinite(minimum) || !std::isfinite(maximum) || minimum <= 0 || maximum <= minimum) {
            LOGE("pvp: audio_bank result=invalid_variant index=%u", i); return false;
        }
    }
    header_bytes = U32(bank, 8);
    const uint32_t raw_bytes = U32(bank, 20);
    if (header_bytes < 2048 || header_bytes % 2048 || header_bytes > bank.size() ||
        !raw_bytes || raw_bytes > bank.size() - header_bytes || raw_bytes > 16 * 1024 * 1024) {
        LOGE("pvp: audio_bank result=invalid_size"); return false;
    }
    payload_bytes = (raw_bytes + 2047) & ~2047u;
    constexpr char filename[] = "pvp_audio\\arsenal.awd";
    uint32_t metadata = mem::AllocSystem(uint32_t(definitions.size()), 16);
    path = mem::AllocSystem(sizeof(filename), 16);
    header = mem::AllocContiguous(header_bytes, 0, 0xFFFFFFFFu, 2048);
    // PCM remains in the original native reservation, shared by DirectSound buffers.
    if (!metadata || !path || !header) {
        if (metadata) mem::FreeSystem(metadata);
        if (path) mem::FreeSystem(path);
        if (header) mem::FreeContiguous(header);
        path = header = 0;
        LOGE("pvp: audio_bank result=allocation"); return false;
    }
    std::memcpy(HostPtr(metadata), definitions.data(), definitions.size());
    std::memcpy(HostPtr(path), filename, sizeof(filename));
    catalogue = metadata;
    LOGI("pvp: audio_bank result=prepared weapons=%u header=%u payload=%u", kCount, header_bytes, payload_bytes);
    return true;
}
}

X86_EXTERN_FUNC(__imp__sub_000BB000);
X86_FUNC(sub_000BB000) {
    // Only EnemyWeapon's stage AIWpns load. Other sound bank callers unchanged.
    bool replace = game::coop::pvp::Enabled() && R32(ctx.esp) == 0x001455E1 && Prepare();
    const uint32_t stack = ctx.esp;
    std::array<uint32_t, 4> original{};
    if (replace) {
        for (uint32_t i = 0; i < 4; ++i) original[i] = R32(stack + 8 + i * 4);
        if (!original[2] || original[3] < payload_bytes) {
            LOGE("pvp: audio_bank result=capacity bytes=%u need=%u", original[3], payload_bytes);
            bank_ready = false;
            replace = false;
        } else {
            ctx.eax = path;
            W32(stack + 8, header); W32(stack + 12, header_bytes);
        }
    }
    __imp__sub_000BB000(ctx, base);
    if (replace) {
        for (uint32_t i = 0; i < 4; ++i) W32(stack + 8 + i * 4, original[i]);
        bank_ready = ctx.eax != 0;
        if (bank_ready) LOGI("pvp: audio_bank result=loaded bank=%08X", ctx.eax);
    }
}

X86_EXTERN_FUNC(__imp__sub_0013FD40);
X86_FUNC(sub_0013FD40) {
    // Match 13FD40's five stack arguments and ret 0x14. Only the remote
    // EnemyWeapon catalogue changes; PlayerWeapon synthesis stays native.
    if (game::coop::pvp::Enabled() && bank_ready && catalogue) {
        const uint32_t lo = R32(ctx.esp + 8), hi = R32(ctx.esp + 12);
        for (uint32_t i = 0; i < kCount; ++i) {
            const uint32_t record = catalogue + 16 + i * kStride;
            if (R32(record + 4) == lo && R32(record + 8) == hi) {
                ctx.eax = record + 12;
                ctx.esp += 24;
                return;
            }
        }
    }
    __imp__sub_0013FD40(ctx, base);
}
