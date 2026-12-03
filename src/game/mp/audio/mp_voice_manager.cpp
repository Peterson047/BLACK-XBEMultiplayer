#include "mp_voice_manager.h"

#include "audio/output.h"
#include "sound/spatial.h"
#include "game/mp/modes/mp_mode_manager.h"
#include "net/network.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace game::mp::audio {

VoiceManager& VoiceManager::Get() {
    static VoiceManager instance;
    return instance;
}

VoiceManager::VoiceManager() = default;

VoiceManager::~VoiceManager() {
    Shutdown();
}

uint64_t VoiceManager::NowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()
        ).count()
    );
}

bool VoiceManager::Initialize(const std::filesystem::path& voices_root) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (initialized_) return true;

    if (!GetVoiceBank().IsLoaded()) {
        GetVoiceBank().Initialize(voices_root);
    }

    sound::SetVoiceMixCallback(&VoiceManager::MixCallback);
    initialized_ = true;
    return true;
}

void VoiceManager::Shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_) return;

    sound::SetVoiceMixCallback(nullptr);
    ClearLocked();
    initialized_ = false;
}

void VoiceManager::StopAll() {
    std::lock_guard lock(mutex_);
    ClearLocked();
}

void VoiceManager::SetSoundsEnabled(bool enabled) {
    sounds_enabled_.store(enabled, std::memory_order_relaxed);
    if (!enabled) {
        std::lock_guard lock(mutex_);
        radio_gain_ = 1.0f;
        for (auto& slot : slots_) {
            if (slot.active && slot.channel != VoiceChannel::Footstep) {
                slot = {};
            }
        }
    }
}

bool VoiceManager::SoundsEnabled() const {
    return sounds_enabled_.load(std::memory_order_relaxed);
}

void VoiceManager::ClearLocked() {
    radio_gain_ = 1.0f;
    for (auto& slot : slots_) {
        slot.active = false;
        slot.buffer = nullptr;
        slot.cursor = 0;
    }
    last_reload_ms_.fill(0);
    last_pain_ms_.fill(0);
    last_spotted_ms_ = 0;
    last_local_kill_ms_ = 0;
    local_kill_streak_ = 0;
}

uint8_t VoiceManager::GetLocalPlayerId() const {
    return net::NetworkManager::Get().GetLocalPlayerId();
}

bool VoiceManager::IsTeammate(uint8_t a, uint8_t b) const {
    auto* mode = game::mp::ActiveMode();
    if (mode) return mode->IsTeammate(a, b);
    return (a % 2) == (b % 2);
}

uint8_t VoiceManager::GetPlayerTeam(uint8_t player_id) const {
    auto* mode = game::mp::ActiveMode();
    if (mode) return mode->GetTeam(player_id);
    return player_id % 2;
}

namespace {
VoiceChannel CueChannel(VoiceCue cue) {
    return cue >= VoiceCue::DieAgonizing ? VoiceChannel::Effect : VoiceChannel::Radio;
}
}
void VoiceManager::Play2D(VoiceCue cue, float volume) {
    PlayVoice(GetVoiceBank().Get(cue), volume, nullptr, 0, 0, CueChannel(cue));
}
void VoiceManager::PlayBuffer2D(const VoiceBuffer* buffer, float volume, uint32_t delay_ms, VoiceChannel channel) {
    PlayVoice(buffer, volume, nullptr, 0, 0, channel, delay_ms);
}
void VoiceManager::PlayBuffer3D(const VoiceBuffer* buffer, const float pos[3], float min_dist, float max_dist, float volume, VoiceChannel channel) {
    if (pos) PlayVoice(buffer, volume, pos, min_dist, max_dist, channel);
}
void VoiceManager::Play3D(VoiceCue cue, const float pos[3], float min_dist, float max_dist, float volume) {
    if (pos) PlayVoice(GetVoiceBank().Get(cue), volume, pos, min_dist, max_dist, CueChannel(cue));
}
void VoiceManager::PlayVoice(const VoiceBuffer* buffer, float volume, const float* pos, float min_dist,
                             float max_dist, VoiceChannel channel, uint32_t delay_ms) {
    if (!buffer || buffer->samples.empty() || !std::isfinite(volume)) return;
    if (channel != VoiceChannel::Footstep && !sounds_enabled_.load(std::memory_order_relaxed)) return;
    if (pos && (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]))) return;
    std::lock_guard lock(mutex_);
    if (!initialized_) return;
    // Slots 0/1 are speech + one bounded pending line; radio and effects cannot evict them.
    for (size_t i = 2; i < slots_.size(); ++i) {
        auto& slot = slots_[i];
        if (slot.active) continue;
        slot = {};
        slot.buffer = buffer; slot.active = true; slot.channel = channel;
        slot.volume = std::clamp(volume, 0.0f, 2.0f);
        slot.wait = std::min(delay_ms, 10000u) * 48;
        slot.is_3d = pos != nullptr;
        if (pos) {
            std::copy_n(pos, 3, slot.position);
            slot.min_dist = std::max(0.5f, min_dist);
            slot.max_dist = std::max(slot.min_dist + 1.0f, max_dist);
        }
        return;
    }
}
void VoiceManager::PlayAnnouncement(const VoiceBuffer* buffer, float volume, uint32_t delay_ms, uint8_t priority) {
    if (!buffer || buffer->samples.empty()) return;
    if (!sounds_enabled_.load(std::memory_order_relaxed)) return;
    std::lock_guard lock(mutex_);
    if (!initialized_) return;
    // Promote the pending line if the previous one finished in the last audio block.
    if (!slots_[0].active && slots_[1].active) { slots_[0] = slots_[1]; slots_[1] = {}; }
    const bool playing = slots_[0].active;
    auto& slot = slots_[playing ? 1 : 0];
    if (slot.active && slot.priority > priority) return;
    uint64_t wait = uint64_t(std::min(delay_ms, 10000u)) * 48;
    if (playing) wait = std::max(wait, uint64_t(slots_[0].wait) + slots_[0].buffer->samples.size() - slots_[0].cursor);
    // Never accumulate commentary seconds behind the action.
    if (wait > 3u * 48000u) return;
    slot = {}; slot.buffer = buffer; slot.active = true;
    slot.channel = VoiceChannel::Announcer; slot.priority = priority;
    slot.volume = std::clamp(volume, 0.0f, 2.0f); slot.wait = uint32_t(wait);
}
bool VoiceManager::AnnouncementActive() {
    std::lock_guard lock(mutex_);
    return slots_[0].active || slots_[1].active;
}
bool VoiceManager::SpeechActive() {
    std::lock_guard lock(mutex_);
    for (const auto& slot : slots_)
        if (slot.active && (slot.channel == VoiceChannel::Radio || slot.channel == VoiceChannel::Announcer)) return true;
    return false;
}
void VoiceManager::StopBuffer(const VoiceBuffer* buffer) {
    std::lock_guard lock(mutex_);
    for(auto& slot:slots_)if(slot.buffer==buffer)slot={};
}
void VoiceManager::StopAnnouncements() {
    std::lock_guard lock(mutex_);
    slots_[0] = {}; slots_[1] = {};
}

void VoiceManager::PlayFactionCallout(uint8_t player_id, FactionCallout callout, const float* pos) {
    const uint8_t local_id = GetLocalPlayerId();
    const bool is_local = (player_id == local_id);
    const uint8_t team = GetPlayerTeam(player_id);
    const VoiceBank& bank = GetVoiceBank();

    VoiceCue selected_cue = VoiceCue::CopyThat;
    switch (callout) {
        case FactionCallout::KillConfirm:
            selected_cue = bank.SelectFactionKillConfirm(team, false, false, false);
            break;
        case FactionCallout::HeadshotConfirm:
            selected_cue = bank.SelectFactionKillConfirm(team, true, false, false);
            break;
        case FactionCallout::MultiKillConfirm:
            selected_cue = bank.SelectFactionKillConfirm(team, false, true, false);
            break;
        case FactionCallout::ManDown:
            selected_cue = bank.SelectManDown(team);
            break;
        case FactionCallout::GrenadeThrow:
            selected_cue = bank.SelectGrenadeThrow(team);
            break;
        case FactionCallout::IncomingGrenade:
            selected_cue = bank.SelectIncomingGrenade(team);
            break;
        case FactionCallout::Reloading:
            selected_cue = bank.SelectReloadCallout(team);
            break;
        case FactionCallout::EnemySpotted:
            selected_cue = bank.SelectEnemySpotted(team);
            break;
        case FactionCallout::TacticalMove:
            selected_cue = bank.SelectTacticalOrder(team);
            break;
        case FactionCallout::DamageScream:
            selected_cue = bank.SelectDamageVoice(team);
            break;
        case FactionCallout::DeathGrunt:
            selected_cue = VoiceCue::DieAgonizing;
            break;
    }

    if (is_local || !pos) {
        Play2D(selected_cue, 1.0f);
    } else {
        Play3D(selected_cue, pos, 4.0f, 50.0f, 1.0f);
    }
}

void VoiceManager::OnMatchStart() {
    StopAnnouncements();
    last_local_kill_ms_ = 0;
    local_kill_streak_ = 0;
    const uint8_t local_team = GetPlayerTeam(GetLocalPlayerId());
    Play2D(GetVoiceBank().SelectMatchStart(local_team), 1.0f);
}

void VoiceManager::OnMatchEnd(uint8_t winner_team) {
    StopAnnouncements();
    if (!winner_team) return; // a draw is not a faction victory
    const uint8_t local_team = GetPlayerTeam(GetLocalPlayerId());
    // winner_team: 1 = Team 0 (Black Ops), 2 = Team 1 (Seventh Wave), 0 = Draw
    const bool won = (winner_team == 0) || (winner_team == static_cast<uint8_t>(local_team + 1));
    Play2D(GetVoiceBank().SelectMatchEnd(local_team, won), 1.0f);
}

void VoiceManager::OnKill(uint8_t killer_id, uint8_t victim_id, bool is_headshot, const float victim_pos[3]) {
    const uint8_t local_id = GetLocalPlayerId();
    const uint8_t local_team = GetPlayerTeam(local_id);
    const VoiceBank& bank = GetVoiceBank();

    // 1. Always play physical death scream (2D for local victim, 3D for remote victim)
    if (victim_id == local_id) {
        local_kill_streak_ = 0;
        Play2D(VoiceCue::DieAgonizing, 1.0f);
    } else if (victim_pos) {
        Play3D(VoiceCue::DieAgonizing, victim_pos, 4.0f, 45.0f, 1.0f);
    }

    // 2. Killer / Teammate radio callouts (CS / CrossFire style)
    if (killer_id == local_id && killer_id != victim_id) {
        const uint64_t now = NowMs();
        if (last_local_kill_ms_ != 0 && (now - last_local_kill_ms_) <= 6000) {
            ++local_kill_streak_;
        } else {
            local_kill_streak_ = 1;
        }
        last_local_kill_ms_ = now;

        const bool is_multikill = (local_kill_streak_ >= 2);
        // The custom announcer (mp_announcer.cpp) already called this kill out.
        if (!AnnouncementActive()) {
            const VoiceCue cue = bank.SelectFactionKillConfirm(local_team, is_headshot, is_multikill, false);
            Play2D(cue, 1.0f);
        }
    } else if (killer_id < 8 && killer_id != victim_id && IsTeammate(killer_id, local_id)) {
        // Teammate scored a kill: play faction radio confirmation at slightly lower radio volume
        const VoiceCue cue = bank.SelectFactionKillConfirm(local_team, is_headshot, false, false);
        Play2D(cue, 0.78f);
    } else if (victim_id < 8 && victim_id != local_id && IsTeammate(victim_id, local_id)) {
        // Teammate was killed by enemy: "Man down!" / "У нас двухсотый!"
        Play2D(bank.SelectManDown(local_team), 0.85f);
    }
}

void VoiceManager::OnPlayerDamaged(uint8_t player_id, float hp_remaining, float damage, const float pos[3]) {
    const uint64_t now = NowMs();
    if (player_id < last_pain_ms_.size()) {
        if (last_pain_ms_[player_id] != 0 && (now - last_pain_ms_[player_id]) < 450) {
            return; // 450ms cooldown to avoid machine-gun grunt stutter
        }
        last_pain_ms_[player_id] = now;
    }

    const uint8_t local_id = GetLocalPlayerId();
    const uint8_t team = GetPlayerTeam(player_id);
    if (player_id == local_id) {
        if (hp_remaining <= 28.0f && hp_remaining > 0.0f) {
            Play2D(GetVoiceBank().SelectDamageVoice(team), 0.95f);
        } else if (damage >= 8.0f) {
            Play2D(GetVoiceBank().SelectPainGrunt(), 0.85f);
        }
    } else if (pos && damage >= 12.0f) {
        Play3D(GetVoiceBank().SelectPainGrunt(), pos, 3.5f, 35.0f, 0.85f);
    }
}

void VoiceManager::OnGrenadeThrow(uint8_t player_id, const float pos[3]) {
    const uint8_t local_id = GetLocalPlayerId();
    const uint8_t thrower_team = GetPlayerTeam(player_id);
    const VoiceCue throw_cue = GetVoiceBank().SelectGrenadeThrow(thrower_team);

    if (player_id == local_id) {
        Play2D(throw_cue, 1.0f);
    } else if (pos) {
        Play3D(throw_cue, pos, 5.0f, 60.0f, 1.0f);
        // If an enemy threw a grenade close to the local listener, trigger incoming grenade warning!
        if (!IsTeammate(player_id, local_id)) {
            float listener[3]{}, front[3]{};
            sound::GetEmitterListener(listener, front);
            const float dx = pos[0] - listener[0];
            const float dy = pos[1] - listener[1];
            const float dz = pos[2] - listener[2];
            if ((dx * dx + dy * dy + dz * dz) <= (25.0f * 25.0f)) {
                const uint8_t local_team = GetPlayerTeam(local_id);
                Play2D(GetVoiceBank().SelectIncomingGrenade(local_team), 0.9f);
            }
        }
    } else if (IsTeammate(player_id, local_id)) {
        Play2D(throw_cue, 0.8f);
    }
}

void VoiceManager::OnReload(uint8_t player_id, const float pos[3]) {
    if (player_id >= last_reload_ms_.size()) return;
    const uint64_t now = NowMs();
    if (last_reload_ms_[player_id] != 0 && (now - last_reload_ms_[player_id]) < 6000) {
        return; // Cooldown so reload callout doesn't spam
    }
    last_reload_ms_[player_id] = now;

    const uint8_t local_id = GetLocalPlayerId();
    const uint8_t team = GetPlayerTeam(player_id);
    const VoiceCue cue = GetVoiceBank().SelectReloadCallout(team);

    if (player_id == local_id) {
        Play2D(cue, 0.88f);
    } else if (pos) {
        Play3D(cue, pos, 4.0f, 40.0f, 0.9f);
    }
}

void VoiceManager::OnEnemySpotted(uint8_t spotter_id, const float pos[3]) {
    const uint64_t now = NowMs();
    if (last_spotted_ms_ != 0 && (now - last_spotted_ms_) < 15000) {
        return; // 15s cooldown for tactical contact callout
    }
    last_spotted_ms_ = now;

    const uint8_t local_id = GetLocalPlayerId();
    const uint8_t team = GetPlayerTeam(spotter_id);
    const VoiceCue cue = GetVoiceBank().SelectEnemySpotted(team);

    if (spotter_id == local_id || !pos) {
        Play2D(cue, 0.92f);
    } else {
        Play3D(cue, pos, 4.0f, 45.0f, 0.92f);
    }
}

void VoiceManager::OnLocalJumpOrMelee() {
    Play2D(VoiceCue::JumpOrMelee, 0.8f);
}

void VoiceManager::Mix(float* out, uint32_t frames) {
    if (!out || frames == 0) return;

    float listener[3]{};
    float front[3]{0, 0, 1};
    sound::GetEmitterListener(listener, front);

    const float right[3] = {-front[2], 0.0f, front[0]};

    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_) return;

    const float radio_start = radio_gain_;
    const bool speech = slots_[0].active || slots_[1].active;
    const float target = speech ? 0.20f : 1.0f;
    const float duration = speech ? 0.025f : 0.15f;
    radio_gain_ = target + (radio_gain_ - target) * std::exp(-float(frames) / (48000.0f * duration));
    for (auto& slot : slots_) {
        if (!slot.active || !slot.buffer) continue;

        const auto& samples = slot.buffer->samples;
        const size_t total_samples = samples.size();
        if (slot.cursor >= total_samples) {
            slot.active = false;
            continue;
        }

        float gain_l = 0.7071f * slot.volume;
        float gain_r = 0.7071f * slot.volume;
        float gain_bl = 0.0f;
        float gain_br = 0.0f;

        if (slot.is_3d) {
            const float dx = slot.position[0] - listener[0];
            const float dy = slot.position[1] - listener[1];
            const float dz = slot.position[2] - listener[2];
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);

            if (!std::isfinite(dist) || dist >= slot.max_dist) {
                slot.cursor += frames;
                if (slot.cursor >= total_samples) slot.active = false;
                continue;
            }

            float att = 1.0f;
            if (dist > slot.min_dist) {
                const float norm = std::clamp((dist - slot.min_dist) / (slot.max_dist - slot.min_dist), 0.0f, 1.0f);
                const float window = 1.0f - (norm * norm);
                const float mid_weight = slot.min_dist / (slot.min_dist + (dist - slot.min_dist) * 0.30f);
                att = std::clamp(mid_weight * window, 0.0f, 1.0f);
            }

            const float ahead = dx * front[0] + dz * front[2];
            const float side = dx * right[0] + dz * right[2];
            const float horizontal_len = std::hypot(side, ahead);
            const float pan = (horizontal_len > 0.0001f) ? std::clamp(side / horizontal_len, -1.0f, 1.0f) : 0.0f;

            constexpr float kIldFloor = 0.22f;
            const float left_p = (1.0f - pan) * 0.5f;
            const float right_p = (1.0f + pan) * 0.5f;
            const float pan_l = std::sqrt(std::clamp(left_p * (1.0f - kIldFloor) + kIldFloor * 0.5f, 0.04f, 1.0f));
            const float pan_r = std::sqrt(std::clamp(right_p * (1.0f - kIldFloor) + kIldFloor * 0.5f, 0.04f, 1.0f));

            const float effective_gain = att * slot.volume;
            gain_l = effective_gain * pan_l;
            gain_r = effective_gain * pan_r;

            if (::audio::IsSurround()) {
                const float back_factor = (ahead < 0.0f) ? std::clamp(-ahead / horizontal_len, 0.0f, 0.7f) : 0.0f;
                gain_bl = gain_l * back_factor;
                gain_br = gain_r * back_factor;
                gain_l *= (1.0f - back_factor * 0.5f);
                gain_r *= (1.0f - back_factor * 0.5f);
            }
        }

        // a sound that starts later in this chunk, or not yet
        uint32_t start = 0;
        if (slot.wait) {
            if (slot.wait >= frames) { slot.wait -= frames; continue; }
            start = slot.wait;
            slot.wait = 0;
        }
        const size_t available = total_samples - slot.cursor;
        const uint32_t to_mix = static_cast<uint32_t>(std::min<size_t>(frames - start, available));

        for (uint32_t i = 0; i < to_mix; ++i) {
            const float duck = slot.channel == VoiceChannel::Radio ?
                radio_start + (radio_gain_ - radio_start) * float(i + start + 1) / float(frames) : 1.0f;
            const float s = samples[slot.cursor++] * duck;
            const uint32_t base = (i + start) * ::audio::kChannels;

            out[base + ::audio::FrontLeft] += s * gain_l;
            out[base + ::audio::FrontRight] += s * gain_r;

            if (::audio::IsSurround()) {
                out[base + ::audio::BackLeft] += s * gain_bl;
                out[base + ::audio::BackRight] += s * gain_br;
            }
        }

        if (slot.cursor >= total_samples) {
            slot.active = false;
        }
    }
}

void VoiceManager::MixCallback(float* out, uint32_t frames) {
    Get().Mix(out, frames);
}

} // namespace game::mp::audio
