#include "game/mp/audio/mp_voice_bank.h"
#include "game/mp/audio/mp_voice_manager.h"
#include "game/mp/modes/mp_mode_tdm.h"
#include "sound/spatial.h"
#include "audio/output.h"
#include "net/tdm/discovery.h"
#include "net/network.h"
#include "core/log.h"

#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

namespace sound {
static float g_test_listener[3]{};
static float g_test_front[3]{0, 0, 1};
static VoiceMixCallback g_test_callback = nullptr;

void SetEmitterListener(const float position[3], const float front[3]) {
    for (int i = 0; i < 3; ++i) {
        g_test_listener[i] = position[i];
        g_test_front[i] = front[i];
    }
}

void GetEmitterListener(float position[3], float front[3]) {
    for (int i = 0; i < 3; ++i) {
        position[i] = g_test_listener[i];
        front[i] = g_test_front[i];
    }
}

void SetVoiceMixCallback(VoiceMixCallback callback) {
    g_test_callback = callback;
}
} // namespace sound

namespace audio {
bool IsSurround() { return false; }
} // namespace audio

namespace net {
NetworkManager& NetworkManager::Get() {
    static NetworkManager instance;
    return instance;
}
NetworkManager::NetworkManager() {
    local_player_id_ = 0;
}
NetworkManager::~NetworkManager() = default;
} // namespace net

// the bank looks for the voice catalog beside the executable first, and logs what it loaded
namespace app {
std::filesystem::path ExeDir() { return std::filesystem::current_path(); }
} // namespace app
namespace logx {
void Write(Level, const char*, ...) {}
} // namespace logx

using namespace game::mp::audio;

#include "game/mp/audio/mp_voice_bank.cpp"
#include "game/mp/audio/mp_voice_manager.cpp"
#include "game/mp/modes/mp_mode_tdm.cpp"
#include "game/mp/modes/mp_mode_manager.cpp"
#include "net/tdm/discovery.cpp"

int main() {
    std::cout << "Starting TDM Audio & Voice System Tests..." << std::endl;

    // 1. Test VoiceBank initialization from config/tdm/voice_catalog.csv + assets/Black.iso
    VoiceBank& bank = GetVoiceBank();
    const bool loaded = bank.Initialize();
    assert(loaded && "VoiceBank failed to initialize from config/tdm/voice_catalog.csv and assets/Black.iso");
    assert(bank.IsLoaded() && "VoiceBank report is not loaded");
    assert(bank.GetCatalog().size() >= 975 && "Voice catalog table should contain all 975 transcribed tracks");

    const auto* fire_entry = bank.FindByTranscription("Fire in the hole", "en");
    assert(fire_entry != nullptr && fire_entry->in_game_id == "level_07_EN#0011" && fire_entry->track_index == 11);
    const auto* ru_gren_entry = bank.FindByInGameId("global_radio#0273");
    assert(ru_gren_entry != nullptr && ru_gren_entry->cue_name == "RuGrenade1" && ru_gren_entry->track_index == 273);

    // 2. Verify all 61 cues (Black Ops EN + Seventh Wave RU + SFX) are present, valid 48kHz float32
    for (size_t i = 0; i < static_cast<size_t>(VoiceCue::Count); ++i) {
        const auto cue = static_cast<VoiceCue>(i);
        const auto* buf = bank.Get(cue);
        assert(buf != nullptr && "Cue buffer missing");
        assert(!buf->samples.empty() && "Cue buffer has no samples");
        assert(buf->sample_rate == 48000 && "Sample rate must be 48000 Hz");

        float max_sample = 0.0f;
        for (float s : buf->samples) {
            assert(std::isfinite(s) && "Sample value is NaN or Inf");
            max_sample = std::max(max_sample, std::abs(s));
        }
        assert(max_sample > 0.01f && "Audio sample is completely silent");
        assert(max_sample <= 2.0f && "Audio sample is severely clipping");
    }
    std::cout << "  - All " << static_cast<size_t>(VoiceCue::Count) << " voice buffers (Black Ops EN + Seventh Wave RU + SFX) validated at 48000 Hz." << std::endl;

    // 3. Test Random Selection Helpers
    for (int i = 0; i < 50; ++i) {
        VoiceCue kc_male = bank.SelectKillConfirm(false);
        assert(kc_male == VoiceCue::EnemyDown || kc_male == VoiceCue::EnemyDown2 ||
               kc_male == VoiceCue::TargetDown || kc_male == VoiceCue::BringDown);

        VoiceCue kc_fem = bank.SelectKillConfirm(true);
        assert(kc_fem == VoiceCue::FemTargetDown || kc_fem == VoiceCue::FemTakeOver);

        VoiceCue ru = bank.SelectRussianChatter();
        assert(ru == VoiceCue::RuRadio0034 || ru == VoiceCue::RuRadio0035 ||
               ru == VoiceCue::RuRadio0051 || ru == VoiceCue::RuRadio0083 ||
               ru == VoiceCue::RuRadio0123 || ru == VoiceCue::RuRadio0135);

        VoiceCue dmg = bank.SelectDamageVoice();
        assert(dmg == VoiceCue::GotDamage || dmg == VoiceCue::NeedFix || dmg == VoiceCue::AdrenalinPhrase);
    }
    std::cout << "  - Random voice cue selectors tested." << std::endl;

    // 4. Test VoiceManager Initialization and Playback (2D and 3D)
    VoiceManager& manager = VoiceManager::Get();
    assert(manager.Initialize() && "VoiceManager failed to initialize");

    // Play 2D voice (Locutor / UI)
    manager.Play2D(VoiceCue::MatchStart, 1.0f);

    // Play 3D spatial voice
    float emitter_pos[3] = {10.0f, 0.0f, 5.0f};
    manager.Play3D(VoiceCue::FireInTheHole, emitter_pos, 4.0f, 60.0f, 1.0f);

    // 5. Test Mixer rendering
    // Set listener at origin facing +Z
    float listener[3] = {0.0f, 0.0f, 0.0f};
    float front[3] = {0.0f, 0.0f, 1.0f};
    sound::SetEmitterListener(listener, front);

    // Verify GetEmitterListener
    float out_listener[3]{}, out_front[3]{};
    sound::GetEmitterListener(out_listener, out_front);
    assert(std::abs(out_listener[0] - listener[0]) < 1e-5f);
    assert(std::abs(out_front[2] - front[2]) < 1e-5f);

    // Mix 480 frames (10ms at 48kHz)
    constexpr uint32_t kFrames = 480;
    std::vector<float> mix_buffer(kFrames * ::audio::kChannels, 0.0f);
    manager.Mix(mix_buffer.data(), kFrames);

    // Verify output buffer received signal on FrontLeft / FrontRight
    float energy_fl = 0.0f;
    float energy_fr = 0.0f;
    for (uint32_t i = 0; i < kFrames; ++i) {
        energy_fl += std::abs(mix_buffer[i * ::audio::kChannels + ::audio::FrontLeft]);
        energy_fr += std::abs(mix_buffer[i * ::audio::kChannels + ::audio::FrontRight]);
    }
    assert(energy_fl > 0.01f && "FrontLeft channel has no mixed signal");
    assert(energy_fr > 0.01f && "FrontRight channel has no mixed signal");
    std::cout << "  - 2D and 3D voice mixing validated into 6-channel output." << std::endl;

    // 6. Test Event Handlers (Black Ops & Seventh Wave, Headshot, Multi-kill, Reload, Spotted)
    manager.StopAll();
    manager.OnMatchStart();
    manager.OnMatchEnd(1);
    float victim_pos[3] = {5.0f, 1.0f, 2.0f};
    manager.OnKill(0, 1, true, victim_pos);   // First kill (Headshot)
    manager.OnKill(0, 3, false, victim_pos);  // Second kill within 6s (Multi-kill)
    manager.OnKill(1, 2, false, victim_pos);  // Teammate (2) killed by enemy (1) -> Man Down!
    manager.OnPlayerDamaged(0, 15.0f, 30.0f);
    manager.OnGrenadeThrow(0, emitter_pos);   // Black Ops grenade
    manager.OnGrenadeThrow(1, emitter_pos);   // Seventh Wave (Russian) grenade + Incoming warning
    manager.OnReload(0, nullptr);             // Black Ops reload
    manager.OnReload(1, emitter_pos);         // Seventh Wave (Russian) reload
    manager.OnEnemySpotted(0, nullptr);       // Enemy spotted callout
    manager.OnLocalJumpOrMelee();

    std::fill(mix_buffer.begin(), mix_buffer.end(), 0.0f);
    manager.Mix(mix_buffer.data(), kFrames);

    float post_event_energy = 0.0f;
    for (float sample : mix_buffer) {
        post_event_energy += std::abs(sample);
    }
    assert(post_event_energy > 0.05f && "Mixed audio buffer should have signal after gameplay events");

    manager.StopAll();
    // Render known signals through the real mixer: existing 2D/3D radio must
    // duck, physical effects must stay audible, speech must never overlap.
    VoiceBuffer radio, silence, effect, first, second;
    radio.samples.assign(96000,.5f); silence.samples.assign(96000,0.f);
    effect.samples.assign(480,.25f);first.samples.assign(480,.1f);second.samples.assign(480,.2f);
    for(bool spatial:{false,true}){
        manager.StopAll();
        if(spatial){const float pos[3]={0,0,1};manager.PlayBuffer3D(&radio,pos,4,60,1,VoiceChannel::Radio);}
        else manager.PlayBuffer2D(&radio,1,0,VoiceChannel::Radio);
        manager.PlayAnnouncement(&silence,1,0,1);
        for(int chunk=0;chunk<50;++chunk){std::fill(mix_buffer.begin(),mix_buffer.end(),0);manager.Mix(mix_buffer.data(),480);}
        assert(std::abs(mix_buffer[479*::audio::kChannels]-.07071f)<.002f);
        manager.PlayBuffer2D(&effect);
        std::fill(mix_buffer.begin(),mix_buffer.end(),0);manager.Mix(mix_buffer.data(),480);
        assert(std::abs(mix_buffer[479*::audio::kChannels]-(.07071f+.176775f))<.002f);
        manager.StopAnnouncements();assert(!manager.AnnouncementActive());
    }
    manager.StopAll();manager.PlayBuffer2D(&effect);manager.StopBuffer(&effect);
    std::fill(mix_buffer.begin(),mix_buffer.end(),0);manager.Mix(mix_buffer.data(),480);
    for(float sample:mix_buffer)assert(sample==0);
    manager.StopAll();manager.PlayAnnouncement(&first,1,0,1);manager.PlayAnnouncement(&second,1,0,2);
    std::vector<float> speech(960*::audio::kChannels,0);manager.Mix(speech.data(),960);
    assert(std::abs(speech[100*::audio::kChannels]-.07071f)<.001f);
    assert(std::abs(speech[600*::audio::kChannels]-.14142f)<.001f);
    assert(!manager.AnnouncementActive());
    manager.PlayAnnouncement(&first,1,1000,1);manager.StopAnnouncements();
    std::fill(speech.begin(),speech.end(),0);manager.Mix(speech.data(),960);
    for(float sample:speech)assert(sample==0); // no stale line after reset

    // Disabling multiplayer sounds silences announcer/radio/2D kill effects while preserving 3D footsteps.
    manager.StopAll();
    manager.SetSoundsEnabled(false);
    assert(!manager.SoundsEnabled());
    manager.PlayAnnouncement(&first, 1.0f, 0, 1);
    manager.PlayBuffer2D(&effect, 1.0f, 0, VoiceChannel::Effect);
    manager.Play2D(VoiceCue::MatchStart, 1.0f);
    assert(!manager.AnnouncementActive());
    assert(!manager.SpeechActive());
    std::fill(mix_buffer.begin(), mix_buffer.end(), 0.0f);
    manager.Mix(mix_buffer.data(), kFrames);
    for (float sample : mix_buffer) assert(sample == 0.0f);
    const float foot_pos[3] = {1.0f, 0.0f, 1.0f};
    manager.PlayBuffer3D(&effect, foot_pos, 3.0f, 22.0f, 0.9f, VoiceChannel::Footstep);
    std::fill(mix_buffer.begin(), mix_buffer.end(), 0.0f);
    manager.Mix(mix_buffer.data(), kFrames);
    float foot_energy = 0.0f;
    for (float sample : mix_buffer) foot_energy += std::abs(sample);
    assert(foot_energy > 0.01f && "3D footsteps must remain audible when multiplayer sounds are disabled");
    manager.SetSoundsEnabled(true);
    assert(manager.SoundsEnabled());

    manager.Shutdown();

    std::cout << "All TDM Audio & Voice System Tests Passed Successfully!" << std::endl;
    return 0;
}
