#include "mp_announcer.h"

#include "mp_voice_manager.h"
#include "app/app.h"
#include "core/log.h"
#include "net/network.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace game::mp::audio::announcer {
namespace {

constexpr float kHeadshotVolume = 0.55f;  // the headshot effects sit under the voices (about -5 dB)

constexpr uint32_t kMultiKillWindowMs = 10000;  // the next kill within this keeps the multi kill going (a respawn is ~6 s)

uint64_t NowMs() {
    using namespace std::chrono;
    return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// A WAV file as the voice mixer plays it: 48 kHz mono float.
bool LoadWav(const std::filesystem::path& path, VoiceBuffer& out) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return false;
    const auto bytes = file.tellg();
    if (bytes <= 0 || bytes > 16 * 1024 * 1024) return false;
    std::vector<uint8_t> data(static_cast<size_t>(bytes));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(data.data()), bytes)) return false;
    if (data.size() < 44 || std::memcmp(data.data(), "RIFF", 4) || std::memcmp(data.data() + 8, "WAVE", 4)) return false;
    auto u16 = [&](size_t at) { return uint16_t(data[at] | data[at + 1] << 8); };
    auto u32 = [&](size_t at) { return uint32_t(u16(at) | uint32_t(u16(at + 2)) << 16); };
    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    const uint8_t* pcm = nullptr;
    size_t pcm_bytes = 0;
    for (size_t at = 12; at + 8 <= data.size();) {
        const uint32_t size = u32(at + 4);
        if (at + 8 + size > data.size()) break;
        if (!std::memcmp(data.data() + at, "fmt ", 4) && size >= 16) {
            format = u16(at + 8); channels = u16(at + 10); rate = u32(at + 12); bits = u16(at + 22);
        } else if (!std::memcmp(data.data() + at, "data", 4)) {
            pcm = data.data() + at + 8; pcm_bytes = size;
        }
        at += 8 + size + (size & 1);
    }
    if (format != 1 || bits != 16 || !channels || !rate || !pcm) return false;
    const size_t frames = pcm_bytes / (2u * channels);
    std::vector<float> mono(frames);
    for (size_t i = 0; i < frames; ++i) {
        float sum = 0;
        for (uint16_t c = 0; c < channels; ++c) {
            const size_t at = (i * channels + c) * 2;
            sum += float(int16_t(pcm[at] | pcm[at + 1] << 8)) / 32768.0f;
        }
        mono[i] = sum / channels;
    }
    // the mixer runs at 48 kHz: other rates are resampled linearly
    out.sample_rate = 48000;
    if (rate == 48000) { out.samples = std::move(mono); return !out.samples.empty(); }
    const double step = double(rate) / 48000.0;
    out.samples.resize(size_t(double(frames) / step));
    for (size_t i = 0; i < out.samples.size(); ++i) {
        const double pos = double(i) * step;
        const size_t a = size_t(pos);
        const float f = float(pos - double(a));
        const float s0 = mono[std::min(a, frames - 1)], s1 = mono[std::min(a + 1, frames - 1)];
        out.samples[i] = s0 + (s1 - s0) * f;
    }
    return !out.samples.empty();
}

struct Bank {
    std::unordered_map<std::string, std::vector<VoiceBuffer>> sounds;
    bool loaded = false;
};

std::filesystem::path FindDirectory() {
    namespace fs = std::filesystem;
    std::error_code ec;
    for (fs::path dir : {app::ExeDir(), fs::current_path(ec)}) {
        for (int i = 0; i < 6 && !dir.empty(); ++i) {
            if (fs::is_directory(dir / "assets" / "sounds" / "kill", ec)) return dir / "assets" / "sounds" / "kill";
            if (!dir.has_parent_path() || dir.parent_path() == dir) break;
            dir = dir.parent_path();
        }
    }
    return {};
}

std::mutex g_lock;
Bank g_bank;
std::mt19937 g_random{uint32_t(NowMs())};
std::atomic<uint64_t> g_spoke_at{0};

// Reads the kill sounds; takes no lock (Preload runs it on its own thread).
Bank LoadBank() {
    Bank bank;
    bank.loaded = true;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = FindDirectory();
    size_t count = 0;
    if (!dir.empty()) {
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (entry.path().extension() != ".wav") continue;
            std::string name = entry.path().stem().string();
            // name_1, name_2...: the variants of one sound
            if (const auto bar = name.rfind('_'); bar != std::string::npos && bar + 1 < name.size() &&
                name.find_first_not_of("0123456789", bar + 1) == std::string::npos)
                name.resize(bar);
            VoiceBuffer buffer;
            if (!LoadWav(entry.path(), buffer)) {
                LOGW("announcer: unreadable %s (48 kHz mono PCM16 WAV expected)", entry.path().string().c_str());
                continue;
            }
            bank.sounds[name].push_back(std::move(buffer));
            ++count;
        }
    }
    LOGI("announcer: loaded=%zu sounds=%zu dir=%s", count, bank.sounds.size(), dir.empty() ? "none" : dir.string().c_str());
    return bank;
}

std::atomic<bool> g_preloading{false};

// Called with g_lock held. While Preload reads the files the bank is empty (a
// kill then has no sound rather than stalling the game on the disk); without
// Preload the first call reads them.
Bank& Sounds() {
    static Bank empty;
    if (g_bank.loaded) return g_bank;
    if (g_preloading.load()) return empty;
    g_bank = LoadBank();
    return g_bank;
}

// Plays one variant of the sound; false when there is none.


uint32_t Play(const char* name, float volume = 1.0f, uint32_t delay_ms = 0, bool line = false) {
    const VoiceBuffer* pick = nullptr;
    {
        std::lock_guard lock(g_lock);
        auto& bank = Sounds();
        const auto it = bank.sounds.find(name);
        if (it == bank.sounds.end() || it->second.empty()) return false;
        pick = &it->second[g_random() % it->second.size()];
    }
    if (line) VoiceManager::Get().PlayAnnouncement(pick, volume, delay_ms,
        !std::strcmp(name, "first_blood") ? 3 : !std::strcmp(name, "revenge") ? 1 : 2);
    else VoiceManager::Get().PlayBuffer2D(pick, volume, delay_ms);
    LOGI("announcer: play=%s", name);
    return uint32_t((pick->samples.size() + 47) / 48);
}

bool Announce(const char* name, uint32_t delay_ms = 0) {
    if (!Play(name, 1.0f, delay_ms, true)) return false;
    g_spoke_at.store(NowMs());
    return true;
}

void StopEffect(const char* name) {
    std::lock_guard lock(g_lock);
    const auto found = g_bank.sounds.find(name);
    if (found != g_bank.sounds.end())
        for (const auto& buffer : found->second) VoiceManager::Get().StopBuffer(&buffer);
}

// The local player's run: kills since the last death, the multi kill chain,
// who killed us last, whether this match had its first blood.
struct State {
    uint32_t match = 0;
    bool first_blood_done = false;
    uint32_t streak = 0;
    uint32_t chain = 0;
    uint64_t last_kill_at = 0;
    uint8_t last_killer = 0xFF;
} g_state;

}  // namespace

void OnKill(uint8_t killer, uint8_t victim, uint32_t /*weapon*/, bool headshot, uint32_t match_id) {
    const uint8_t me = net::NetworkManager::Get().GetLocalPlayerId();
    std::string line;
    bool head_effect = false;
    {
        std::lock_guard lock(g_lock);
        State& s = g_state;
        if (match_id != s.match) s = State{match_id};
        const bool real_kill = killer < net::kMaxPlayers && killer != victim;
        const bool first_blood = real_kill && !s.first_blood_done;
        if (real_kill) s.first_blood_done = true;
        if (victim == me) {
            s.streak = s.chain = 0;
            s.last_kill_at = 0;
            if (real_kill) s.last_killer = killer;
        }
        if (killer == me && real_kill && victim < net::kMaxPlayers) {
            const uint64_t now = NowMs();
            s.chain = (s.last_kill_at && now - s.last_kill_at <= kMultiKillWindowMs) ? s.chain + 1 : 1;
            s.last_kill_at = now;
            ++s.streak;
            const bool revenge = victim == s.last_killer;
            if (revenge) s.last_killer = 0xFF;
            // one line per kill, the rarest first
            if (s.chain >= 4) line = "multi_kill";
            else if (s.chain == 3) line = "triple_kill";
            else if (s.chain == 2) line = "double_kill";
            else if (s.streak == 15) line = "unstoppable";
            else if (s.streak == 10) line = "rampage";
            else if (s.streak == 5) line = "killing_spree";
            else if (first_blood) line = "first_blood";
            else if (revenge) line = "revenge";
            head_effect = headshot;
        }
    }
    if(head_effect){StopEffect("headshot_hit");StopEffect("headshot_kill");}
    const uint32_t head_ms = head_effect ? Play("headshot_kill", kHeadshotVolume) : 0;
    if (line.empty()) return;
    // after the headshot effect, not on top of it: the two at once masked each other
    Announce(line.c_str(), head_ms);
}

void Reset() {
    std::lock_guard lock(g_lock);
    g_state = State{};
    g_spoke_at.store(0);
    VoiceManager::Get().StopAnnouncements();
}

void Preload() {
    static std::atomic<bool> started{false};
    if (started.exchange(true)) return;
    g_preloading.store(true);
    std::thread([] {
        Bank bank = LoadBank();
        std::lock_guard lock(g_lock);
        if (!g_bank.loaded) g_bank = std::move(bank);
        g_preloading.store(false);
    }).detach();
}

void OnLocalHeadHit() {
    static std::atomic<uint64_t> last{0};
    const uint64_t now=NowMs(),previous=last.exchange(now);
    if(previous && now-previous<100)return;
    StopEffect("headshot_hit");Play("headshot_hit", kHeadshotVolume);
}  // our bullet in someone's head

bool Speaking() { return VoiceManager::Get().AnnouncementActive(); }

bool SpokeRecently() {
    const uint64_t at = g_spoke_at.load();
    return at && NowMs() - at < 250;
}

}  // namespace game::mp::audio::announcer
