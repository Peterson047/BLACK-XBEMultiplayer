#pragma once

#include "mp_voice_bank.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace game::mp::audio {

enum class FactionCallout : uint32_t {
    KillConfirm,
    HeadshotConfirm,
    MultiKillConfirm,
    ManDown,
    GrenadeThrow,
    IncomingGrenade,
    Reloading,
    EnemySpotted,
    TacticalMove,
    DamageScream,
    DeathGrunt
};

enum class VoiceChannel { Effect, Radio, Announcer, Footstep };

struct ActiveVoiceSlot {
    VoiceChannel channel = VoiceChannel::Effect;
    uint8_t priority = 0;
    const VoiceBuffer* buffer = nullptr;
    size_t cursor = 0;
    bool active = false;
    bool is_3d = false;
    float position[3]{};
    float min_dist = 4.0f;
    float max_dist = 60.0f;
    float volume = 1.0f;
    uint32_t wait = 0;  // frames of silence before the sound starts
};

class VoiceManager {
public:
    static constexpr size_t kMaxVoices = 16;

    static VoiceManager& Get();

    VoiceManager();
    ~VoiceManager();

    VoiceManager(const VoiceManager&) = delete;
    VoiceManager& operator=(const VoiceManager&) = delete;

    bool Initialize(const std::filesystem::path& voices_root = {});
    void Shutdown();
    void StopAll();
    void SetSoundsEnabled(bool enabled);
    bool SoundsEnabled() const;

    // Direct playback APIs
    void Play2D(VoiceCue cue, float volume = 1.0f);
    void Play3D(VoiceCue cue, const float pos[3], float min_dist = 4.0f, float max_dist = 60.0f, float volume = 1.0f);
    // a buffer of its own (footsteps): a free voice or nothing, never one evicted
    void PlayBuffer2D(const VoiceBuffer* buffer, float volume = 1.0f, uint32_t delay_ms = 0, VoiceChannel channel = VoiceChannel::Effect);
    void PlayBuffer3D(const VoiceBuffer* buffer, const float pos[3], float min_dist, float max_dist, float volume, VoiceChannel channel = VoiceChannel::Effect);

    void PlayAnnouncement(const VoiceBuffer* buffer, float volume, uint32_t delay_ms, uint8_t priority);
    bool AnnouncementActive();
    bool SpeechActive();
    void StopAnnouncements();
    void StopBuffer(const VoiceBuffer* buffer);

    // Contextual faction-based playback (English for Black Ops, Russian for Seventh Wave)
    void PlayFactionCallout(uint8_t player_id, FactionCallout callout, const float* pos = nullptr);

    // Event hooks
    void OnMatchStart();
    void OnMatchEnd(uint8_t winner_team);
    void OnKill(uint8_t killer_id, uint8_t victim_id, bool is_headshot, const float victim_pos[3] = nullptr);
    void OnPlayerDamaged(uint8_t player_id, float hp_remaining, float damage, const float pos[3] = nullptr);
    void OnGrenadeThrow(uint8_t player_id, const float pos[3]);
    void OnReload(uint8_t player_id, const float pos[3] = nullptr);
    void OnEnemySpotted(uint8_t spotter_id, const float pos[3] = nullptr);
    void OnLocalJumpOrMelee();

    // Mixer callback (called by sound::Render on audio output thread)
    void Mix(float* out, uint32_t frames);
    static void MixCallback(float* out, uint32_t frames);

private:
    uint8_t GetLocalPlayerId() const;
    bool IsTeammate(uint8_t a, uint8_t b) const;
    uint8_t GetPlayerTeam(uint8_t player_id) const;
    static uint64_t NowMs();

    void ClearLocked();
    void PlayVoice(const VoiceBuffer* buffer, float volume, const float* pos, float min_dist, float max_dist, VoiceChannel channel, uint32_t delay_ms = 0);
    float radio_gain_ = 1.0f;
    std::mutex mutex_;
    std::array<ActiveVoiceSlot, kMaxVoices> slots_{};
    std::array<uint64_t, 8> last_reload_ms_{};
    std::array<uint64_t, 8> last_pain_ms_{};
    uint64_t last_spotted_ms_ = 0;
    uint64_t last_local_kill_ms_ = 0;
    uint32_t local_kill_streak_ = 0;
    std::atomic<bool> sounds_enabled_{true};
    bool initialized_ = false;
};

} // namespace game::mp::audio
