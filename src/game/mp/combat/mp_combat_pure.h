#pragma once
// The pure decisions of the stage 3 of the co-op
// (docs/COOP-ETAPA3-IA-DANO-GATILHOS.md): the PartnerHurt event, the ring
// that keeps one explosion from hurting the guest twice, and the choice of
// the one player an area trigger of the host is tested against. No game, no
// network: tests/test_coop_combat.cpp runs them.

#include <cmath>
#include <cstdint>
#include <cstring>

#include "net/coop_protocol.h"

namespace game {
namespace coop {
namespace combat {

// What hurt the pawn on the host, as the guest applies it to its own
// protagonist: a soldier's bullet (the pawn's vtable+0x20), the radial
// record an explosion queued for the pawn (+0x1E0), or a generic damage
// (the pawn's vtable+0x2C).
enum class HurtKind : uint8_t {
    kBullet = 1,
    kRadial = 2,
    kGeneric = 3,
};

inline const char* HurtKindName(HurtKind kind) {
    switch (kind) {
        case HurtKind::kBullet: return "bullet";
        case HurtKind::kRadial: return "radial";
        case HurtKind::kGeneric: return "generic";
    }
    return "none";
}

struct Hurt {
    HurtKind kind = HurtKind::kBullet;
    float damage = 0.0f;
    // A bullet: the point of the hit and the direction of the shot. A radial
    // or generic damage: the origin of the damage event (its first vector)
    // and the direction the routine was given.
    float pos[3] = {0.0f, 0.0f, 0.0f};
    float dir[3] = {0.0f, 0.0f, 0.0f};
    float radius = 0.0f;
    uint32_t type = 0;   // the damage event's type (+0x18)
    uint32_t flags = 0;  // the routine's last argument
    uint32_t part = 0;    // a bullet: the body part
    uint32_t weapon = 0;  // a bullet: the weapon's id
    // Who shot: the key and the generation of the soldier, its type and
    // where its feet were on the host.
    uint32_t shooter_a = 0, shooter_b = 0, shooter_generation = 0;
    uint16_t shooter_type = 0;
    float shooter_pos[3] = {0.0f, 0.0f, 0.0f};
    uint32_t frame = 0;  // the host's engine frame
};

// The event's fields (EventType::PartnerHurt): damage_type = the kind, value
// = the damage, pos/dir, radius, flags, hit_state = the part | the weapon
// << 8, event_id = the event's type, native_a/b/generation = the shooter's
// key, object_type = its type, activation.transform[0..2] = its feet, extra
// = the host's frame.
inline void PackHurt(const Hurt& h, net::coop::EventState* s) {
    std::memset(s, 0, sizeof(*s));
    s->event_type = static_cast<uint8_t>(net::coop::EventType::PartnerHurt);
    s->damage_type = static_cast<uint8_t>(h.kind);
    s->value = h.damage;
    s->radius = h.radius;
    for (int i = 0; i < 3; ++i) {
        s->pos[i] = h.pos[i];
        s->dir[i] = h.dir[i];
        s->activation.transform[i] = h.shooter_pos[i];
    }
    s->flags = static_cast<uint16_t>(h.flags);
    s->hit_state = (h.part & 0xFF) | ((h.weapon & 0xFFFFFF) << 8);
    s->event_id = h.type;
    s->native_a = h.shooter_a;
    s->native_b = h.shooter_b;
    s->generation = h.shooter_generation;
    s->object_type = h.shooter_type;
    s->extra = h.frame;
}

inline bool FiniteVector(const float* v, float limit) {
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(v[i]) || std::fabs(v[i]) > limit) return false;
    return true;
}

// False for an event that is not a PartnerHurt the guest can apply: a kind
// it does not know, a damage that is not a number or not a damage, a place
// out of the world.
inline bool UnpackHurt(const net::coop::EventState& s, Hurt* h) {
    if (s.event_type != static_cast<uint8_t>(net::coop::EventType::PartnerHurt)) return false;
    if (s.damage_type < 1 || s.damage_type > 3) return false;
    if (!std::isfinite(s.value) || s.value <= 0.0f || s.value > 1.0e5f) return false;
    if (!std::isfinite(s.radius) || s.radius < 0.0f || s.radius > 1.0e3f) return false;
    if (!FiniteVector(s.pos, 1.0e5f) || !FiniteVector(s.dir, 1.0e5f) ||
        !FiniteVector(s.activation.transform, 1.0e5f))
        return false;
    *h = Hurt{};
    h->kind = static_cast<HurtKind>(s.damage_type);
    h->damage = s.value;
    h->radius = s.radius;
    for (int i = 0; i < 3; ++i) {
        h->pos[i] = s.pos[i];
        h->dir[i] = s.dir[i];
        h->shooter_pos[i] = s.activation.transform[i];
    }
    h->flags = s.flags;
    h->part = s.hit_state & 0xFF;
    h->weapon = s.hit_state >> 8;
    h->type = s.event_id;
    h->shooter_a = s.native_a;
    h->shooter_b = s.native_b;
    h->shooter_generation = s.generation;
    h->shooter_type = s.object_type;
    h->frame = s.extra;
    return true;
}

// The unit direction from a point to another, or straight up when the two
// are the same place (the engine's own normalize falls back the same way).
inline void DirectionFrom(const float from[3], const float to[3], float out[3]) {
    float d[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
    const float length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(length > 1.0e-4f)) {
        out[0] = 0.0f;
        out[1] = 1.0f;
        out[2] = 0.0f;
        return;
    }
    for (int i = 0; i < 3; ++i) out[i] = d[i] / length;
}

// Who decides the radial damage of the guest (BLACK_COOP_RADIAL):
//  - host: only the host's PartnerHurt kind 2; the guest's own deliveries of
//    a queued radial record are dropped;
//  - local: only the guest's own deliveries; the host's kind 2 is dropped;
//  - dedupe (the default): both, and an explosion felt by both is applied
//    once - whichever came first wins.
enum class RadialMode : uint8_t { kHost, kLocal, kDedupe };

inline RadialMode ParseRadialMode(const char* value) {
    if (value && std::strcmp(value, "host") == 0) return RadialMode::kHost;
    if (value && std::strcmp(value, "local") == 0) return RadialMode::kLocal;
    return RadialMode::kDedupe;
}

inline const char* RadialModeName(RadialMode mode) {
    switch (mode) {
        case RadialMode::kHost: return "host";
        case RadialMode::kLocal: return "local";
        case RadialMode::kDedupe: return "dedupe";
    }
    return "dedupe";
}

// The two short memories of the dedupe: the explosions the guest felt on
// its own, and the host's radial events it applied. An explosion is the
// same one when the origins are within kReach units and the times within
// kWindowMs. A match is consumed: two barrels side by side are two
// explosions on each side, and pair one to one.
class RadialRing {
public:
    static constexpr int kSize = 8;
    static constexpr float kReach = 2.0f;
    static constexpr uint64_t kWindowMs = 1500;

    void NoteLocal(const float origin[3], uint64_t ms) { Note(local_, &local_next_, origin, ms); }
    void NoteHost(const float origin[3], uint64_t ms) { Note(host_, &host_next_, origin, ms); }
    // The host's event matches an explosion the guest already felt.
    bool TakeLocal(const float origin[3], uint64_t ms) { return Take(local_, origin, ms); }
    // The guest's own delivery matches a host event already applied.
    bool TakeHost(const float origin[3], uint64_t ms) { return Take(host_, origin, ms); }
    void Clear() { *this = RadialRing{}; }

private:
    struct Entry {
        float origin[3] = {0.0f, 0.0f, 0.0f};
        uint64_t ms = 0;
        bool used = false;
    };
    static void Note(Entry* ring, int* next, const float origin[3], uint64_t ms) {
        Entry& e = ring[*next];
        for (int i = 0; i < 3; ++i) e.origin[i] = origin[i];
        e.ms = ms;
        e.used = true;
        *next = (*next + 1) % kSize;
    }
    static bool Take(Entry* ring, const float origin[3], uint64_t ms) {
        int best = -1;
        float best_d2 = kReach * kReach;
        for (int k = 0; k < kSize; ++k) {
            const Entry& e = ring[k];
            if (!e.used) continue;
            const uint64_t age = ms >= e.ms ? ms - e.ms : e.ms - ms;
            if (age > kWindowMs) continue;
            float d2 = 0.0f;
            for (int i = 0; i < 3; ++i) d2 += (e.origin[i] - origin[i]) * (e.origin[i] - origin[i]);
            if (d2 <= best_d2) {
                best_d2 = d2;
                best = k;
            }
        }
        if (best < 0) return false;
        ring[best].used = false;
        return true;
    }
    Entry local_[kSize];
    Entry host_[kSize];
    int local_next_ = 0;
    int host_next_ = 0;
};

// The one player an area trigger of the host is tested against in a call
// (0 the host's protagonist, 1 the pawn). A trigger keeps the one it has
// while its own "inside" flag is on, so its hysteresis sees one player
// going in and out; otherwise the nearer of the two. A zone trigger (mode 4)
// and a frame with no pawn are always the protagonist's.
inline int ChooseParticipant(int current, bool inside, bool zone, bool pawn_ok, float host_d2, float pawn_d2) {
    if (zone || !pawn_ok) return 0;
    if (inside && (current == 0 || current == 1)) return current;
    return pawn_d2 < host_d2 ? 1 : 0;
}

// The segment the trigger sweeps for the pawn: from where it was to where it
// is. A pawn that jumped further than a step (a warp, the first frame) is
// tested at its place only, or the segment would cross the map.
constexpr float kMaxSweep = 3.0f;
inline bool SweepTooLong(const float from[3], const float to[3]) {
    float d2 = 0.0f;
    for (int i = 0; i < 3; ++i) d2 += (to[i] - from[i]) * (to[i] - from[i]);
    return !(d2 <= kMaxSweep * kMaxSweep);
}

// E1. The guest's push of a dynamic object. Each frame the guest puts its
// bound objects back where the host has them; an object its own physics
// moved since (its player walked into it) moved by the push. The push is a
// level direction and a strength for the host's impulse (sub_000DCF80),
// proportional to how far it went in the frame, in a bounded range.
constexpr float kPushMinMove = 0.02f;   // units: under this it did not move
constexpr float kPushReach = 2.5f;      // the player is this near the object
constexpr float kPushGain = 400.0f;     // the impulse per unit moved
constexpr float kPushMin = 20.0f;
constexpr float kPushMax = 200.0f;
constexpr uint64_t kPushEveryMs = 250;  // one request per object at most this often

struct Push {
    float dir[3] = {0.0f, 0.0f, 0.0f};
    float strength = 0.0f;
};

// The push of an object that the guest's physics moved from `host` to `now`,
// with the guest's player at `player`. False when it is not one.
inline bool PushOf(const float host[3], const float now[3], const float player[3], Push* push) {
    float d[3] = {now[0] - host[0], 0.0f, now[2] - host[2]};
    const float moved = std::sqrt(d[0] * d[0] + d[2] * d[2]);
    if (!std::isfinite(moved) || moved < kPushMinMove || moved > 2.0f) return false;
    float near2 = 0.0f;
    for (int i = 0; i < 3; ++i) near2 += (now[i] - player[i]) * (now[i] - player[i]);
    if (!(near2 <= kPushReach * kPushReach)) return false;
    push->dir[0] = d[0] / moved;
    push->dir[1] = 0.0f;
    push->dir[2] = d[2] / moved;
    float strength = moved * kPushGain;
    if (strength < kPushMin) strength = kPushMin;
    if (strength > kPushMax) strength = kPushMax;
    push->strength = strength;
    return true;
}

}  // namespace combat
}  // namespace coop
}  // namespace game
