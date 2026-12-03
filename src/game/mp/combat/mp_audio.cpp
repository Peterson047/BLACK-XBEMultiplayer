#include "mp_audio.h"
#include "mp_match.h"
#include "sound/spatial.h"
#include "xdk/hle.h"
#include <cstdlib>
#include <cstring>
#include <cmath>
#include "core/log.h"

using namespace kernel;

// The spatial audio of the remote shots: every remote player owns an audio
// context of its own (an EnemyWeapon record the body prepares), and the two
// native hooks tag the submissions that carry them. The old layer kept ONE
// global slot (`remote_context`): with the team modes, every body ticked it
// over the last one in the same frame, so the shots of the second and of the
// fourth player were spatialized from the wrong shooter (or not at all). The
// registry keys the contexts by the remote player's id instead.
namespace {

constexpr size_t kMaxRemoteAudio = 8;  // net::kMaxPlayers

struct Entry {
    uint32_t context = 0;
    uint32_t weapon = 0;
};
Entry g_entries[kMaxRemoteAudio];

// Native variants are 0xB0 bytes (13D530). A process-owned copy per player
// keeps the range adjustment out of the shared catalogue and the local weapon
// audio: two players with different weapons must not share one definition.
struct Extended {
    uint32_t source = 0;  // the original definition the copy holds
    uint32_t copy = 0;
};
Extended g_extended[kMaxRemoteAudio];

constexpr float kRemoteRangeScale = 2;
constexpr uint8_t kAllPlayers = 0xFF;
// The radius of the remote shot, in meters. Tactical FPS gunshot reach:
// across Veblensk City Street and typical PvP maps, spawn-to-spawn distance is
// ~120-150 meters. A base radius of 300m ensures every weapon report is clearly
// audible from one base to the other, while maintaining realistic volume falloff.
constexpr float kRemoteRadius = 300.0f;
// The minimum distance is at most a share of the radius to clamp catalogue anomalies.
constexpr float kRemoteMinShare = 0.15f;

bool Enabled() {
    static const bool enabled = [] {
        const char* value = std::getenv("BLACK_PVP_SPATIAL_AUDIO");
        return !value || value[0] != '0';
    }();
    return enabled;
}

// The radius in meters, for a session that wants another one.
float RemoteRadius() {
    static const float radius = [] {
        const char* value = std::getenv("BLACK_PVP_REMOTE_RANGE");
        if (!value || !*value) return kRemoteRadius;
        const float meters = std::strtof(value, nullptr);
        return std::isfinite(meters) && meters > 0 ? meters : kRemoteRadius;
    }();
    return radius;
}

// Tactical FPS ballistic audio profiles by weapon category:
// Ensures every weapon reaches far past spawn-to-spawn (~120-150m) with appropriate presence.
float WeaponRemoteRadius(uint32_t weapon) {
    const float base_radius = RemoteRadius();
    // If the user set an explicit override in BLACK_PVP_REMOTE_RANGE, respect it directly
    const char* env_range = std::getenv("BLACK_PVP_REMOTE_RANGE");
    if (env_range && *env_range) return base_radius;

    switch (weapon) {
        case 3:  // Walther2000 (Sniper Rifle)
            return std::max(base_radius, 360.0f);
        case 6:  // AK47 (7.62mm Assault Rifle)
        case 13: // M16 A2 (5.56mm Assault Rifle)
        case 5:  // G36C (5.56mm Assault Rifle)
            return std::max(base_radius, 320.0f);
        case 12: // Magnum (.44 Heavy Revolver)
            return std::max(base_radius, 290.0f);
        case 16: // MP5 (9mm SMG)
        case 10: // P90 (5.7mm SMG)
        case 4:  // Uzi (9mm SMG)
        case 9:  // MAC10 Elite (SMG)
            return std::max(base_radius, 270.0f);
        case 1:  // DC3 Elite (Handgun)
        case 15: // Glock (Handgun)
        default:
            return std::max(base_radius, 250.0f);
    }
}

// Tactical FPS near-field punch distances (in meters) by weapon caliber/class:
float WeaponPunchDistance(uint32_t weapon) {
    switch (weapon) {
        case 3:  // Walther 2000 Sniper Rifle
            return 25.0f;
        case 6:  // AK47 Assault Rifle (7.62mm)
            return 22.0f;
        case 13: // M16 A2 Assault Rifle (5.56mm)
        case 5:  // G36C Assault Rifle (5.56mm)
            return 20.0f;
        case 12: // Magnum .44 Heavy Revolver
            return 18.0f;
        case 16: // MP5 SMG
        case 10: // P90 SMG
            return 14.0f;
        case 4:  // Uzi SMG
        case 9:  // MAC10 Elite SMG
            return 12.0f;
        case 1:  // DC3 Elite Handgun
        case 15: // Glock Handgun
        default:
            return 10.0f;
    }
}

void ExtendRange(uint8_t player, uint32_t context, uint32_t weapon) {
    if (player >= kMaxRemoteAudio || !context) return;
    uint32_t& copy = g_extended[player].copy;
    const uint32_t original = R32(context + 0x58);
    if (!original || original == copy) return;  // nothing to widen / already ours
    const float radius = WeaponRemoteRadius(weapon);
    const float max_distance = radius;
    const float min_distance = WeaponPunchDistance(weapon);
    if (!(min_distance > 0 && max_distance > min_distance)) return;
    // The buffer is kept once allocated: a player that changes weapon only
    // refills the copy it already has (the variant dies, the copy is ours).
    const bool refill = !copy || g_extended[player].source != original;
    if (!copy) {
        copy = mem::AllocSystem(0xB0, 16);
        if (!copy) return;
    }
    if (refill) {
        std::memcpy(HostPtr(copy), HostPtr(original), 0xB0);
        // Discrete single-shot mode across all weapons (guarantees sub_0014AE60 triggers):
        G<uint8_t>(copy + 0xAC) = 0;
        G<float>(copy + 0x9C) = min_distance;
        G<float>(copy + 0xA0) = max_distance;
        // Crucial fix: 0xA4 is the native crossover distance to the distant sample.
        // If distance exceeds 0xA4, native sub_0014AE60 drops the signature weapon shot
        // and plays sample +0x50 (which for pistols is Distant0 = 0-amplitude silence!).
        // Setting crossover distance to max_distance guarantees the iconic weapon shot
        // is preserved and spatialized across the entire map, spawn-to-spawn (~120m-150m).
        G<float>(copy + 0xA4) = max_distance;

        // Volume scale normalization: clamp AK47 from anomalous 7.00 to 1.30,
        // and safeguard all weapons against distorted or zero volume factors.
        float& vol_scale = G<float>(copy + 0xA8);
        if (weapon == 6 && vol_scale > 2.0f) {
            vol_scale = 1.30f;
        } else if (vol_scale <= 0.0f || !std::isfinite(vol_scale)) {
            vol_scale = 0.80f;
        } else if (vol_scale > 2.0f) {
            vol_scale = 1.00f;
        }

        // Defense-in-depth: remap silent Distant0 key (0x78) or null distant key
        static constexpr uint64_t kDistant0Key = 0x604dcafab08d3000ULL;
        static constexpr uint64_t kPstlDst0Key = 0xa79c765486213000ULL;
        static constexpr uint64_t kMgnDst0Key  = 0x94615046052f8000ULL;
        uint64_t& dist_key = G<uint64_t>(copy + 0x78);
        if (dist_key == kDistant0Key || dist_key == 0) {
            dist_key = (weapon == 1 || weapon == 15) ? kPstlDst0Key : kMgnDst0Key;
        } else if ((weapon == 3 || weapon == 12) && dist_key == kPstlDst0Key) {
            // Sniper and Magnum produce heavy echoing distant crack, not pistol pop
            dist_key = kMgnDst0Key;
        }

        g_extended[player].source = original;
        LOGI("pvp: audio what=range player=%u weapon=%u minimum=%.2f maximum=%.2f crossover=%.2f vol_scale=%.2f radius=%.1f",
             player, weapon, min_distance, max_distance, max_distance, vol_scale, radius);
    }
    W32(context + 0x58, copy);
}

thread_local const sound::WorldEmitter* submitting = nullptr;
uint32_t submitting_weapon = 0;  // engine thread only, for the audit log
uint8_t submitting_player = 0xFF;  // the remote player whose shot is submitted
uint32_t BufferOf(uint32_t channel) {
    const uint32_t voice = channel ? R32(channel + 0x38) : 0;
    return voice ? R32(voice + 0xBC) : 0;
}

void Clear(uint8_t player) {
    if (player >= kMaxRemoteAudio) return;
    g_entries[player] = {};  // the copy buffer survives: it is refilled by the next weapon
}

}  // namespace

namespace game::coop::pvp_audio {

void SetContext(uint8_t player, uint32_t context, uint32_t weapon) {
    if (!Enabled() || !context) {
        if (player == kAllPlayers)
            for (uint8_t i = 0; i < kMaxRemoteAudio; ++i) Clear(i);
        else
            Clear(player);
        return;
    }
    if (player >= kMaxRemoteAudio) return;
    // a context belongs to one shooter: a recycled record swapped hands
    for (uint8_t i = 0; i < kMaxRemoteAudio; ++i)
        if (i != player && g_entries[i].context == context) g_entries[i] = {};
    g_entries[player] = {context, weapon};
    ExtendRange(player, context, weapon);
}

void Reset() {
    if (!Enabled()) return;
    for (uint8_t i = 0; i < kMaxRemoteAudio; ++i) g_entries[i] = {};
    // the contexts die with the world; the copies are refilled by the next
    // weapon (forget their source association, keep the buffers)
    for (uint8_t i = 0; i < kMaxRemoteAudio; ++i) g_extended[i].source = 0;
}

bool Registered(uint32_t context, uint32_t* weapon, uint8_t* player) {
    if (!context) return false;
    for (uint8_t i = 0; i < kMaxRemoteAudio; ++i)
        if (g_entries[i].context == context) {
            if (weapon) *weapon = g_entries[i].weapon;
            if (player) *player = i;
            return true;
        }
    return false;
}

}  // namespace game::coop::pvp_audio

// EnemyWeapon submission: ECX=context; BC860 eventually configures a pooled
// native channel, whose sound voice (+38) owns the host buffer at +BC.
X86_EXTERN_FUNC(__imp__sub_0014AE60);
X86_FUNC(sub_0014AE60) {
    using namespace game::coop::pvp_audio;
    sound::WorldEmitter emitter;
    struct RestoreSubmission {
        const sound::WorldEmitter* previous;
        uint32_t previous_weapon;
        uint8_t previous_player;
        ~RestoreSubmission() {
            submitting = previous;
            submitting_weapon = previous_weapon;
            submitting_player = previous_player;
        }
    } restore{submitting, submitting_weapon, submitting_player};
    if (game::coop::pvp::Enabled() && Registered(ctx.ecx, &submitting_weapon, &submitting_player)) {
        for (int i = 0; i < 3; ++i) emitter.position[i] = G<float>(ctx.ecx + 0x10 + i * 4);
        const uint32_t definition = R32(ctx.ecx + 0x58);
        if (definition) {
            emitter.min_distance = G<float>(definition + 0x9C);
            emitter.max_distance = G<float>(definition + 0xA0);
        }
        emitter.player = submitting_player;
        emitter.weapon = submitting_weapon;
        submitting = &emitter;
    } else {
        submitting = nullptr;
        submitting_weapon = 0;
        submitting_player = 0xFF;
    }
    __imp__sub_0014AE60(ctx, base);
}

// Every new assignment clears a previous emitter before a pooled buffer can
// be reused by another sound. Only a registered remote submission tags it.
X86_EXTERN_FUNC(__imp__sub_000BC860);
X86_FUNC(sub_000BC860) {
    using namespace game::coop::pvp_audio;
    const uint32_t channel = R32(ctx.esp + 4);
    sound::SetWorldEmitter(BufferOf(channel), nullptr);
    __imp__sub_000BC860(ctx, base);
    if ((ctx.eax & 0xFF) && submitting) {
        const uint32_t buffer = BufferOf(channel);
        sound::SetWorldEmitter(buffer, submitting);
        static const bool audit = [] {
            const char* value = std::getenv("BLACK_PVP_AUDIO_AUDIT");
            return value && value[0] == '1';
        }();
        // one line per player and weapon: with N shooters the counter of the
        // weapon alone hid every player but the first
        static uint32_t counts[kMaxRemoteAudio][17]{};
        if (audit && submitting_weapon < 17 && submitting_player < kMaxRemoteAudio &&
            counts[submitting_player][submitting_weapon]++ < 4)
            LOGI("pvp: audio what=voice weapon=%u player=%u buffer=%08X", submitting_weapon, submitting_player,
                 buffer);
    }
}
