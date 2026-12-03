#include "mp_match.h"
#include "tdm_native_session.h"
// The stage 3 of the co-op (docs/COOP-ETAPA3-IA-DANO-GATILHOS.md): the AI of
// the host perceives and shoots the pawn, what hurts the pawn hurts the
// guest, and the area triggers of the host count both players. The pure
// decisions are in coop_combat_pure.h (tests/test_coop_combat.cpp).

#include "mp_combat.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "core/log.h"
#include "mp_adapter.h"
#include "mp_puppet.h"
#include "coop_registry.h"
#include "mp_world.h"
#include "layout.h"
#include "net/coop_session.h"
#include "net/network.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"

using namespace kernel;

namespace game {
namespace coop {
namespace combat {
namespace {

// The AI manager (LAYOUT.md §4): the table of the nameable actors at
// +0xFB0 (12 bytes a place: the kind at +0, the actor at +4) and the
// squad of the script at +0x22974..+0x22980 (four actors the soldiers of
// the team 1 test for sight, sub_001AD440).
constexpr uint32_t kAiManager = 0x002D1988;
constexpr uint32_t kAiTableKind = 0xFB0;
constexpr uint32_t kAiTableActor = 0xFB4;
constexpr uint32_t kAiTableStride = 12;
constexpr uint32_t kAiTableSize = 32;
constexpr uint32_t kAiSquad = 0x22974;
constexpr uint32_t kAiSquadCount = 4;
// The actor.
constexpr uint32_t kActorWeapon = 0x29C;
constexpr uint32_t kActorTeam = 0x39C;
constexpr uint32_t kActorAiSlot = 0x378;
// The soldier's controller and its sensor (ctrl+0x160): the controller of
// the sensor at +0x130, its records (three of 0x60) at +0, the current one
// at +0x120, the mask of the places the records hold at +0x124, the mode at
// +0x12C (1 players only, 2 no players). A record's +7 is "a player".
constexpr uint32_t kCtrlActor = 0x8C;
constexpr uint32_t kCtrlTeamTarget = 0x1EF0;
constexpr uint32_t kCtrlHostile = 0x4D;
constexpr uint32_t kCtrlSeen = 0x72C;  // a bit per place of the table: seen now
constexpr uint32_t kCtrlSensor = 0x160;
constexpr uint32_t kSensorController = 0x130;
constexpr uint32_t kSensorCurrent = 0x120;
constexpr uint32_t kSensorMask = 0x124;
constexpr uint32_t kSensorMode = 0x12C;
constexpr uint32_t kRecordStride = 0x60;
constexpr uint32_t kRecordPlayer = 0x07;
// The native routines.
constexpr uint32_t kOfferTarget = 0x001A7930;  // stdcall (sensor, place, flag), ret 0xC
// The protagonist's own methods (vtable 0x28CFE0).
constexpr uint32_t kProtagonistBullet = 0x20;   // sub_001ED990
constexpr uint32_t kProtagonistGeneric = 0x2C;  // sub_001ED2B0
// The return address of the delivery of a queued radial record
// (sub_001CE790, `call [eax+0x2C]` at 0x1CE80F).
constexpr uint32_t kRadialDeliveryReturn = 0x001CE812;
// The protagonist's damage is scaled by 0.8 in sub_001ED2B0 ([0x295DB8]),
// not in sub_001ED990: a bullet given to the generic method is scaled back.
constexpr float kGenericScale = 0.8f;

uint32_t Bits(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, 4);
    return bits;
}

uint64_t NowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

bool Flag(const char* name, bool fallback) {
    const char* value = std::getenv(name);
    if (!value || !value[0]) return fallback;
    return value[0] != '0';
}

RadialMode Radial() {
    static const RadialMode mode = ParseRadialMode(std::getenv("BLACK_COOP_RADIAL"));
    return mode;
}

// The counters of the round (always in the summary).
struct Counters {
    // host
    std::atomic<uint32_t> offered{0}, accepted{0}, filter_in{0}, filter_out{0}, fake_weapon{0};
    std::atomic<uint32_t> vision_calls{0}, vision_inserted{0}, vision_full{0};
    std::atomic<uint32_t> pawn_ticks{0}, melee_blocked{0}, closing{0}, turned{0}, capsule_hits{0}, aimed{0}, advanced{0}, scored{0};
    std::atomic<uint32_t> pushes_asked{0}, pushes_applied{0}, pushes_refused{0};
    std::atomic<uint32_t> shots_pawn{0}, shots_protagonist{0}, shots_other{0};
    std::atomic<uint32_t> sent[4]{};
    std::atomic<uint32_t> trigger_calls{0}, trigger_pawn{0}, trigger_pawn_fired{0};
    // guest
    std::atomic<uint32_t> received{0}, refused{0}, dropped{0};
    std::atomic<uint32_t> applied[4]{};
    std::atomic<uint32_t> native_bullet{0}, native_generic{0};
    std::atomic<uint32_t> deduped{0}, local_radial{0}, local_deduped{0};
    void Reset() {
        for (auto* c : {&offered, &accepted, &filter_in, &filter_out, &fake_weapon, &vision_calls, &vision_inserted,
                        &vision_full, &pawn_ticks, &melee_blocked, &closing, &turned, &capsule_hits, &aimed, &advanced, &scored, &pushes_asked, &pushes_applied, &pushes_refused, &shots_pawn, &shots_protagonist, &shots_other, &trigger_calls, &trigger_pawn,
                        &trigger_pawn_fired, &received, &refused, &dropped, &native_bullet, &native_generic,
                        &deduped, &local_radial, &local_deduped})
            c->store(0, std::memory_order_relaxed);
        for (auto& c : sent) c.store(0, std::memory_order_relaxed);
        for (auto& c : applied) c.store(0, std::memory_order_relaxed);
    }
};
Counters g_counters;

// The guest's queue of the host's PartnerHurt, and the dedupe's memory.
std::mutex g_mutex;
std::vector<net::coop::Event> g_hurts;
RadialRing g_ring;  // under g_mutex: the round clears it from the session's thread

bool RingTakeLocal(const float origin[3], uint64_t ms) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_ring.TakeLocal(origin, ms);
}
bool RingTakeHost(const float origin[3], uint64_t ms) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_ring.TakeHost(origin, ms);
}
void RingNoteLocal(const float origin[3], uint64_t ms) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_ring.NoteLocal(origin, ms);
}
void RingNoteHost(const float origin[3], uint64_t ms) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_ring.NoteHost(origin, ms);
}

// The guest's scratch for the protagonist's methods: the engine reads the
// vectors with movaps, so they live aligned in the guest's memory.
constexpr uint32_t kScratchHit = 0x00;
constexpr uint32_t kScratchDir = 0x10;
constexpr uint32_t kScratchEvent = 0x20;  // a damage event, 0x28 bytes
constexpr uint32_t kScratchPos = 0x60;    // the pawn's feet, for a trigger
uint32_t Scratch() {
    static uint32_t scratch = mem::AllocSystem(0x80, 16);
    return scratch;
}

void WriteVector(uint32_t at, const float v[3], float w) {
    const float value[4] = {v[0], v[1], v[2], w};
    std::memcpy(HostPtr(at), value, 16);
}

bool Host() { return World::Get().IsHost(); }

// The pawn's place in the table of the nameable actors, checked against the
// table: the place the pawn took (Body::Create) and still holds.
int PawnSlot(uint32_t pawn) {
    const uint32_t ai = R32(kAiManager);
    if (!ai || !pawn) return -1;
    const uint32_t slot = R32(pawn + kActorAiSlot);
    if (slot >= kAiTableSize) return -1;
    if (R32(ai + kAiTableKind + slot * kAiTableStride) != 0) return -1;
    if (R32(ai + kAiTableActor + slot * kAiTableStride) != pawn) return -1;
    return static_cast<int>(slot);
}

// The weapon a target of the AI carries is read at [[target+0x29C]]
// (sub_0019F640: the byte is the weapon's kind, 0xFF none). The pawn has no
// weapon object: for the length of the read it carries this one.
uint32_t FakeWeapon() {
    static const uint32_t weapon = [] {
        const uint32_t block = mem::AllocSystem(16, 16);
        if (block) {
            std::memset(HostPtr(block), 0, 16);
            G<uint8_t>(block) = 0xFF;
        }
        return block;
    }();
    return weapon;
}

}  // namespace

bool PawnAiEnabled() {
    static const bool on = Flag("BLACK_COOP_PAWN_AI", true);
    return on;
}

// BLACK_COOP_PAWN_AI=controller keeps the controller (A1-A2) and leaves the
// hooks of the sensor (A3-A7) out: the first gate of the build order.
bool PawnAiHooks() {
    static const bool on = [] {
        const char* value = std::getenv("BLACK_COOP_PAWN_AI");
        return PawnAiEnabled() && !(value && std::strcmp(value, "controller") == 0);
    }();
    return on;
}

bool PawnVisionEnabled() {
    static const bool on = Flag("BLACK_COOP_PAWN_VISION", true);
    return on && PawnAiHooks();
}

bool PawnTriggersEnabled() {
    static const bool on = Flag("BLACK_COOP_PAWN_TRIGGERS", true);
    return on;
}

// A soldier's shot on the host (sub_001DBD50): whom its current record
// aims at. The summary says how many of the soldiers' shots were at the pawn.
void NoteSoldierShot(uint32_t soldier) {
    const uint32_t controller = soldier ? R32(soldier + layout::coop::kActorController) : 0;
    const uint32_t ai = R32(kAiManager);
    if (!controller || !ai) return;
    const uint32_t current = R32(controller + kCtrlSensor + kSensorCurrent);
    if (current > 2) return;
    const uint32_t slot = R32(controller + kCtrlSensor + current * kRecordStride);
    const uint32_t target = slot < kAiTableSize ? R32(ai + kAiTableActor + slot * kAiTableStride) : 0;
    const uint32_t world = R32(layout::kWorld);
    const uint32_t pawn = Body::Get().Actor();
    if (target && target == pawn) {
        const uint32_t n = g_counters.shots_pawn.fetch_add(1, std::memory_order_relaxed) + 1;
        static const bool probe = [] { const char* v = std::getenv("BLACK_COOP_PAWN_PROBE"); return v && v[0] == '1'; }();
        if (probe && (n <= 8 || n % 50 == 0))
            LOGI("coop: probe what=shot_at_pawn side=host soldier=%08X from=%.2f,%.2f,%.2f pawn=%.2f,%.2f,%.2f n=%u",
                 soldier, G<float>(soldier + 0xA0), G<float>(soldier + 0xA4), G<float>(soldier + 0xA8),
                 G<float>(pawn + 0xA0), G<float>(pawn + 0xA4), G<float>(pawn + 0xA8), n);
    } else if (target && world && target == world + layout::kWorldPlayer) {
        g_counters.shots_protagonist.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_counters.shots_other.fetch_add(1, std::memory_order_relaxed);
    }
}

// A11. The pawn's body for a soldier's bullet. The protagonist is hit by the
// players' hulls (world+0x49D8, the bit 1 of the native ray, a capsule the
// size of the player); the pawn only by the eleven capsules of its hit model
// (+0xBC, sub_001CD0E0), and the soldiers' shots at it - spread like any
// shot - met the ground at its feet or the lip of a ledge (measured:
// 80 shots, 1 hit, where the protagonist took about 40 of 116). A soldier's
// bullet whose line from the soldier's chest to its impact passes through a
// player's capsule around the pawn (0.45 units, the feet to 1.9 above), in
// front of the impact, is a hit on the pawn: the pawn's own vtable+0x20, with
// the weapon's damage at that range (the catalogue's +0x14/+0x18/+0x1C, as
// sub_001D89E0 computes it), and the native impact behind it goes on.
constexpr float kPawnRadius = 0.45f;
constexpr float kPawnHeight = 1.9f;
constexpr float kShooterChest = 1.4f;
void ResolvePawnBullet(uint32_t shot, uint32_t hit) {
    const uint32_t pawn = Body::Get().AiPawn();
    if (!pawn || !shot || !hit || !Host() || R32(pawn + layout::coop::kActorState) != 0) return;
    if (R32(hit + 0x24) == pawn) return;  // the native ray met it: sub_001E74B0 has it
    const uint32_t weapon = R32(shot + 4);
    const uint32_t soldier = weapon ? R32(weapon + 0xF0) : 0;
    const uint32_t definition = R32(shot + 0x0C);
    if (!soldier || soldier == pawn || !definition || R32(soldier) != layout::coop::kActorVtable ||
        R32(soldier + layout::coop::kActorType) != 1 || R32(soldier + kActorTeam) == R32(pawn + kActorTeam))
        return;
    float from[3], to[3], feet[3];
    for (int i = 0; i < 3; ++i) {
        from[i] = G<float>(soldier + layout::coop::kActorPosition + i * 4);
        to[i] = G<float>(hit + i * 4);
        feet[i] = G<float>(pawn + layout::coop::kActorPosition + i * 4);
    }
    from[1] += kShooterChest;
    // the nearest point of the line to the pawn's axis, across
    const float d[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
    const float flat = d[0] * d[0] + d[2] * d[2];
    if (!(flat > 1.0e-4f)) return;
    const float t = ((feet[0] - from[0]) * d[0] + (feet[2] - from[2]) * d[2]) / flat;
    if (!(t > 0.0f) || t > 1.05f) return;  // behind the shooter, or past the impact
    const float point[3] = {from[0] + d[0] * t, from[1] + d[1] * t, from[2] + d[2] * t};
    const float ox = point[0] - feet[0], oz = point[2] - feet[2];
    if (ox * ox + oz * oz > kPawnRadius * kPawnRadius) return;
    if (point[1] < feet[1] || point[1] > feet[1] + kPawnHeight) return;
    const float range = t * std::sqrt(flat + d[1] * d[1]);
    const float max_range = G<float>(definition + 0x14), base_damage = G<float>(definition + 0x18),
                minimum = G<float>(definition + 0x1C);
    if (!(max_range > 0.0f) || !(base_damage > 0.0f) || !(minimum >= 0.0f) || minimum > 1.0f || range > max_range)
        return;
    const float damage = base_damage * (minimum + (1.0f - minimum) * std::max(0.0f, 1.0f - range / max_range));
    float dir[3];
    DirectionFrom(from, to, dir);
    const uint32_t scratch = Scratch();
    WriteVector(scratch + kScratchHit, point, 1.0f);
    WriteVector(scratch + kScratchDir, dir, 0.0f);
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    ctx.ecx = pawn;
    CallGuest(ctx, R32(R32(pawn) + 0x20), {scratch + kScratchHit, scratch + kScratchDir, Bits(damage), 1, 0, soldier, 0});
    ctx = saved;
    g_counters.capsule_hits.fetch_add(1, std::memory_order_relaxed);
}

void NotePawnTick() { g_counters.pawn_ticks.fetch_add(1, std::memory_order_relaxed); }
void NotePawnMelee() { g_counters.melee_blocked.fetch_add(1, std::memory_order_relaxed); }

// The host: the event goes into the session's queue; the session's Flush
// sends it, reliable, in the order of the events.
void SendHurt(const Hurt& hurt) {
    if (pvp::Enabled()) return;
    if (!Host()) return;
    if (!std::isfinite(hurt.damage) || hurt.damage <= 0.0f) return;
    // Outside a round there is nobody to hurt (the screen of the failure).
    if (Adapter::Get().Session().GetPhase() != net::coop::Phase::InMission) return;
    Hurt h = hurt;
    h.frame = R32(layout::coop::kFrameCount);
    net::coop::Event event;
    PackHurt(h, &event.state);
    World::Get().PublishWorldEvent(event);
    const uint32_t n = g_counters.sent[static_cast<int>(h.kind)].fetch_add(1, std::memory_order_relaxed) + 1;
    LOGI("coop: partner_hurt side=host kind=%s damage=%.1f radius=%.2f type=%u at=%.2f,%.2f,%.2f shooter=%08X/%08X/%u "
         "n=%u",
         HurtKindName(h.kind), h.damage, h.radius, h.type, h.pos[0], h.pos[1], h.pos[2], h.shooter_a, h.shooter_b,
         h.shooter_generation, n);
}

// The test of B (BLACK_COOP_TEST_PAWN_HURT=bullet|generic|radial[:damage[:frame]]):
// from that frame on (900 by default), every two seconds, the host hurts the
// pawn through the routine of the kind - the pawn's own vtable+0x20 with
// the nearest soldier as the shooter, its vtable+0x2C, or a radial record
// at +0x1E0 that the delivery of the radial picks up - so the event, the
// guest's protagonist's methods and the death of the co-op can be measured
// without waiting for the AI to land a shot.
void TestPawnHurt(uint32_t pawn) {
    struct Test {
        int kind = 0;  // 1 bullet, 2 radial, 3 generic
        float damage = 150.0f;
        uint32_t frame = 900;
    };
    static const Test test = [] {
        Test t;
        const char* v = dev::Env("BLACK_COOP_TEST_PAWN_HURT");
        if (!v || !v[0]) return t;
        char kind[16] = {};
        float damage = 0.0f;
        unsigned frame = 0;
        const int n = std::sscanf(v, "%15[a-z]:%f:%u", kind, &damage, &frame);
        t.kind = std::strcmp(kind, "bullet") == 0 ? 1 : std::strcmp(kind, "radial") == 0 ? 2
               : std::strcmp(kind, "generic") == 0 ? 3 : 0;
        if (n >= 2 && damage > 0.0f) t.damage = damage;
        if (n >= 3) t.frame = frame;
        return t;
    }();
    if (!test.kind || !pawn || !Host()) return;
    static uint32_t last = 0;
    const uint32_t frame = R32(layout::coop::kFrameCount);
    if (frame < test.frame || (last && frame - last < 60 && frame >= last)) return;
    last = frame;
    const uint32_t scratch = Scratch();
    float feet[3];
    for (int i = 0; i < 3; ++i) feet[i] = G<float>(pawn + layout::coop::kActorPosition + i * 4);
    const float chest[3] = {feet[0], feet[1] + 1.3f, feet[2]};
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    if (test.kind == 2) {
        // The record the engine's sub_001C8260 fills, two units to the side.
        const uint32_t record = pawn + 0x1E0;
        const float origin[3] = {feet[0] + 2.0f, feet[1], feet[2]};
        WriteVector(record, origin, 1.0f);
        G<float>(record + 0x10) = test.damage;
        G<float>(record + 0x14) = 6.0f;
        W32(record + 0x18, 2);
        W32(record + 0x1C, 0);
        G<uint8_t>(record + 0x20) = 1;
        G<uint8_t>(record + 0x21) = 1;
        LOGI("coop: test what=pawn_radial frame=%u damage=%.1f", frame, test.damage);
    } else {
        uint32_t shooter = 0;
        float best = 1.0e9f;
        const uint32_t manager = R32(layout::coop::kActorManager);
        const uint32_t list = manager ? R32(manager + layout::coop::kActorList) : 0;
        for (uint32_t i = 0; i < 64 && list; ++i) {
            const uint32_t a = R32(list + i * 4);
            if (!a || a == pawn || R32(a) != layout::coop::kActorVtable || R32(a + layout::coop::kActorState) ||
                R32(a + layout::coop::kActorType) != 1 || !R32(a + layout::coop::kActorController) ||
                R32(a + kActorTeam) == R32(pawn + kActorTeam))
                continue;
            float d2 = 0.0f;
            for (int k = 0; k < 3; ++k) {
                const float d = G<float>(a + layout::coop::kActorPosition + k * 4) - feet[k];
                d2 += d * d;
            }
            if (d2 < best) {
                best = d2;
                shooter = a;
            }
        }
        float from[3];
        for (int i = 0; i < 3; ++i) from[i] = shooter ? G<float>(shooter + layout::coop::kActorPosition + i * 4) : feet[i];
        float dir[3];
        DirectionFrom(from, chest, dir);
        WriteVector(scratch + kScratchHit, chest, 1.0f);
        WriteVector(scratch + kScratchDir, dir, 0.0f);
        const uint32_t vtable = R32(pawn);
        ctx.ecx = pawn;
        if (test.kind == 1 && shooter) {
            CallGuest(ctx, R32(vtable + 0x20),
                      {scratch + kScratchHit, scratch + kScratchDir, Bits(test.damage), 1, 0, shooter, 0});
        } else if (test.kind == 3) {
            const uint32_t event = scratch + kScratchEvent;
            std::memset(HostPtr(event), 0, layout::coop::kDamageEventSize);
            WriteVector(event, from, 1.0f);
            G<float>(event + layout::coop::kDamageEventDamage) = test.damage;
            W32(event + layout::coop::kDamageEventType, 1);
            CallGuest(ctx, R32(vtable + 0x2C), {pawn + layout::coop::kActorPosition, scratch + kScratchDir,
                                                Bits(test.damage), event, 0, 1, 0});
        }
    }
    ctx = saved;
}

void QueueHurt(const net::coop::Event& event) {
    g_counters.received.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_hurts.size() < 64) g_hurts.push_back(event);
}

namespace {

// The guest: one of the host's PartnerHurt on the local protagonist.
void ApplyHurt(const Hurt& h) {
    const uint32_t world = R32(layout::kWorld);
    const uint32_t scratch = Scratch();
    if (!world || !scratch) return;
    const uint32_t player = world + layout::kWorldPlayer;
    const char* kind = HurtKindName(h.kind);
    if (R32(player + layout::coop::kActorState) != 0) {
        g_counters.dropped.fetch_add(1, std::memory_order_relaxed);
        LOGI("coop: hurt side=guest kind=%s result=dead", kind);
        return;
    }
    const uint64_t now = NowMs();
    if (h.kind == HurtKind::kRadial) {
        if (Radial() == RadialMode::kLocal || (Radial() == RadialMode::kDedupe && RingTakeLocal(h.pos, now))) {
            g_counters.deduped.fetch_add(1, std::memory_order_relaxed);
            LOGI("coop: hurt side=guest kind=radial result=dedup mode=%s at=%.2f,%.2f,%.2f", RadialModeName(Radial()),
                 h.pos[0], h.pos[1], h.pos[2]);
            return;
        }
        if (Radial() == RadialMode::kDedupe) RingNoteHost(h.pos, now);
    }
    const float before = G<float>(player + layout::coop::kActorHealth);
    const float feet[3] = {G<float>(player + layout::coop::kActorPosition),
                           G<float>(player + layout::coop::kActorPosition + 4),
                           G<float>(player + layout::coop::kActorPosition + 8)};
    const char* native = "ed2b0";
    // A bullet goes through the protagonist's own bullet method when the
    // guest has the shooter with a controller that may hurt (the method
    // gives no damage otherwise, 0x1ED9E9-0x1ED9FC); otherwise through the
    // generic method, scaled back, from the shooter's place so the arrow of
    // the HUD points at it.
    uint32_t shooter = 0;
    if (h.kind == HurtKind::kBullet && (h.shooter_a || h.shooter_b)) {
        const uint32_t s = World::Get().FindActor(h.shooter_a, h.shooter_b);
        if (s && R32(s + layout::coop::kActorGeneration) == h.shooter_generation) {
            const uint32_t controller = R32(s + layout::coop::kActorController);
            if (controller && G<uint8_t>(controller + kCtrlHostile)) shooter = s;
        }
    }
    if (shooter) {
        native = "ed990";
        WriteVector(scratch + kScratchHit, h.pos, 1.0f);
        WriteVector(scratch + kScratchDir, h.dir, 0.0f);
        World::Get().CallProtagonist(kProtagonistBullet, {scratch + kScratchHit, scratch + kScratchDir, Bits(h.damage),
                                                          h.part, h.weapon, shooter, h.flags});
        g_counters.native_bullet.fetch_add(1, std::memory_order_relaxed);
    } else {
        float origin[3];
        float damage = h.damage;
        float radius = h.radius;
        uint32_t type = h.type;
        uint32_t flags = h.flags;
        if (h.kind == HurtKind::kBullet) {
            for (int i = 0; i < 3; ++i) origin[i] = (h.shooter_a || h.shooter_b) ? h.shooter_pos[i] : h.pos[i] - h.dir[i];
            damage = h.damage / kGenericScale;
            radius = 0.0f;
            type = 1;
        } else {
            for (int i = 0; i < 3; ++i) origin[i] = h.pos[i];
        }
        float dir[3];
        DirectionFrom(origin, feet, dir);
        const uint32_t event = scratch + kScratchEvent;
        std::memset(HostPtr(event), 0, layout::coop::kDamageEventSize);
        WriteVector(event, origin, 1.0f);
        G<float>(event + layout::coop::kDamageEventDamage) = damage;
        G<float>(event + layout::coop::kDamageEventRadius) = radius;
        W32(event + layout::coop::kDamageEventType, type);
        W32(event + layout::coop::kDamageEventFlag, flags);
        WriteVector(scratch + kScratchDir, dir, 0.0f);
        World::Get().CallProtagonist(kProtagonistGeneric, {player + layout::coop::kActorPosition, scratch + kScratchDir,
                                                           Bits(damage), event, Bits(radius), type, flags});
        g_counters.native_generic.fetch_add(1, std::memory_order_relaxed);
    }
    const uint32_t n = g_counters.applied[static_cast<int>(h.kind)].fetch_add(1, std::memory_order_relaxed) + 1;
    LOGI("coop: hurt side=guest kind=%s native=%s damage=%.1f before=%.1f after=%.1f state=%u n=%u", kind, native,
         h.damage, before, G<float>(player + layout::coop::kActorHealth), R32(player + layout::coop::kActorState), n);
}

}  // namespace

void GuestFrame() {
    if (!World::Get().IsGuest()) return;
    std::vector<net::coop::Event> hurts;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        hurts.swap(g_hurts);
    }
    if (hurts.empty()) return;
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    for (const auto& event : hurts) {
        Hurt h;
        if (!UnpackHurt(event.state, &h)) {
            g_counters.refused.fetch_add(1, std::memory_order_relaxed);
            LOGI("coop: hurt side=guest result=refused kind=%u", event.state.damage_type);
            continue;
        }
        ApplyHurt(h);
        ctx = saved;
    }
    ctx = saved;
}

// ---------------------------------------------------------------------------
// E1. The guest pushes a dynamic object (a table): the request, and the host's
// push with the engine's impulse.
// ---------------------------------------------------------------------------
namespace {

struct GuestPushState {
    uint64_t last_ms = 0;    // the last request
    float written[3] = {0.0f, 0.0f, 0.0f};  // where the guest put it last frame (the host's pose)
    bool have = false;
};
std::unordered_map<uint16_t, GuestPushState> g_guest_pushes;  // the engine's thread
std::vector<net::coop::Event> g_host_pushes;                  // under g_mutex
constexpr uint32_t kPushImpulse = 0x000DCF80;  // EAX the body, ECX the direction, [esp+4] the point, XMM0 how hard
constexpr uint32_t kObjectLetGo = 0x001DDF50;  // ESI the object: it goes to the physics
constexpr uint32_t kObjectBody = 0xB4;

}  // namespace

void GuestPush(uint16_t netid, uint32_t object, const float host[3], const float now[3]) {
    if (!World::Get().IsGuest() || !netid || !object) return;
    const uint32_t world = R32(layout::kWorld);
    if (!world) return;
    GuestPushState& state = g_guest_pushes[netid];
    // What the guest's physics did to it in the frame: from where the guest
    // put it (the host's pose) to where it is now. The pose of the host goes
    // in again right after, so a push the host does not take ends at once.
    float from[3];
    for (int i = 0; i < 3; ++i) from[i] = state.have ? state.written[i] : now[i];
    for (int i = 0; i < 3; ++i) state.written[i] = host[i];
    state.have = true;
    if (!R32(object + kObjectBody)) return;
    float player[3];
    for (int i = 0; i < 3; ++i) player[i] = G<float>(world + layout::kWorldPlayer + layout::coop::kActorPosition + i * 4);
    Push push;
    if (!PushOf(from, now, player, &push)) return;
    const uint64_t ms = NowMs();
    if (state.last_ms && ms - state.last_ms < kPushEveryMs) return;
    net::coop::Event event;
    auto& s = event.state;
    s.event_type = static_cast<uint8_t>(net::coop::EventType::PushIntent);
    s.generation = netid;
    s.extra = object;
    s.native_a = R32(object + 8);
    s.native_b = R32(object + 0xC);
    for (int i = 0; i < 3; ++i) {
        s.pos[i] = now[i];
        s.dir[i] = push.dir[i];
    }
    s.value = push.strength;
    if (!Adapter::Get().Session().SubmitCommand(event)) return;
    state.last_ms = ms;
    const uint32_t n = g_counters.pushes_asked.fetch_add(1, std::memory_order_relaxed) + 1;
    LOGI("coop: push side=guest id=%u object=%08X dir=%.2f,%.2f strength=%.1f n=%u", netid, object, push.dir[0],
         push.dir[2], push.strength, n);
}

void QueuePush(const net::coop::Event& event) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_host_pushes.size() < 64) g_host_pushes.push_back(event);
}

void HostFrame() {
    if (!Host()) return;
    // The objects that shatter on impact (vtable+0x20 = sub_001E8D80), once
    // (BLACK_COOP_PROBE_SHATTER=1): the map of the glass of a test of E2.
    static const bool shatter_probe = [] { const char* v = std::getenv("BLACK_COOP_PROBE_SHATTER"); return v && v[0] == '1'; }();
    static bool listed = false;
    if (shatter_probe && !listed && R32(layout::coop::kFrameCount) > 400) {
        listed = true;
        const uint32_t world = R32(layout::kWorld);
        uint32_t count = 0;
        for (uint32_t o = world ? R32(world + 0x5CB4) : 0; o && count < 4096; o = R32(o + 0xB0), ++count) {
            if (!mem::IsCommitted(o)) break;
            const uint32_t vtable = R32(o);
            if (!vtable || R32(vtable + 0x2C) != 0x001E8D80) continue;
            LOGI("coop: probe what=shatter object=%08X vtable=%08X key=%08X/%08X type=%u life=%.2f stage=%d body=%08X "
                 "pos=%.2f,%.2f,%.2f",
                 o, vtable, R32(o + 8), R32(o + 0xC), R32(o + 0xC4), G<float>(o + 0x1A0), int32_t(R32(o + 0x1A4)),
                 R32(o + 0xB4), G<float>(o + 0xA0), G<float>(o + 0xA4), G<float>(o + 0xA8));
        }
    }
    std::vector<net::coop::Event> pushes;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        pushes.swap(g_host_pushes);
    }
    if (pushes.empty()) return;
    net::PlayerSample guest;
    const bool have_guest = net::NetworkManager::Get().GetPlayerState(1, &guest);
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    for (const auto& event : pushes) {
        const auto& s = event.state;
        auto refuse = [&](const char* why) {
            g_counters.pushes_refused.fetch_add(1, std::memory_order_relaxed);
            LOGI("coop: push side=host result=refused reason=%s netid=%u", why, s.generation);
        };
        const auto* entry = registry::Find(static_cast<uint16_t>(s.generation));
        const uint32_t object = entry && entry->kind == registry::Kind::kObject ? entry->address : 0;
        if (!object || R32(object + 8) != s.native_a || R32(object + 0xC) != s.native_b) {
            refuse("object");
            continue;
        }
        if (!std::isfinite(s.value) || s.value <= 0.0f || s.value > kPushMax || !FiniteVector(s.dir, 2.0f)) {
            refuse("invalid");
            continue;
        }
        float point[3];
        for (int i = 0; i < 3; ++i) point[i] = G<float>(object + layout::coop::kActorPosition + i * 4);
        float near2 = 1.0e9f;
        if (have_guest) {
            near2 = 0.0f;
            for (int i = 0; i < 3; ++i) near2 += (guest.state.pos[i] - point[i]) * (guest.state.pos[i] - point[i]);
        }
        if (near2 > (kPushReach + 1.0f) * (kPushReach + 1.0f)) {
            refuse("far");
            continue;
        }
        // An object with no body of physics goes to the physics first, the
        // way the impact of a shot lets it go (sub_001E8F20).
        if (!R32(object + kObjectBody)) {
            ctx.esi = object;
            CallGuest(ctx, kObjectLetGo, {});
            ctx = saved;
        }
        const uint32_t body = R32(object + kObjectBody);
        if (!body) {
            refuse("no_body");
            continue;
        }
        const uint32_t scratch = Scratch();
        WriteVector(scratch + kScratchDir, s.dir, 0.0f);
        WriteVector(scratch + kScratchHit, point, 1.0f);
        ctx.eax = body;
        ctx.ecx = scratch + kScratchDir;
        ctx.xmm[0].f[0] = s.value;
        CallGuest(ctx, kPushImpulse, {scratch + kScratchHit});
        ctx = saved;
        const uint32_t n = g_counters.pushes_applied.fetch_add(1, std::memory_order_relaxed) + 1;
        LOGI("coop: push side=host result=applied netid=%u object=%08X strength=%.1f at=%.2f,%.2f,%.2f guest_saw=%.2f,%.2f,%.2f "
             "n=%u",
             s.generation, object, s.value, point[0], point[1], point[2], s.pos[0], s.pos[1], s.pos[2], n);
    }
    ctx = saved;
}

void ResetRound() {
    g_counters.Reset();
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_hurts.clear();
        g_ring.Clear();
    }
}

void LogSummary() {
    auto n = [](const std::atomic<uint32_t>& c) { return c.load(std::memory_order_relaxed); };
    const Counters& c = g_counters;
    if (Host()) {
        LOGI("coop: stage3 side=host pawn_ai=%u vision=%u triggers=%u offered=%u accepted=%u filter_in=%u "
             "filter_out=%u fake_weapon=%u vision_calls=%u vision_inserted=%u vision_full=%u pawn_ticks=%u "
             "melee_blocked=%u closing=%u turned=%u capsule_hits=%u aimed=%u advanced=%u scored=%u shots_pawn=%u shots_protagonist=%u shots_other=%u hurt_sent=%u bullet=%u radial=%u generic=%u trigger_calls=%u trigger_pawn=%u "
             "trigger_pawn_fired=%u pushes_applied=%u pushes_refused=%u",
             PawnAiEnabled() ? 1 : 0, PawnVisionEnabled() ? 1 : 0, PawnTriggersEnabled() ? 1 : 0, n(c.offered),
             n(c.accepted), n(c.filter_in), n(c.filter_out), n(c.fake_weapon), n(c.vision_calls),
             n(c.vision_inserted), n(c.vision_full), n(c.pawn_ticks), n(c.melee_blocked), n(c.closing), n(c.turned), n(c.capsule_hits), n(c.aimed), n(c.advanced), n(c.scored), n(c.shots_pawn),
             n(c.shots_protagonist), n(c.shots_other),
             n(c.sent[1]) + n(c.sent[2]) + n(c.sent[3]), n(c.sent[1]), n(c.sent[2]), n(c.sent[3]), n(c.trigger_calls),
             n(c.trigger_pawn), n(c.trigger_pawn_fired), n(c.pushes_applied), n(c.pushes_refused));
    } else {
        LOGI("coop: stage3 side=guest radial_mode=%s hurt_received=%u hurt_applied=%u bullet=%u radial=%u generic=%u "
             "native_ed990=%u native_ed2b0=%u deduped=%u local_radial=%u local_deduped=%u refused=%u dead=%u pushes_asked=%u",
             RadialModeName(Radial()), n(c.received), n(c.applied[1]) + n(c.applied[2]) + n(c.applied[3]),
             n(c.applied[1]), n(c.applied[2]), n(c.applied[3]), n(c.native_bullet), n(c.native_generic), n(c.deduped),
             n(c.local_radial), n(c.local_deduped), n(c.refused), n(c.dropped), n(c.pushes_asked));
    }
}

}  // namespace combat
}  // namespace coop
}  // namespace game

using game::coop::Body;
using game::coop::World;
namespace combat = game::coop::combat;

// ---------------------------------------------------------------------------
// A. The perception and the aim of the pawn (host only).
// ---------------------------------------------------------------------------

// A3. The team's target, sub_001AB6B0 (EDI = the sensor, plain `ret`): the
// team's record holds one player, the host's protagonist, so the pawn is
// offered here after it - through the engine's own offer, with the same
// team test, sensor volume and scoring - when the soldier wants a team
// target (ctrl+0x1EF0), the pawn is alive, of another team, and no record of
// the sensor holds it yet (the mask at +0x124).
X86_EXTERN_FUNC(__imp__sub_001AB6B0);
X86_FUNC(sub_001AB6B0) {
    const uint32_t sensor = ctx.edi;
    __imp__sub_001AB6B0(ctx, base);
    const uint32_t pawn = combat::PawnAiHooks() ? Body::Get().AiPawn() : 0;
    if (!pawn || !World::Get().IsHost() || !sensor) return;
    const uint32_t controller = R32(sensor + combat::kSensorController);
    if (!controller || !R32(controller + combat::kCtrlTeamTarget)) return;
    const uint32_t soldier = R32(controller + combat::kCtrlActor);
    if (!soldier || R32(soldier + combat::kActorTeam) == R32(pawn + combat::kActorTeam)) return;
    if (R32(pawn + layout::coop::kActorState) != 0) return;
    const int slot = combat::PawnSlot(pawn);
    if (slot < 0 || (R32(sensor + combat::kSensorMask) & (1u << slot))) return;
    const X86Context saved = ctx;
    CallGuest(ctx, combat::kOfferTarget, {sensor, static_cast<uint32_t>(slot), 0});
    ctx = saved;
    combat::g_counters.offered.fetch_add(1, std::memory_order_relaxed);
}

// A4. The filter of an offered actor, sub_001A7BD0 (ECX = the sensor,
// [esp+4] the actor, [esp+8] a flag, `ret 8`). The native one takes only the
// type 2 (the protagonist) in the mode 1 and finds the place of the actor by
// a walk of the table: the pawn is a type 1 and a player, so a sensor in the
// mode 1 takes it and one in the mode 2 (no players) does not.
X86_EXTERN_FUNC(__imp__sub_001A7BD0);
X86_FUNC(sub_001A7BD0) {
    const uint32_t pawn = combat::PawnAiHooks() ? Body::Get().AiPawn() : 0;
    if (!pawn || R32(ctx.esp + 4) != pawn || !World::Get().IsHost()) {
        __imp__sub_001A7BD0(ctx, base);
        return;
    }
    const uint32_t sensor = ctx.ecx;
    const uint32_t flag = R32(ctx.esp + 8);
    const int slot = combat::PawnSlot(pawn);
    uint32_t result = 0xFFFFFFFFu;
    if (R32(pawn + layout::coop::kActorState) == 0 && R32(sensor + combat::kSensorMode) != 2 && slot >= 0) {
        const X86Context saved = ctx;
        result = CallGuest(ctx, combat::kOfferTarget, {sensor, static_cast<uint32_t>(slot), flag});
        ctx = saved;
        combat::g_counters.filter_in.fetch_add(1, std::memory_order_relaxed);
    } else {
        combat::g_counters.filter_out.fetch_add(1, std::memory_order_relaxed);
    }
    ctx.eax = result;
    ctx.esp += 12;  // the return and the two arguments: `ret 8`
}

// A5. The offer, sub_001A7930 (stdcall: [esp+4] the sensor, [esp+8] the
// place, [esp+0xC] a flag; `ret 0xC`; EAX the record or -1). The native one
// marks a record "a player" (+7) only for the type 2 (0x1A7B12-0x1A7B1F);
// the AI treats a record with it as engaged (sub_00186670), so the pawn's
// record is marked too.
X86_EXTERN_FUNC(__imp__sub_001A7930);
X86_FUNC(sub_001A7930) {
    const uint32_t sensor = R32(ctx.esp + 4);
    const uint32_t slot = R32(ctx.esp + 8);
    __imp__sub_001A7930(ctx, base);
    const int32_t record = static_cast<int32_t>(ctx.eax);
    if (record < 0 || record > 2) return;
    const uint32_t pawn = combat::PawnAiHooks() ? Body::Get().AiPawn() : 0;
    if (!pawn || !World::Get().IsHost() || combat::PawnSlot(pawn) != static_cast<int>(slot)) return;
    static const bool flag = [] { const char* v = std::getenv("BLACK_COOP_PAWN_PLAYER_FLAG"); return !(v && v[0] == '0'); }();
    if (!flag) return;
    G<uint8_t>(sensor + static_cast<uint32_t>(record) * combat::kRecordStride + combat::kRecordPlayer) = 1;
    combat::g_counters.accepted.fetch_add(1, std::memory_order_relaxed);
}

// A6. The weapon of a new target, sub_0019F640 (ECX = the sensor, plain
// `ret`): it reads the kind of the target's weapon at [[target+0x29C]]
// with no null test, and the pawn has none. For the length of the read the
// pawn carries a weapon of no kind (0xFF).
X86_EXTERN_FUNC(__imp__sub_0019F640);
X86_FUNC(sub_0019F640) {
    const uint32_t pawn = combat::PawnAiHooks() ? Body::Get().AiPawn() : 0;
    const uint32_t sensor = ctx.ecx;
    if (pawn && sensor && World::Get().IsHost()) {
        const uint32_t current = R32(sensor + combat::kSensorCurrent);
        const uint32_t ai = R32(combat::kAiManager);
        const uint32_t slot = current < 3 ? R32(sensor + current * combat::kRecordStride) : 0xFFFFFFFFu;
        const uint32_t fake = combat::FakeWeapon();
        if (ai && fake && slot < combat::kAiTableSize &&
            R32(ai + combat::kAiTableActor + slot * combat::kAiTableStride) == pawn &&
            !R32(pawn + combat::kActorWeapon)) {
            W32(pawn + combat::kActorWeapon, fake);
            __imp__sub_0019F640(ctx, base);
            W32(pawn + combat::kActorWeapon, 0);
            combat::g_counters.fake_weapon.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    __imp__sub_0019F640(ctx, base);
}

// A7. The sight of the squad, sub_001AD440 ([esp+4] the record at ctrl+0x700,
// `ret 4`; called by sub_001AD6E0 for the soldiers of the team 1): the four
// actors at ai+0x22974..0x22980 are tested in range or with a ray, and the
// one seen sets the bit of its place in ctrl+0x72C and may become the
// attention (rec+4). The pawn is written in a free entry for the length of
// the call; with the four full it is not, and that is counted.
X86_EXTERN_FUNC(__imp__sub_001AD440);
X86_FUNC(black_sub_001AD440) {
    combat::g_counters.vision_calls.fetch_add(1, std::memory_order_relaxed);
    const uint32_t ai = R32(combat::kAiManager);
    const uint32_t pawn = combat::PawnAiHooks() ? Body::Get().AiPawn() : 0;
    // What the squad is, now and then (BLACK_COOP_PAWN_PROBE=1).
    static const bool probe = [] { const char* v = std::getenv("BLACK_COOP_PAWN_PROBE"); return v && v[0] == '1'; }();
    if (probe && ai) {
        static uint32_t last = 0;
        const uint32_t frame = R32(layout::coop::kFrameCount);
        if (frame - last >= 150) {
            last = frame;
            const uint32_t world = R32(layout::kWorld);
            const uint32_t protagonist = world ? world + layout::kWorldPlayer : 0;
            char entries[256] = {};
            int at = 0;
            for (uint32_t k = 0; k < combat::kAiSquadCount; ++k) {
                const uint32_t e = R32(ai + combat::kAiSquad + k * 4);
                at += std::snprintf(entries + at, sizeof(entries) - at, "%s%s@%.0f/%.0f/%.0f", k ? "," : "",
                                    !e ? "0" : e == protagonist ? "protagonist" : e == pawn ? "pawn" : "actor",
                                    e ? G<float>(e + 0xA0) : 0.0f, e ? G<float>(e + 0xA4) : 0.0f,
                                    e ? G<float>(e + 0xA8) : 0.0f);
            }
            const uint32_t pc = protagonist ? R32(protagonist + layout::coop::kActorController) : 0;
            LOGI("coop: probe what=squad side=host entries=%s calls=%u frame=%u protagonist_ctrl=%08X mode=%u alert=%u",
                 entries, combat::g_counters.vision_calls.load(std::memory_order_relaxed), frame, pc,
                 pc ? R32(pc + 0x90) : 0, pc ? R32(pc + 0x764) : 0);
            // The hit model of the pawn and of a soldier (+0xBC: eleven parts
            // of 0x60 at [[+0xBC]+0x40]+0x30, the place of a part at +0x30),
            // and the group of the collider record ([+0xB4]+0x34, +0x18).
            auto hit_model = [&](uint32_t a, const char* who) {
                if (!a) return;
                const uint32_t record = R32(a + 0xB4);
                const uint32_t shape = record ? R32(record + 0x34) : 0;
                const uint32_t model = R32(a + 0xBC);
                const uint32_t inner = model ? R32(model + 0x40) : 0;
                const uint32_t parts = inner ? R32(inner + 0x30) : 0;
                char text[200] = {};
                int at2 = 0;
                for (uint32_t k = 0; k < 3 && parts; ++k)
                    at2 += std::snprintf(text + at2, sizeof(text) - at2, " p%u=%.2f,%.2f,%.2f", k,
                                         G<float>(parts + k * 0x60 + 0x30), G<float>(parts + k * 0x60 + 0x34),
                                         G<float>(parts + k * 0x60 + 0x38));
                LOGI("coop: probe what=hit_model who=%s actor=%08X feet=%.2f,%.2f,%.2f group=%u shape_model=%08X "
                     "b8=%08X bc=%08X%s",
                     who, a, G<float>(a + 0xA0), G<float>(a + 0xA4), G<float>(a + 0xA8), shape ? R32(shape + 0x18) : 0,
                     shape ? R32(R32(shape + 0xC)) : 0, R32(a + 0xB8), model, text);
            };
            hit_model(pawn, "pawn");
            {
                const uint32_t manager = R32(layout::coop::kActorManager);
                const uint32_t list = manager ? R32(manager + layout::coop::kActorList) : 0;
                for (uint32_t i = 0; i < 64 && list; ++i) {
                    const uint32_t a = R32(list + i * 4);
                    if (a && a != pawn && R32(a) == layout::coop::kActorVtable && !R32(a + layout::coop::kActorState) &&
                        R32(a + layout::coop::kActorType) == 1 && R32(a + layout::coop::kActorController)) {
                        hit_model(a, "soldier");
                        break;
                    }
                }
            }
            // The soldiers whose current record is the pawn: how far, and
            // whether the pawn's bit of sight (ctrl+0x72C) is on.
            const uint32_t manager = R32(layout::coop::kActorManager);
            const uint32_t list = manager ? R32(manager + layout::coop::kActorList) : 0;
            const int slot = combat::PawnSlot(pawn);
            for (uint32_t i = 0; i < 64 && list && pawn && slot >= 0; ++i) {
                const uint32_t a = R32(list + i * 4);
                if (!a || a == pawn || R32(a) != layout::coop::kActorVtable || R32(a + layout::coop::kActorState)) continue;
                const uint32_t c = R32(a + layout::coop::kActorController);
                if (!c) continue;
                const uint32_t current = R32(c + combat::kCtrlSensor + combat::kSensorCurrent);
                int held = -1;
                for (uint32_t r = 0; r < 3; ++r)
                    if (R32(c + combat::kCtrlSensor + r * combat::kRecordStride) == uint32_t(slot)) held = int(r);
                if (held < 0) continue;
                float d2 = 0.0f;
                for (int k = 0; k < 3; ++k) {
                    const float d = G<float>(a + 0xA0 + k * 4) - G<float>(pawn + 0xA0 + k * 4);
                    d2 += d * d;
                }
                const uint32_t rec = c + combat::kCtrlSensor + uint32_t(held) * combat::kRecordStride;
                LOGI("coop: probe what=aims_at_pawn side=host soldier=%08X record=%d current=%u score=%.1f distance=%.1f "
                     "seen=%u rec4=%u rec5=%u rec6=%u rec7=%u state=%u weapon=%08X engage=%u range=%.1f",
                     a, held, current, G<float>(rec + 0x0C), std::sqrt(d2), (R32(c + 0x72C) >> slot) & 1,
                     G<uint8_t>(rec + 4), G<uint8_t>(rec + 5),
                     G<uint8_t>(rec + 6), G<uint8_t>(rec + 7), R32(c + 0xCA8), R32(a + 0x29C), G<uint8_t>(c + 0x2A0),
                     G<float>(0x002F5A28));
            }
        }
    }
    if (!pawn || !ai || !World::Get().IsHost() || !combat::PawnVisionEnabled() ||
        R32(pawn + layout::coop::kActorState) != 0) {
        __imp__sub_001AD440(ctx, base);
        return;
    }
    int free = -1;
    for (uint32_t k = 0; k < combat::kAiSquadCount; ++k) {
        const uint32_t e = R32(ai + combat::kAiSquad + k * 4);
        if (e == pawn) {
            free = -2;
            break;
        }
        if (!e && free < 0) free = static_cast<int>(k);
    }
    if (free == -1) combat::g_counters.vision_full.fetch_add(1, std::memory_order_relaxed);
    if (free < 0) {
        __imp__sub_001AD440(ctx, base);
        return;
    }
    const uint32_t entry = ai + combat::kAiSquad + static_cast<uint32_t>(free) * 4;
    W32(entry, pawn);
    __imp__sub_001AD440(ctx, base);
    if (R32(entry) == pawn) W32(entry, 0);
    combat::g_counters.vision_inserted.fetch_add(1, std::memory_order_relaxed);
}

// A8. The closing in, sub_00195A70 (EBX = a block whose +0x140 is the
// soldier's controller; AL, plain `ret`). The native test reads world+0xD0 -
// the protagonist's feet, directly - and says 0 when the soldier is close
// enough to its player to fight it; sub_001E5DE0 then keeps ctrl+0xC88
// fresh, and that is what lets the soldier's movement behaviour (+0x50,
// sub_00181130) send the message that turns it to combat (sub_0019E920,
// message 9). The test never sees the pawn, and a soldier whose target was
// the pawn - its current record - never turned to combat: 0 of its shots
// were at the pawn, against 174 at the protagonist in the same place
// (2026-10-26). So when the current target is the pawn, within the
// engagement range of sub_001AA7A0 (15 units), the answer is the native
// "close" one; the combat behaviour still asks for the sight before it
// fires (sub_001AA7A0, rec+6).
constexpr float kEngageRange = 15.0f;
X86_EXTERN_FUNC(__imp__sub_00195A70);
X86_FUNC(sub_00195A70) {
    const uint32_t pawn = combat::PawnAiHooks() ? Body::Get().AiPawn() : 0;
    const uint32_t controller = ctx.ebx ? R32(ctx.ebx + 0x140) : 0;
    const uint32_t ai = R32(combat::kAiManager);
    if (pawn && controller && ai && World::Get().IsHost() && R32(pawn + layout::coop::kActorState) == 0) {
        const uint32_t current = R32(controller + combat::kCtrlSensor + combat::kSensorCurrent);
        const uint32_t slot =
            current < 3 ? R32(controller + combat::kCtrlSensor + current * combat::kRecordStride) : 0xFFFFFFFFu;
        const uint32_t soldier = R32(controller + combat::kCtrlActor);
        if (soldier && slot < combat::kAiTableSize &&
            R32(ai + combat::kAiTableActor + slot * combat::kAiTableStride) == pawn) {
            float d2 = 0.0f;
            for (int i = 0; i < 3; ++i) {
                const float d = G<float>(soldier + layout::coop::kActorPosition + i * 4) -
                                G<float>(pawn + layout::coop::kActorPosition + i * 4);
                d2 += d * d;
            }
            if (d2 <= kEngageRange * kEngageRange) {
                combat::g_counters.closing.fetch_add(1, std::memory_order_relaxed);
                ctx.eax &= 0xFFFFFF00u;
                ctx.esp += 4;
                return;
            }
        }
    }
    __imp__sub_00195A70(ctx, base);
}

// A9. The sight rays of the AI, sub_001D6DD0 (thiscall; the start, the end,
// the world, a mask - 0x221 for the sight of sub_001AD440 - the actor the
// ray leaves out, a flag). The pawn is an actor with a collider, so that
// soldiers' bullets meet it (sub_001CDDE0 lets a soldier's ray hit it); a
// sight ray towards the pawn met the pawn itself and said "blocked", and
// the bit of sight (ctrl+0x72C) for the pawn was almost never on. Inside
// this routine the pawn's collider is not a wall (Body's sub_001CDDE0).
namespace {
thread_local int g_sight_depth = 0;
}
bool game::coop::combat::SightRay() { return g_sight_depth > 0; }

X86_EXTERN_FUNC(__imp__sub_001D6DD0);
X86_FUNC(sub_001D6DD0) {
    if (!combat::PawnAiHooks() || !World::Get().IsHost()) {
        __imp__sub_001D6DD0(ctx, base);
        return;
    }
    ++g_sight_depth;
    __imp__sub_001D6DD0(ctx, base);
    --g_sight_depth;
}

// A10. The turn to combat, sub_0019E920 (ECX = the soldier's current
// behaviour, plain `ret`): once a round of sight, it sends the message 9
// (the target is there: leave the search, sub_001A9540) through the sender
// at ctrl+0xD20, guarded by ctrl+0xD35 (0x18B2A0), when the behaviour's own
// +0x50 says so. That test is about the protagonist (A8) or about the
// behaviour's walk being over, and a soldier whose target was the pawn -
// seen, near - stayed in its search: 1 shot in 120 s where the protagonist
// took 174. When the native did not send it, the target is the pawn, seen
// (ctrl+0x72C) and within 30 units, the message goes the native way.
constexpr float kTurnRange = 30.0f;
X86_EXTERN_FUNC(__imp__sub_0019E920);
X86_FUNC(sub_0019E920) {
    const uint32_t behaviour = ctx.ecx;
    __imp__sub_0019E920(ctx, base);
    const uint32_t pawn = combat::PawnAiHooks() ? Body::Get().AiPawn() : 0;
    const uint32_t controller = behaviour ? R32(behaviour + 8) : 0;
    const uint32_t ai = R32(combat::kAiManager);
    if (!pawn || !controller || !ai || !World::Get().IsHost() || R32(pawn + layout::coop::kActorState) != 0) return;
    if (!G<uint8_t>(controller + 0xD36) || G<uint8_t>(controller + 0xD35)) return;
    const uint32_t current = R32(controller + combat::kCtrlSensor + combat::kSensorCurrent);
    if (current > 2) return;
    const uint32_t slot = R32(controller + combat::kCtrlSensor + current * combat::kRecordStride);
    if (slot >= combat::kAiTableSize || R32(ai + combat::kAiTableActor + slot * combat::kAiTableStride) != pawn) return;
    if (!(R32(controller + combat::kCtrlSeen) & (1u << slot))) return;
    const uint32_t soldier = R32(controller + combat::kCtrlActor);
    if (!soldier) return;
    float d2 = 0.0f;
    for (int i = 0; i < 3; ++i) {
        const float d = G<float>(soldier + layout::coop::kActorPosition + i * 4) -
                        G<float>(pawn + layout::coop::kActorPosition + i * 4);
        d2 += d * d;
    }
    if (d2 > kTurnRange * kTurnRange) return;
    static const uint32_t message = [] {
        const uint32_t block = mem::AllocSystem(16, 16);
        if (block) W32(block, 9);
        return block;
    }();
    if (!message) return;
    W32(message, 9);
    G<uint8_t>(controller + 0xD35) = 1;
    const X86Context saved = ctx;
    ctx.edi = controller + 0xED0;
    ctx.ecx = message;
    CallGuest(ctx, 0x001873A0, {});
    ctx = saved;
    combat::g_counters.turned.fetch_add(1, std::memory_order_relaxed);
}

// A12. The aim at a player. The soldier's aim routines (sub_001A24A0,
// sub_001A2610, sub_001A2C40: a block whose +0x48 is the controller, the
// target at the place ctrl+0x2A8) aim at a player (type 2) at its feet plus
// its eye (+0x2E0) with a small jitter and mark the aim as at a player
// (block+0x44); any other target at its first bone, unmarked. The pawn is a
// player: for the length of these three routines, when the target is the
// pawn, it is a type 2 with the protagonist's eye.
namespace {
template <typename Native>
void AimAsPlayer(X86Context& ctx, uint8_t* base, uint32_t block, Native native) {
    const uint32_t pawn = combat::PawnAiHooks() ? Body::Get().AiPawn() : 0;
    const uint32_t controller = block ? R32(block + 0x48) : 0;
    const uint32_t ai = R32(combat::kAiManager);
    const uint32_t world = R32(layout::kWorld);
    const uint32_t slot = controller ? R32(controller + 0x2A8) : 0xFFFFFFFFu;
    if (!pawn || !ai || !world || slot >= combat::kAiTableSize || !World::Get().IsHost() ||
        R32(ai + combat::kAiTableActor + slot * combat::kAiTableStride) != pawn) {
        native(ctx, base);
        return;
    }
    const uint32_t type = R32(pawn + layout::coop::kActorType);
    const float eye = G<float>(pawn + 0x2E0);
    W32(pawn + layout::coop::kActorType, 2);
    G<float>(pawn + 0x2E0) = G<float>(world + layout::kWorldPlayer + 0x2E0);
    native(ctx, base);
    W32(pawn + layout::coop::kActorType, type);
    G<float>(pawn + 0x2E0) = eye;
    combat::g_counters.aimed.fetch_add(1, std::memory_order_relaxed);
}
}  // namespace

X86_EXTERN_FUNC(__imp__sub_001A24A0);
X86_FUNC(sub_001A24A0) { AimAsPlayer(ctx, base, ctx.ecx, __imp__sub_001A24A0); }
X86_EXTERN_FUNC(__imp__sub_001A2610);
X86_FUNC(sub_001A2610) { AimAsPlayer(ctx, base, ctx.esi, __imp__sub_001A2610); }
X86_EXTERN_FUNC(__imp__sub_001A2C40);
X86_FUNC(sub_001A2C40) { AimAsPlayer(ctx, base, ctx.ebx, __imp__sub_001A2C40); }

// A13. Where the soldiers go. The choice of a cover point (sub_0018BFF0,
// EAX = a block whose +0xA4 is the controller, EDX = the point: a point
// within 5 units of world+0xD0 is no cover) and the advance of the search
// (sub_0019A870, ECX = the behaviour, +4 the controller: further than
// 10 units from world+0xD0 it closes in) read the protagonist's feet
// directly. When the soldier's current target is the pawn, the pawn's feet
// stand in world+0xD0 for that one native call, so it takes cover from, and
// closes in on, the player it fights.
namespace {
template <typename Native>
void AsIfPawnWereThePlayer(X86Context& ctx, uint8_t* base, uint32_t controller, Native native) {
    const uint32_t pawn = combat::PawnAiHooks() ? Body::Get().AiPawn() : 0;
    const uint32_t ai = R32(combat::kAiManager);
    const uint32_t world = R32(layout::kWorld);
    bool swap = false;
    if (pawn && controller && ai && world && World::Get().IsHost() && R32(pawn + layout::coop::kActorState) == 0 &&
        mem::IsCommitted(controller)) {
        const uint32_t current = R32(controller + combat::kCtrlSensor + combat::kSensorCurrent);
        const uint32_t slot =
            current < 3 ? R32(controller + combat::kCtrlSensor + current * combat::kRecordStride) : 0xFFFFFFFFu;
        swap = slot < combat::kAiTableSize && R32(ai + combat::kAiTableActor + slot * combat::kAiTableStride) == pawn;
    }
    if (!swap) {
        native(ctx, base);
        return;
    }
    uint8_t feet[16];
    std::memcpy(feet, HostPtr(world + 0xD0), 16);
    for (int i = 0; i < 3; ++i) G<float>(world + 0xD0 + i * 4) = G<float>(pawn + layout::coop::kActorPosition + i * 4);
    native(ctx, base);
    std::memcpy(HostPtr(world + 0xD0), feet, 16);
    combat::g_counters.advanced.fetch_add(1, std::memory_order_relaxed);
}
}  // namespace

X86_EXTERN_FUNC(__imp__sub_0018BFF0);
X86_FUNC(sub_0018BFF0) {
    const uint32_t block = ctx.eax;
    AsIfPawnWereThePlayer(ctx, base, block && mem::IsCommitted(block) ? R32(block + 0xA4) : 0, __imp__sub_0018BFF0);
}
X86_EXTERN_FUNC(__imp__sub_0019A870);
X86_FUNC(sub_0019A870) {
    const uint32_t behaviour = ctx.ecx;
    AsIfPawnWereThePlayer(ctx, base, behaviour && mem::IsCommitted(behaviour) ? R32(behaviour + 4) : 0,
                          __imp__sub_0019A870);
}

// A14. The score of a target, sub_00193CF0 (stdcall: [esp+4] the sensor,
// EDI the record; `ret 4`): a target of the type 2 - the protagonist - gets
// the player's weight, +75 (+100 for a soldier in the state 0x27, none in
// the states 0x1D-0x1F; sub_00185F10, times the table's weight 1). The pawn
// is a player of the type 1 and never got it, so a soldier that saw both
// kept to the protagonist (the user's session: 436 shots at the
// protagonist, 5 at the pawn). The pawn's record gets the same weight.
X86_EXTERN_FUNC(__imp__sub_00193CF0);
X86_FUNC(sub_00193CF0) {
    const uint32_t sensor = R32(ctx.esp + 4);
    const uint32_t record = ctx.edi;
    __imp__sub_00193CF0(ctx, base);
    const uint32_t pawn = combat::PawnAiHooks() ? Body::Get().AiPawn() : 0;
    const uint32_t ai = R32(combat::kAiManager);
    if (!pawn || !ai || !record || !sensor || !World::Get().IsHost()) return;
    const uint32_t slot = R32(record);
    if (slot >= combat::kAiTableSize || R32(ai + combat::kAiTableKind + slot * combat::kAiTableStride) != 0 ||
        R32(ai + combat::kAiTableActor + slot * combat::kAiTableStride) != pawn)
        return;
    const uint32_t controller = R32(sensor + combat::kSensorController);
    const uint32_t state = controller ? R32(controller + 0xCA8) : 0;
    float bonus = 75.0f;
    if (state >= 0x1D && state <= 0x1F) bonus = 0.0f;
    else if (state == 0x27) bonus = 100.0f;
    if (bonus == 0.0f) return;
    G<float>(record + 0x0C) += bonus;
    combat::g_counters.scored.fetch_add(1, std::memory_order_relaxed);
}

// A soldier's melee on the pawn, sub_001DFA90 (ECX = the victim, four
// arguments, `ret 0x10`): the routine is a soldier's (its own life, a
// corpse at zero). The pawn's life is the guest's, so the native routine
// never runs on it; the guest's own protagonist is what a melee would hurt,
// and its arguments are not verified (docs/COOP-ETAPA3-IA-DANO-GATILHOS.md,
// B, optional): it is counted, not sent.
X86_EXTERN_FUNC(__imp__sub_001DFA90);
X86_FUNC(black_sub_001DFA90) {
    if (ctx.ecx && (game::coop::BodyManager::OwnsActor(ctx.ecx) || game::tdm::native_session::OwnsActor(ctx.ecx))) {
        if (World::Get().IsHost()) combat::NotePawnMelee();
        ctx.esp += 20;
        return;
    }
    __imp__sub_001DFA90(ctx, base);
}

// ---------------------------------------------------------------------------
// B. The guest: one explosion, one damage.
// ---------------------------------------------------------------------------

// The protagonist's generic damage, sub_001ED2B0 (thiscall: the place, the
// direction, the damage, the damage event, the radius, the type, the flag;
// `ret 0x1C`). On the guest, the delivery of the protagonist's own queued
// radial record (from sub_001CE790) is matched against the host's radial
// events (BLACK_COOP_RADIAL): in "dedupe" an explosion the host already
// hurt the guest with is not delivered again, and one that is delivered is
// remembered, so the host's word for it is dropped when it comes.
X86_EXTERN_FUNC(__imp__sub_001ED2B0);
X86_FUNC(sub_001ED2B0) {
    if (game::coop::pvp::Enabled()) { ctx.esp += 32; return; }
    if (R32(ctx.esp) == combat::kRadialDeliveryReturn && World::Get().IsGuest()) {
        const uint32_t world = R32(layout::kWorld);
        const uint32_t event = R32(ctx.esp + 0x10);
        if (world && ctx.ecx == world + layout::kWorldPlayer && event) {
            const float origin[3] = {G<float>(event), G<float>(event + 4), G<float>(event + 8)};
            const uint64_t now = combat::NowMs();
            const combat::RadialMode mode = combat::Radial();
            combat::g_counters.local_radial.fetch_add(1, std::memory_order_relaxed);
            const bool drop = mode == combat::RadialMode::kHost ||
                              (mode == combat::RadialMode::kDedupe && combat::RingTakeHost(origin, now));
            if (drop) {
                combat::g_counters.local_deduped.fetch_add(1, std::memory_order_relaxed);
                LOGI("coop: hurt side=guest kind=radial source=local result=dedup mode=%s damage=%.1f at=%.2f,%.2f,%.2f",
                     combat::RadialModeName(mode), G<float>(ctx.esp + 0xC), origin[0], origin[1], origin[2]);
                ctx.esp += 32;  // the return and the seven arguments: `ret 0x1C`
                return;
            }
            if (mode == combat::RadialMode::kDedupe) combat::RingNoteLocal(origin, now);
            const float before = G<float>(ctx.ecx + layout::coop::kActorHealth);
            const uint32_t player = ctx.ecx;
            __imp__sub_001ED2B0(ctx, base);
            LOGI("coop: hurt side=guest kind=radial source=local result=applied mode=%s before=%.1f after=%.1f "
                 "at=%.2f,%.2f,%.2f",
                 combat::RadialModeName(mode), before, G<float>(player + layout::coop::kActorHealth), origin[0],
                 origin[1], origin[2]);
            return;
        }
    }
    __imp__sub_001ED2B0(ctx, base);
}

// ---------------------------------------------------------------------------
// D. The area triggers of the host, for both players.
// ---------------------------------------------------------------------------
namespace {

enum class TriggerFn : uint8_t { kAreaEnter, kAreaStay, kRadial };

const char* TriggerName(TriggerFn fn) {
    switch (fn) {
        case TriggerFn::kAreaEnter: return "c9370";
        case TriggerFn::kAreaStay: return "c94c0";
        case TriggerFn::kRadial: return "c1310";
    }
    return "none";
}

// The area trigger (vtable 0x28EF88): the mode at +0x120 (4 the zone), the
// "inside" flag at +0x11D. The radial one (vtable 0x28EE24): its own
// "inside" at +0x194 and its single fire at +0x195.
constexpr uint32_t kTriggerMode = 0x120;
constexpr uint32_t kTriggerArmed = 0x11C;
constexpr uint32_t kTriggerInside = 0x11D;
constexpr uint32_t kRadialInside = 0x194;
constexpr uint32_t kRadialFired = 0x195;
constexpr uint32_t kTriggerZone = 4;
// The world: the protagonist's place a frame ago (the start of the swept
// segment, sub_001C9270) and now.
constexpr uint32_t kWorldPrevious = 0x1C0;
constexpr uint32_t kWorldFeet = 0xD0;

// Which player each trigger was last tested against (engine's thread).
std::unordered_map<uint32_t, int8_t> g_participants;
uint32_t g_participants_world = 0;

// A point in the trigger's own frame: the matrix at +0x70 takes the world
// to the trigger (sub_00012600: the rows at +0x70/+0x80/+0x90, the move at
// +0xA0), and the test lifts the point by half the player's height
// (world+0x310 times 0.5, sub_001BF4E0).
void TriggerLocal(uint32_t trigger, uint32_t world, const float p[3], float local[3]) {
    for (int j = 0; j < 3; ++j) {
        local[j] = G<float>(trigger + 0xA0 + j * 4);
        for (int i = 0; i < 3; ++i) local[j] += p[i] * G<float>(trigger + 0x70 + i * 16 + j * 4);
    }
    local[1] += G<float>(world + 0x310) * 0.5f;
}

// How far a player is from the trigger, in the trigger's frame: from its
// box (min at +0x140, max at +0x130; 0 inside) for the area trigger, from
// its centre for the radial one.
float TriggerDistance2(uint32_t trigger, uint32_t world, const float p[3], bool radial) {
    float local[3];
    TriggerLocal(trigger, world, p, local);
    float d2 = 0.0f;
    for (int j = 0; j < 3; ++j) {
        float d = local[j];
        if (!radial) {
            const float lo = G<float>(trigger + 0x140 + j * 4), hi = G<float>(trigger + 0x130 + j * 4);
            d = local[j] < lo ? lo - local[j] : local[j] > hi ? local[j] - hi : 0.0f;
        }
        d2 += d * d;
    }
    return std::isfinite(d2) ? d2 : 1.0e30f;
}

// The trigger's centre in the world (the probe's map): the middle of the box
// taken back through the rows (they are a rotation).
void TriggerCentre(uint32_t trigger, uint32_t world, bool radial, float centre[3]) {
    float c[3];
    for (int j = 0; j < 3; ++j) {
        c[j] = radial ? 0.0f : 0.5f * (G<float>(trigger + 0x140 + j * 4) + G<float>(trigger + 0x130 + j * 4));
        c[j] -= G<float>(trigger + 0xA0 + j * 4);
    }
    c[1] -= G<float>(world + 0x310) * 0.5f;
    for (int i = 0; i < 3; ++i) {
        centre[i] = 0.0f;
        for (int j = 0; j < 3; ++j) centre[i] += c[j] * G<float>(trigger + 0x70 + i * 16 + j * 4);
    }
}

using Native = void (*)(X86Context&, uint8_t*);

// One call of a trigger's test (`[esp+4]` the place, `[esp+8]` the
// activator, `ret 8`): against the host's protagonist as the engine makes
// it, or against the pawn - its feet in place of the protagonist's and its
// place a frame ago in place of world+0x1C0, for this one native call. The
// activator stays the protagonist (world+0x30), as ApplyGuestTrigger does.
void TestTrigger(X86Context& ctx, uint8_t* base, Native native, TriggerFn fn) {
    const uint32_t trigger = ctx.ecx;
    const uint32_t world = R32(layout::kWorld);
    float from[3], to[3];
    Body& body = Body::Get();
    const uint32_t pawn = body.Actor();
    if (!World::Get().IsHost() || !combat::PawnTriggersEnabled() || !pawn || !world || !trigger ||
        !body.IsPawn() || !body.PawnPath(from, to)) {
        native(ctx, base);
        return;
    }
    combat::g_counters.trigger_calls.fetch_add(1, std::memory_order_relaxed);
    // Each trigger once, where it is (BLACK_COOP_PAWN_PROBE=1): the map of the
    // triggers a test of D walks the guest into.
    static const bool probe = [] { const char* v = std::getenv("BLACK_COOP_PAWN_PROBE"); return v && v[0] == '1'; }();
    float centre[3];
    TriggerCentre(trigger, world, fn == TriggerFn::kRadial, centre);
    if (probe && g_participants.find(trigger) == g_participants.end())
        LOGI("coop: probe what=trigger side=host fn=%s trigger=%08X vtable=%08X key=%08X/%08X mode=%u action=%u "
             "centre=%.2f,%.2f,%.2f box=%.2f,%.2f,%.2f min=%.2f,%.2f,%.2f height=%.2f",
             TriggerName(fn), trigger, R32(trigger), R32(trigger + 8), R32(trigger + 0xC),
             fn == TriggerFn::kRadial ? 0u : R32(trigger + kTriggerMode), R32(trigger + 0x124),
             centre[0], centre[1], centre[2], G<float>(trigger + 0x130),
             G<float>(trigger + 0x134), G<float>(trigger + 0x138), G<float>(trigger + 0x140), G<float>(trigger + 0x144),
             G<float>(trigger + 0x148), G<float>(world + 0x310));
    if (world != g_participants_world) {
        g_participants.clear();
        g_participants_world = world;
    }
    const bool radial = fn == TriggerFn::kRadial;
    const uint32_t inside_at = trigger + (radial ? kRadialInside : kTriggerInside);
    const bool zone = !radial && R32(trigger + kTriggerMode) == kTriggerZone;
    float host_feet[3];
    for (int i = 0; i < 3; ++i) host_feet[i] = G<float>(world + kWorldFeet + i * 4);
    const float d_host = TriggerDistance2(trigger, world, host_feet, radial);
    const float d_pawn = TriggerDistance2(trigger, world, to, radial);
    auto found = g_participants.find(trigger);
    const int current = found == g_participants.end() ? -1 : found->second;
    const bool inside = G<uint8_t>(inside_at) != 0;
    const int who = combat::ChooseParticipant(current, inside, zone, true, d_host, d_pawn);
    g_participants[trigger] = static_cast<int8_t>(who);
    if (who == 0) {
        native(ctx, base);
        return;
    }
    combat::g_counters.trigger_pawn.fetch_add(1, std::memory_order_relaxed);
    const uint32_t scratch = combat::Scratch();
    // The pawn's feet, with the fourth word of the protagonist's.
    std::memcpy(HostPtr(scratch + combat::kScratchPos), HostPtr(world + kWorldFeet), 16);
    for (int i = 0; i < 3; ++i) G<float>(scratch + combat::kScratchPos + i * 4) = to[i];
    W32(ctx.esp + 4, scratch + combat::kScratchPos);
    uint8_t previous[16];
    std::memcpy(previous, HostPtr(world + kWorldPrevious), 16);
    const float* start = combat::SweepTooLong(from, to) ? to : from;
    for (int i = 0; i < 3; ++i) G<float>(world + kWorldPrevious + i * 4) = start[i];
    const uint8_t inside_before = G<uint8_t>(inside_at);
    const uint8_t fired_before = radial ? G<uint8_t>(trigger + kRadialFired) : G<uint8_t>(trigger + kTriggerArmed);
    native(ctx, base);
    std::memcpy(HostPtr(world + kWorldPrevious), previous, 16);
    const uint8_t inside_after = G<uint8_t>(inside_at);
    const bool result = (ctx.eax & 0xFF) != 0;
    const bool fired = radial ? G<uint8_t>(trigger + kRadialFired) != fired_before
                              : (result || inside_after != inside_before);
    if (fired) {
        const uint32_t n = combat::g_counters.trigger_pawn_fired.fetch_add(1, std::memory_order_relaxed) + 1;
        LOGI("coop: trigger side=host who=pawn fn=%s trigger=%08X vtable=%08X key=%08X/%08X mode=%u inside=%u->%u "
             "result=%u armed=%u n=%u",
             TriggerName(fn), trigger, R32(trigger), R32(trigger + 8), R32(trigger + 0xC),
             radial ? 0u : R32(trigger + kTriggerMode), inside_before, inside_after, result ? 1u : 0u,
             fired_before, n);
    }
}

}  // namespace

// The area trigger's test of the frame (vtable 0x28EF88 +0x48, from
// sub_001E7FF0), and its test of the objects in the mode 3 (+0x4C, from
// sub_001B8D50).
X86_EXTERN_FUNC(__imp__sub_001C9370);
X86_FUNC(sub_001C9370) { TestTrigger(ctx, base, __imp__sub_001C9370, TriggerFn::kAreaEnter); }

X86_EXTERN_FUNC(__imp__sub_001C94C0);
X86_FUNC(sub_001C94C0) { TestTrigger(ctx, base, __imp__sub_001C94C0, TriggerFn::kAreaStay); }

// The radial trigger's test (vtable 0x28EE24 +0x4C): `pos` as float[3],
// world+0x310, its own hysteresis at +0x194 and its single fire at +0x195.
X86_EXTERN_FUNC(__imp__sub_001C1310);
X86_FUNC(sub_001C1310) { TestTrigger(ctx, base, __imp__sub_001C1310, TriggerFn::kRadial); }

// PvP owns player life; native bullets remain presentation only.
X86_EXTERN_FUNC(__imp__sub_001ED990);
X86_FUNC(sub_001ED990) {
    if (game::coop::pvp::Enabled()) { ctx.esp += 32; return; }
    __imp__sub_001ED990(ctx, base);
}
