#include "mp_footsteps.h"

#include "mp_voice_manager.h"
#include "mp_match.h"
#include "mp_puppet.h"
#include "net/network.h"
#include "core/log.h"
#include "kernel/kernel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace game::mp::audio::footsteps {
namespace {

// walk1a, walk1b | run1a, run1b, run2a, run2b
std::array<VoiceBuffer, 6> g_steps;
bool g_loaded = false, g_tried = false;

uint32_t U32(const std::vector<uint8_t>& d, size_t at) {
    if (at + 4 > d.size()) return 0;
    uint32_t v;
    std::memcpy(&v, d.data() + at, 4);
    return v;
}

// A PCM16 mono sample of an AWD bank (version 0x809), as 48 kHz float for the mixer.
bool Decode(const std::vector<uint8_t>& d, uint32_t payload, uint32_t desc, VoiceBuffer& out) {
    const uint32_t rate = U32(d, desc + 0x10), format = U32(d, desc + 0x14);
    const uint32_t size = U32(d, desc + 0x18), offset = U32(d, desc + 0x4C);
    if (format != 1 || rate < 8000 || rate > 48000 || size < 64 || payload + uint64_t(offset) + size > d.size()) return false;
    const size_t count = size / 2;
    const int16_t* pcm = reinterpret_cast<const int16_t*>(d.data() + payload + offset);
    const double step = double(rate) / 48000.0;
    const size_t frames = size_t(double(count) / step);
    out.samples.resize(frames);
    for (size_t i = 0; i < frames; ++i) {
        const double at = double(i) * step;
        const size_t a = std::min(size_t(at), count - 1), b = std::min(a + 1, count - 1);
        const float t = float(at - double(a));
        out.samples[i] = (pcm[a] * (1.0f - t) + pcm[b] * t) / 32768.0f;
    }
    out.sample_rate = 48000;
    return true;
}

void Load() {
    g_tried = true;
    std::vector<uint8_t> d;
    if (!kernel::ReadGameFile("D:\\sound\\banks\\Anim.awd", d) || U32(d, 0) != 0x809) {
        LOGW("footsteps: sound/banks/Anim.awd not found, remote players make no steps");
        return;
    }
    static const char* kNames[] = {"walk1a", "walk1b", "run1a", "run1b", "run2a", "run2b"};
    const uint32_t payload = U32(d, 8), head = U32(d, 12) + 12;
    uint32_t node = U32(d, head + 4), found = 0;
    for (int guard = 0; node && node != head && guard < 256; ++guard) {
        const uint32_t desc = U32(d, node + 8), name_at = U32(d, desc + 4);
        if (desc && name_at < d.size()) {
            const char* name = reinterpret_cast<const char*>(d.data() + name_at);
            const size_t len = strnlen(name, std::min<size_t>(32, d.size() - name_at));
            for (size_t i = 0; i < g_steps.size(); ++i)
                if (std::string(name, len) == kNames[i] && Decode(d, payload, desc, g_steps[i])) found |= 1u << i;
        }
        node = U32(d, node + 4);
    }
    g_loaded = (found & 0x3) && (found & 0x3C);
    LOGI("footsteps: loaded=%d samples=%02X", g_loaded, found);
}

struct Walker {
    bool known = false;
    float last[3]{};
    float until_step = 0;
    uint32_t parity = 0;
    float speed = 0;
};
std::array<Walker, net::kMaxPlayers> g_walkers;

}  // namespace

void Tick(float dt) {
    if (net::NetworkManager::Get().IsDedicated()) return;  // a server hears nothing
    if (!g_tried) Load();
    if (!g_loaded || !(dt > 0.0f) || dt > 0.25f || !coop::pvp::Enabled()) return;
    auto& network = net::NetworkManager::Get();
    const uint8_t local = network.GetLocalPlayerId(), present = network.GetPresentMask();
    for (uint8_t id = 0; id < net::kMaxPlayers; ++id) {
        Walker& w = g_walkers[id];
        float pos[3]{}, reported = 0;
        uint32_t flags = 0;
        const bool live = id != local && (present & (1u << id)) && coop::pvp::Health(id) > 0 &&
                          coop::BodyManager::PartnerPlace(id, pos, &reported, &flags);
        if (!live) { w.known = false; continue; }
        if (!w.known) { std::copy_n(pos, 3, w.last); w.known = true; w.until_step = 0.15f; continue; }
        const float dx = pos[0] - w.last[0], dy = pos[1] - w.last[1], dz = pos[2] - w.last[2];
        std::copy_n(pos, 3, w.last);
        const float horizontal = std::sqrt(dx * dx + dz * dz) / dt;
        // a teleport (spawn) or a fall is no stride
        if (horizontal > 15.0f || std::fabs(dy) / dt > 3.0f) { w.speed = 0; continue; }
        w.speed = w.speed * 0.8f + horizontal * 0.2f;
        const bool crouched = (flags & (1u << 2)) != 0;
        if (crouched || w.speed < 1.0f) { w.until_step = std::min(w.until_step, 0.12f); continue; }
        w.until_step -= dt;
        if (w.until_step > 0) continue;
        // walking ~2.5 m/s, running ~5, sprinting ~7: a stride a little over a metre
        const bool running = w.speed > 3.6f;
        w.until_step = std::clamp(1.15f / w.speed, 0.26f, 0.6f);
        const size_t pick = running ? 2 + (w.parity++ % 4) : (w.parity++ % 2);
        const float feet[3] = {pos[0], pos[1] + 0.1f, pos[2]};
        VoiceManager::Get().PlayBuffer3D(&g_steps[pick], feet, 3.0f, running ? 38.0f : 22.0f, running ? 0.95f : 0.55f, VoiceChannel::Footstep);
    }
}

}  // namespace game::mp::audio::footsteps
