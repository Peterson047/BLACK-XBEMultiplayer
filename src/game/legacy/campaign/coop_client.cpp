#include "coop_client.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/log.h"
#include "mp_puppet.h"
#include "coop_replication.h"
#include "mp_world.h"
#include "layout.h"
#include "net/coop_protocol.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"

using namespace kernel;

namespace {

// A tick that does nothing: `sub_001B7720` is the engine's own empty method
// (`ret 4`), the tick of the static objects (class 0028EA60).
constexpr uint32_t kEmptyTick = 0x001B7720;
// How much of a vtable the copy keeps. The classes of the world list have
// about 24 methods; the rest of the copy is never called.
constexpr uint32_t kVtableWords = 64;

thread_local int g_frozen = 0;

struct Counters {
    uint32_t updates = 0;
    uint32_t objects = 0;   // objects whose tick was off, last update
    uint32_t skipped = 0;   // calls of the simulation skipped, last update
    uint32_t replays = 0;   // events of the old replay dropped, all along
    uint32_t ticked_once = 0;  // objects let tick once (repl::TickOnce), all along
} g_counters;

// The copies of the vtables of the world's objects, with the tick (+0x00) and
// the sync with the physics (+0x10) empty. One per class, made once.
uint32_t FrozenVtable(uint32_t vtable) {
    static std::unordered_map<uint32_t, uint32_t> copies;
    auto it = copies.find(vtable);
    if (it != copies.end()) return it->second;
    const uint32_t copy = mem::AllocSystem(kVtableWords * 4, 16);
    for (uint32_t i = 0; i < kVtableWords; ++i) W32(copy + i * 4, R32(vtable + i * 4));
    W32(copy + 0x00, kEmptyTick);
    W32(copy + 0x10, kEmptyTick);
    copies.emplace(vtable, copy);
    LOGI("coop: client what=frozen_class vtable=%08X tick=%08X sync=%08X copy=%08X", vtable, R32(vtable),
         R32(vtable + 0x10), copy);
    return copy;
}

// The objects whose vtable is the copy during this update, and their own.
thread_local std::vector<std::pair<uint32_t, uint32_t>> g_swapped;

void LogFrame() {
    if (++g_counters.updates % 150 != 1) return;
    // The protagonist's position (world+0xD0): the guest's own player is the
    // one thing of the world that moves by itself.
    const uint32_t world = R32(layout::kWorld);
    float pos[3] = {};
    if (world) std::memcpy(pos, HostPtr(world + 0xD0), sizeof pos);
    LOGI("coop: client what=frozen updates=%u objects=%u skipped=%u replays_dropped=%u ticked_once=%u "
         "player=%.2f,%.2f,%.2f",
         g_counters.updates, g_counters.objects, g_counters.skipped, g_counters.replays, g_counters.ticked_once, pos[0],
         pos[1], pos[2]);
}

}  // namespace

namespace game {
namespace coop {
namespace client {

bool GuestSimulates() {
    static const bool simulate = [] { const char* v = dev::Env("BLACK_COOP_GUEST_SIM"); return v && v[0] == '1'; }();
    return simulate;
}

bool Enabled() { return !GuestSimulates() && World::Get().IsGuest(); }

bool Frozen() { return g_frozen > 0; }

WorldUpdate::WorldUpdate() {
    if (!Enabled()) return;
    active_ = true;
    ++g_frozen;
    g_counters.skipped = 0;
    const uint32_t world = R32(layout::kWorld);
    if (!world) return;
    // The objects of the world list, but the actors (types 1 and 2), which
    // the loop skips too: it is the loop of `sub_001F1080` at 0x001F1227
    // (the tick) and 0x001F126F (the sync after the physics).
    uint32_t count = 0;
    for (uint32_t o = R32(world + 0x5CB4); o && count < 4096; o = R32(o + 0xB0), ++count) {
        const uint32_t type = R32(o + layout::coop::kActorType);
        // Puppets (1), protagonist (2), hand grenades (5), and RPG/M203 projectiles (6)
        // must not have their native vtable[0] simulation tick cleared on the guest!
        if (type == 1 || type == 2 || type == 5 || type == 6) continue;
        // An object of parts the world v2 just damaged ticks once, as the
        // host's did: its tick clears the pending part (+0x1A8).
        if (game::coop::repl::TakeTickOnce(o)) {
            ++g_counters.ticked_once;
            continue;
        }
        const uint32_t vtable = R32(o);
        if (!vtable) continue;
        g_swapped.emplace_back(o, vtable);
        W32(o, FrozenVtable(vtable));
    }
    g_counters.objects = uint32_t(g_swapped.size());
}

WorldUpdate::~WorldUpdate() {
    if (!active_) return;
    for (const auto& [object, vtable] : g_swapped) W32(object, vtable);
    g_swapped.clear();
    --g_frozen;
    LogFrame();
}

uint32_t OriginalVtable(uint32_t object) {
    for (const auto& [swapped, vtable] : g_swapped)
        if (swapped == object) return vtable;
    return R32(object);
}

bool DropsReplay(uint8_t event_type) {
    if (!Enabled()) return false;
    using net::coop::EventType;
    switch (EventType(event_type)) {
        case EventType::ActorDamaged:
        case EventType::ActorActivated:
        case EventType::ScriptSpawn:
        case EventType::ScriptSignal:
            ++g_counters.replays;
            return true;
        default:
            return false;
    }
}

}  // namespace client
}  // namespace coop
}  // namespace game

// The calls of the update of the world that are simulation. On the guest,
// inside the update, each is skipped as its `ret` would leave the stack.
namespace {
// BLACK_COOP_CLIENT_KEEP=name,name keeps calls of the simulation running on
// the guest (bisection): script_state, ai, actors, script.
bool Kept(const char* name) {
    static const std::string keep = [] { const char* v = std::getenv("BLACK_COOP_CLIENT_KEEP"); return std::string(v ? v : ""); }();
    return !keep.empty() && ("," + keep + ",").find("," + std::string(name) + ",") != std::string::npos;
}
bool Skip(const char* name) {
    if (!game::coop::client::Frozen() || Kept(name)) return false;
    ++g_counters.skipped;
    return true;
}
}  // namespace

// The script objects in state 3 (the container at [0x002D45D0]): vtable+0x4C
// against the protagonist. Script. `ret 4`.
X86_EXTERN_FUNC(__imp__sub_001B8D50);
X86_FUNC(sub_001B8D50) {
    if (Skip("script_state")) { ctx.esp += 8; return; }
    __imp__sub_001B8D50(ctx, base);
}

// The global update of the AI (EBX = the table of places, [0x002D1988]):
// perception, sensors, the queue of the AI. `ret`.
X86_EXTERN_FUNC(__imp__sub_001B3420);
X86_FUNC(sub_001B3420) {
    if (Skip("ai")) { ctx.esp += 4; return; }
    __imp__sub_001B3420(ctx, base);
}

// The ticks of the actors (ESI = the manager, [0x002D1980]): vtable+0x44 of
// each soldier - AI, movement, animation. On the guest only the partner's
// body ticks: it is the guest's own presentation, and its tick is what runs
// the body (Body::Frame, from sub_001F0860). The soldiers stay where the
// host's snapshot puts them. `ret 4`.
X86_EXTERN_FUNC(__imp__sub_001CCBB0);
X86_FUNC(black_sub_001CCBB0) {
    if (!Skip("actors")) { __imp__sub_001CCBB0(ctx, base); return; }
    const uint32_t dt = R32(ctx.esp + 4);
    // The actors that tick on the client: the partner's body, and the dead.
    // A corpse's tick is the engine's own end of a soldier - the fall, the
    // body of physics, the recycling - with no AI in it (states 4 and 2 of
    // the live list, and the manager's list of the dying; 0 is alive).
    const uint32_t partner = game::coop::Body::Get().Actor();
    std::vector<uint32_t> ticking;
    if (partner && mem::IsCommitted(partner) && R32(partner)) ticking.push_back(partner);
    const uint32_t manager = ctx.esi;
    const uint32_t array = manager ? R32(manager + 0x79BC) : 0;
    const uint32_t capacity = array ? std::min<uint32_t>(R32(manager + 0x79B4), 64) : 0;
    for (uint32_t i = 0; i < capacity; ++i) {
        const uint32_t actor = R32(array + i * 4);
        if (actor && actor != partner && R32(actor) == layout::coop::kActorVtable && R32(actor + 0x384) != 0 &&
            R32(actor + 0x384) != 1)
            ticking.push_back(actor);
    }
    // A soldier that just died leaves the live list at once (state 1) for
    // the manager's second list (manager+0x79CC, [manager+0x79C4] of them),
    // which the engine ticks too (sub_001CCA60 builds the ticks of the frame
    // from the two): that tick is where it drops what it carried
    // (sub_001F08D0 -> sub_001EA8A0 / sub_001E7090). The host's does, so the
    // guest's does too, and the world v2 binds the two drops.
    const uint32_t dying = manager ? R32(manager + 0x79CC) : 0;
    const uint32_t dying_count = dying ? std::min<uint32_t>(R32(manager + 0x79C4), 64) : 0;
    for (uint32_t i = 0; i < dying_count; ++i) {
        const uint32_t actor = R32(dying + i * 4);
        if (!actor || actor == partner || !mem::IsCommitted(actor) || R32(actor) != layout::coop::kActorVtable)
            continue;
        if (std::find(ticking.begin(), ticking.end(), actor) == ticking.end()) ticking.push_back(actor);
    }
    for (const uint32_t actor : ticking) {
        const X86Context saved = ctx;
        ctx.ecx = actor;
        CallGuest(ctx, R32(R32(actor) + 0x44), {dt, 0});
        ctx = saved;
    }
    ctx.esp += 8;
}

// The flights of the bullets (36, sub_001E1630) and of the projectiles (16,
// sub_001E26E0) run on the client: no soldier ticks there, so the bullets in
// flight are the guest's own. Their flight and their impact are the guest's
// presentation; their consequences are requests to the host (the guest's own
// damage is held and asked for: HitIntent, ObjectHitIntent).

// The step of the physics (`sub_000E0AA0`, 110 bodies, `[0x002D45F4]`) runs on
// the guest: the controller of the protagonist lives in it (measured: with
// the step off, the guest's player warped to y=0.3 stays in the air; with it
// on, it lands at y=-3.58). It does not move the world: the step begins by
// putting each body where its object is (the object's matrix, +0x70..+0xAC),
// and the way back (vtable+0x10) is empty in the frozen vtable, so a body
// that the step moves is put back the next step and never moves its object.

// The triggers, timers and other objects of the script against the
// protagonist (ESI = the container). `ret 8`.
X86_EXTERN_FUNC(__imp__sub_001E7FF0);
X86_FUNC(black_sub_001E7FF0) {
    if (Skip("script")) { ctx.esp += 12; return; }
    __imp__sub_001E7FF0(ctx, base);
}

// The pickups near the protagonist (sub_001EAF40, 64 of 0x160 bytes, and a
// query of the world around it) run on the client: they are its player's own
// take, and the take becomes a request to the host (coop_pickups).
