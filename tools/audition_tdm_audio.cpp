#include "game/mp/audio/mp_voice_bank.h"
#include "game/mp/audio/mp_voice_manager.h"
#include "game/mp/modes/mp_mode_tdm.h"
#include "sound/spatial.h"
#include "audio/output.h"
#include "net/tdm/discovery.h"
#include "net/network.h"

#include <SDL3/SDL.h>
#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>
#include <vector>

namespace sound {
static float g_test_listener[3]{0, 0, 0};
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

using namespace game::mp::audio;

#include "game/mp/audio/mp_voice_bank.cpp"
#include "game/mp/audio/mp_voice_manager.cpp"
#include "game/mp/modes/mp_mode_tdm.cpp"
#include "game/mp/modes/mp_mode_manager.cpp"
#include "net/tdm/discovery.cpp"

static void SDLCALL AudioStreamCallback(void* userdata, SDL_AudioStream* stream, int additional_amount, int total_amount) {
    (void)userdata;
    (void)total_amount;
    if (additional_amount <= 0) return;

    const int frames = additional_amount / (sizeof(float) * 2);
    if (frames <= 0) return;

    // Buffer for 6 channels as expected by VoiceManager
    std::vector<float> six_channels(frames * ::audio::kChannels, 0.0f);
    VoiceManager::Get().Mix(six_channels.data(), static_cast<uint32_t>(frames));

    // Downmix to Stereo for default playback device
    std::vector<float> stereo(frames * 2, 0.0f);
    for (int i = 0; i < frames; ++i) {
        stereo[i * 2 + 0] = six_channels[i * ::audio::kChannels + ::audio::FrontLeft];
        stereo[i * 2 + 1] = six_channels[i * ::audio::kChannels + ::audio::FrontRight];
    }

    SDL_PutAudioStreamData(stream, stereo.data(), static_cast<int>(stereo.size() * sizeof(float)));
}

int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;

    std::cout << "======================================================" << std::endl;
    std::cout << " BLACK Multiplayer (TDM) - Audio Audition Player" << std::endl;
    std::cout << "======================================================" << std::endl;

    if (!SDL_Init(SDL_INIT_AUDIO)) {
        std::cerr << "Failed to init SDL audio: " << SDL_GetError() << std::endl;
        return 1;
    }

    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_F32;
    spec.channels = 2;
    spec.freq = 48000;

    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, AudioStreamCallback, nullptr);
    if (!stream) {
        std::cerr << "Failed to open audio playback stream: " << SDL_GetError() << std::endl;
        SDL_Quit();
        return 1;
    }

    VoiceManager& manager = VoiceManager::Get();
    if (!manager.Initialize()) {
        std::cerr << "Failed to initialize VoiceManager." << std::endl;
        SDL_DestroyAudioStream(stream);
        SDL_Quit();
        return 1;
    }

    SDL_ResumeAudioStreamDevice(stream);

    const bool quick = (argc > 1 && std::string(argv[1]) == "quick");
    const int divisor = quick ? 4 : 1;

    auto play_seq = [&](const char* title, auto fn, int duration_ms) {
        std::cout << "\n▶ [PLAYING] " << title << "..." << std::flush;
        fn();
        std::this_thread::sleep_for(std::chrono::milliseconds(duration_ms / divisor));
    };

    // 1. Início de Partida
    play_seq("1. Início de Partida (Global 2D)", [&]() {
        manager.OnMatchStart();
    }, 4500);

    // 2. Contato Visual ("Enemy spotted!" / "Есть контакт!")
    play_seq("2. Contato Visual (OnEnemySpotted)", [&]() {
        float enemy_pos[3] = {0.0f, 0.0f, 15.0f};
        manager.OnEnemySpotted(0, enemy_pos);
    }, 2200);

    // 3. Granada Aliada 3D
    play_seq("3. Arremesso de Granada Aliada ('Fire in the hole!' à esquerda)", [&]() {
        float pos_left[3] = {-8.0f, 0.0f, 4.0f};
        manager.OnGrenadeThrow(0, pos_left);
    }, 2500);

    // 4. Granada Inimiga Seventh Wave 3D + Alerta de Cobertura
    play_seq("4. Granada Seventh Wave ('Граната!' à direita + Alerta 'Take cover!')", [&]() {
        float pos_right[3] = {8.0f, 0.0f, 4.0f};
        manager.OnGrenadeThrow(1, pos_right);
    }, 3000);

    // 5. Headshot Kill
    play_seq("5. Headshot Kill (Player Local 2D)", [&]() {
        float dummy_pos[3] = {0.0f, 0.0f, 10.0f};
        manager.OnKill(0, 1, true, dummy_pos);
    }, 2500);

    // 6. Double / Multi-Kill Streak
    play_seq("6. Double Kill / Multi-Kill (Abate em sequência < 6s)", [&]() {
        float dummy_pos[3] = {2.0f, 0.0f, 10.0f};
        manager.OnKill(0, 2, false, dummy_pos);
    }, 2500);

    // 7. Recarregando Arma ("Reloading, cover me!")
    play_seq("7. Recarregando Arma (OnReload)", [&]() {
        float reload_pos[3] = {0.0f, 0.0f, 0.0f};
        manager.OnReload(0, reload_pos);
    }, 2500);

    // 8. Chamada de Rádio Seventh Wave (Russo)
    play_seq("8. Rádio Seventh Wave (Facção Russa 3D à frente)", [&]() {
        float ru_pos[3] = {0.0f, 0.0f, 8.0f};
        manager.PlayFactionCallout(1, FactionCallout::TacticalMove, ru_pos);
    }, 3000);

    // 9. Morte Agonizante
    play_seq("9. Morte Agonizante (3D na vítima)", [&]() {
        float victim_pos[3] = {2.0f, 0.0f, 5.0f};
        manager.OnKill(1, 0, false, victim_pos);
    }, 3000);

    // 10. Fim de Partida
    play_seq("10. Fim de Partida (Global 2D)", [&]() {
        manager.OnMatchEnd(0);
    }, 5500);

    std::cout << "\n\n✔ Demonstração sonora concluída com sucesso!" << std::endl;

    manager.StopAll();
    manager.Shutdown();
    SDL_DestroyAudioStream(stream);
    SDL_Quit();
    return 0;
}
