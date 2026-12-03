#include "coop_pickups.h"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <vector>

#include "core/log.h"
#include "mp_adapter.h"
#include "mp_match.h"
#include "tdm_runtime.h"
#include "tdm_client_runtime.h"
#include "coop_client.h"
#include "coop_registry.h"
#include "coop_replication.h"
#include "coop_replication_pure.h"
#include "mp_world.h"
#include "layout.h"
#include "net/network.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"

using namespace kernel;

namespace {

bool IsMultiplayerPvpActive() {
    return game::coop::pvp::Enabled() ||
           game::tdm::client_runtime::Enabled() ||
           game::tdm::runtime::Enabled();
}

constexpr uint32_t kTake = 0x001BED90;       // ESI = the item, ECX = the manager, [esp+4] = sound; `ret 4`
constexpr uint32_t kPickup = 0x001EACD0;     // [esp+4] = the hit of the query, item at +0x34; plain `ret`, AL = 1
constexpr uint32_t kManager = 0x002D0D64;    // the manager of the items
constexpr uint32_t kWorld = 0x002D45D4;
constexpr uint32_t kTaken = 0x154;           // set: the item was taken
// The kind picks the way of sub_001EACD0 (its table at 0x001EAF28): 0 a
// counted thing or a health pack (0x001EADA0), 1 ammunition (0x001EAE55), 2
// the candidate of "use" (0x001EAD69: a weapon is taken with the button),
// 3 taken as it is (0x001EAF0E), 4 a weapon (0x001EAEBA).
constexpr uint32_t kKind = 0x140;
constexpr uint32_t kKindUse = 2;
constexpr uint32_t kUseCandidate = 0x5848;  // the manager's candidate of "use"
constexpr uint32_t kItemIndex = 0x148;       // the item's entry in its kind's table
constexpr uint32_t kItemTables = 0x5844;     // the manager's tables of the kinds
constexpr uint32_t kHealthOf = 0x00013EC0;   // ECX = the protagonist's block: XMM0 = its life, scaled
constexpr uint32_t kHealthLimit = 0x002960FC;
constexpr uint32_t kAmmoMax = 0x00288D04;    // a word an ammunition
constexpr uint32_t kReachUp = 0x310;         // world+0x310: how far below the protagonist an item is taken
constexpr uint32_t kReachAround = 0x002888E4;  // how far around
constexpr uint32_t kHitItem = 0x34;
constexpr float kNear = 4.0f;                // how near the partner has to be, on the host

enum RefuseReason : uint32_t { kRefuseItem = 1, kRefuseTaken = 2, kRefuseFar = 3 };

std::mutex g_mutex;
std::deque<net::coop::Event> g_intents;  // host
std::deque<net::coop::Event> g_answers;  // client
// The round, as the engine's thread sees it. Reset comes from the thread of
// the network; it leaves the new round in g_pending_epoch and Frame takes it
// at its top, so the engine's thread is the only one that writes g_epoch.
uint32_t g_epoch = 0;
std::atomic<uint32_t> g_pending_epoch{0};
std::atomic<bool> g_reset_pending{false};
// The client's own take that is not a player's: the host's taken bit, or a
// grant whose native pickup did not take.
thread_local bool g_applying = false;
// The client runs the engine's pickup for a grant: its hooks let it through.
thread_local bool g_granting = false;
// The client's requests (the engine's thread).
game::coop::repl::PickupAsks g_asks;
uint32_t g_asked = 0, g_granted = 0, g_refused = 0, g_answered = 0, g_used = 0;

bool ProbePickup() {
    static const bool enabled = [] { const char* v = std::getenv("BLACK_COOP_PROBE_PICKUP"); return v && v[0] == '1'; }();
    return enabled;
}

// The test of a refusal (BLACK_COOP_TEST_REFUSE_PICKUP=<count>, on the host):
// the first <count> requests are refused as far.
uint32_t TestRefusals() {
    static const uint32_t count = [] {
        const char* v = dev::Env("BLACK_COOP_TEST_REFUSE_PICKUP");
        return v ? uint32_t(std::max(0, std::atoi(v))) : 0u;
    }();
    return count;
}

uint64_t NowMs() { return game::coop::repl::NowMs(); }

void Stamp(uint32_t item, net::coop::EventState* s) {
    s->extra = item;
    s->native_a = R32(item + 8);
    s->native_b = R32(item + 0xC);
    s->event_id = game::coop::client::OriginalVtable(item);
    s->object_type = uint16_t(R32(item + 0xC4));
    for (int i = 0; i < 3; ++i) s->pos[i] = G<float>(item + 0xA0 + i * 4);
}

bool Same(uint32_t item, const net::coop::EventState& s) {
    return item && mem::IsCommitted(item) && game::coop::client::OriginalVtable(item) == s.event_id &&
           R32(item + 8) == s.native_a && R32(item + 0xC) == s.native_b && uint16_t(R32(item + 0xC4)) == s.object_type;
}

// The item, taken through the engine's own routine, silently.
void Take(uint32_t item) {
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    ctx.esi = item;
    ctx.ecx = R32(kManager);
    CallGuest(ctx, kTake, {0});
    ctx = saved;
    // The candidate of "use" ([manager+0x5848], its distance at +0x584C) is
    // made again by each query of the items (sub_001EAF40 clears it), but a
    // use in between would take the item that is gone.
    if (const uint32_t manager = R32(kManager))
        if (R32(manager + kUseCandidate) == item) W32(manager + kUseCandidate, 0);
}

// Whether the engine's own pickup would take this item now, read the way
// its routine reads it (sub_001EACD0 after the reach): a counted thing
// below three, a health pack when the life is under the limit, ammunition
// below its most, a weapon and the kind 3 always. The guest asks only for
// what the engine would take; the rest the engine refuses itself (its
// message on the screen, nothing taken).
bool WouldTake(uint32_t item, uint32_t kind) {
    const uint32_t manager = R32(kManager);
    const uint32_t tables = manager ? R32(manager + kItemTables) : 0;
    const uint32_t world = R32(kWorld);
    if (!tables || !world) return false;
    const uint32_t index = G<uint8_t>(item + kItemIndex);
    switch (kind) {
    case 0: {
        const uint32_t sub = R32(R32(tables + 0x10) + index * 16 + 8);
        if (sub == 0) return G<uint8_t>(world + 0x30 + 0x8E1) != 3;  // sub_001EA6B0
        if (sub != 1) return false;
        X86Context& ctx = CurrentContext();
        const X86Context saved = ctx;
        ctx.ecx = world + 0x30;
        CallGuest(ctx, kHealthOf, {});
        const float life = ctx.xmm[0].f[0];
        ctx = saved;
        return life < G<float>(kHealthLimit);
    }
    case 1: {
        const uint32_t ammo = R32(R32(tables + 0xC) + index * 24);
        if (ammo >= 64) return false;
        return G<uint16_t>(world + 0x2A8 + ammo * 2) != G<uint16_t>(kAmmoMax + ammo * 2);
    }
    case 3:
    case 4:
        return true;
    }
    return false;
}

// A weapon or a mission item of the level (the kinds 2 and 4, with a key:
// placed by the level, not dropped by a soldier) is each player's own: either
// side's take hides it on that side only (the players' decision, 2026-10-25).
// The drops of the soldiers, the ammunition and the health packs are one,
// shared.
bool PerPlayerItem(uint32_t item) {
    const uint32_t kind = R32(item + kKind);
    return (kind == kKindUse || kind == 4) && (R32(item + 8) || R32(item + 0xC));
}

// The client: its player over an item asks the host for it.
void Ask(uint32_t item) {
    const uint64_t now = NowMs();
    if (!g_asks.CanAsk(item, now)) return;
    net::coop::Event event;
    Stamp(item, &event.state);
    event.state.event_type = uint8_t(net::coop::EventType::PickupIntent);
    event.state.generation = game::coop::repl::GuestNetIdOf(item);
    const bool queued = game::coop::Adapter::Get().Session().SubmitCommand(event);
    if (!queued) return;
    g_asks.Asked(item, now);
    ++g_asked;
    LOGI("coop: pickups what=asked side=guest item=%08X netid=%u kind=%u key=%08X/%08X asked=%u", item,
         event.state.generation, R32(item + kKind), event.state.native_a, event.state.native_b, g_asked);
}

// What the engine just took (the hook, after the routine). The client's
// kind 0 is taken first and asked after; the host says nothing: the item's
// taken bit is its word (the world v2).
void OnTaken(uint32_t item, uint32_t caller) {
    if (ProbePickup())
        LOGI("coop: probe what=pickup side=%s item=%08X kind=%u caller=%08X granting=%u applying=%u",
             game::coop::World::Get().IsHost() ? "host" : "guest", item, R32(item + kKind), caller, g_granting ? 1 : 0,
             g_applying ? 1 : 0);
    if (g_applying || g_granting) return;
    auto& world = game::coop::World::Get();
    if (world.IsHost()) {
        LOGI("coop: pickups what=taken side=host item=%08X key=%08X/%08X type=%u kind=%u netid=%u", item, R32(item + 8),
             R32(item + 0xC), R32(item + 0xC4), R32(item + kKind), game::coop::registry::NetIdOf(item));
        return;
    }
    if (!game::coop::client::Enabled()) return;
    net::coop::Event event;
    Stamp(item, &event.state);
    event.state.event_type = uint8_t(net::coop::EventType::PickupIntent);
    event.state.generation = game::coop::repl::GuestNetIdOf(item);
    const bool queued = game::coop::Adapter::Get().Session().SubmitCommand(event);
    if (queued) g_asks.Asked(item, NowMs());
    ++g_used;
    LOGI("coop: pickups what=asked side=guest item=%08X netid=%u kind=%u key=%08X/%08X queued=%u after=1", item,
         event.state.generation, R32(item + kKind), event.state.native_a, event.state.native_b, queued ? 1 : 0);
}

void Answer(net::coop::EventType type, const net::coop::EventState& asked, uint32_t item, uint32_t reason) {
    net::coop::Event event;
    event.state = asked;
    event.state.event_type = uint8_t(type);
    event.state.event_id = reason;
    if (item) event.state.hit_state = item;  // the host's own item
    game::coop::World::Get().PublishWorldEvent(event);
}

// The host: the guest's request, against the host's own world. The item is
// the one of the NetId, else the one at the address the guest named.
void Grant(const net::coop::Event& event) {
    const auto& s = event.state;
    const uint16_t netid = uint16_t(s.generation);
    uint32_t item = 0;
    if (netid)
        if (const auto* e = game::coop::registry::Find(netid))
            if (e->kind == game::coop::registry::Kind::kObject && R32(e->address + 0xC4) == 7) item = e->address;
    // The address alone names an item of the level (it has a key): a drop
    // without one is at an address of the pool each side picked on its own.
    if (!item && (s.native_a || s.native_b) && Same(s.extra, s)) item = s.extra;
    auto refuse = [&](uint32_t reason, const char* why) {
        ++g_refused;
        Answer(net::coop::EventType::PickupRefused, s, item, reason);
        LOGI("coop: pickups what=refused side=host reason=%s item=%08X netid=%u refused=%u", why, item ? item : s.extra,
             netid, g_refused);
    };
    if (!item) return refuse(kRefuseItem, "item");
    const bool own = PerPlayerItem(item);
    if (!own && G<uint8_t>(item + kTaken)) return refuse(kRefuseTaken, "taken");
    bool near = false;
    net::PlayerSample guest;
    if (net::NetworkManager::Get().GetPlayerState(1, &guest)) {
        float d2 = 0;
        for (int i = 0; i < 3; ++i) {
            const float d = guest.state.pos[i] - G<float>(item + 0xA0 + i * 4);
            d2 += d * d;
        }
        near = d2 <= kNear * kNear;
    }
    if (!near) return refuse(kRefuseFar, "far");
    static uint32_t tested = 0;
    if (tested < TestRefusals()) {
        ++tested;
        return refuse(kRefuseFar, "test");
    }
    ++g_granted;
    // The word first, then the take: the guest's grant comes in the order
    // of the events, the taken bit in the world. An item of each player's
    // own stays for the host's player.
    Answer(net::coop::EventType::PickupGranted, s, item, 0);
    if (!own) {
        g_applying = true;
        Take(item);
        g_applying = false;
    }
    LOGI("coop: pickups what=granted side=host item=%08X netid=%u kind=%u own=%u granted=%u", item, netid,
         R32(item + kKind), own ? 1 : 0, g_granted);
}

// The client: the host granted the item. The engine's own pickup gives what
// it gives (a hit of the query whose +0x34 is the item); when the pickup's
// own reach failed, or it did not take, the item is taken in silence - the
// host has it gone.
void Granted(const net::coop::EventState& s) {
    uint32_t item = game::coop::repl::GuestLocalOf(uint16_t(s.generation));
    if (!item && Same(s.extra, s)) item = s.extra;  // the guest's own address, as it asked
    ++g_answered;
    if (!item) {
        LOGI("coop: pickups what=granted side=guest result=no_item netid=%u item=%08X", s.generation, s.extra);
        return;
    }
    g_asks.Granted(item);
    const uint32_t kind = R32(item + kKind);
    bool native = false;
    if (kind <= 4 && kind != kKindUse) {
        // A taken bit that came first (the request's wait ran out) does not
        // take the grant away: the item is the guest's.
        G<uint8_t>(item + kTaken) = 0;
        static uint32_t hit = mem::AllocSystem(0x40, 16);
        W32(hit + kHitItem, item);
        // The reach was the guest's when it asked and the host's when it
        // granted; the player walked on since (the reach is 1.6 u). For the
        // length of the pickup the item is where the player is, so the
        // routine's own reach holds and it gives what the item gives.
        float at[3];
        const uint32_t world = R32(kWorld);
        for (int i = 0; i < 3; ++i) at[i] = G<float>(item + 0xA0 + i * 4);
        if (world)
            for (int i = 0; i < 3; ++i) G<float>(item + 0xA0 + i * 4) = G<float>(world + 0xD0 + i * 4);
        X86Context& ctx = CurrentContext();
        const X86Context saved = ctx;
        g_granting = true;
        CallGuest(ctx, kPickup, {hit});
        g_granting = false;
        ctx = saved;
        for (int i = 0; i < 3; ++i) G<float>(item + 0xA0 + i * 4) = at[i];
        native = G<uint8_t>(item + kTaken) != 0;
    }
    if (!G<uint8_t>(item + kTaken)) game::coop::pickups::TakeSilently(item);
    ++g_granted;
    LOGI("coop: pickups what=granted side=guest item=%08X netid=%u kind=%u native=%u granted=%u", item, s.generation, kind,
         native ? 1 : 0, g_granted);
}

void Refused(const net::coop::EventState& s) {
    uint32_t item = game::coop::repl::GuestLocalOf(uint16_t(s.generation));
    if (!item) item = s.extra;
    g_asks.Refused(item, NowMs());
    ++g_refused;
    ++g_answered;
    LOGI("coop: pickups what=refused side=guest item=%08X netid=%u reason=%u refused=%u", item, s.generation, s.event_id,
         g_refused);
}

}  // namespace

namespace game {
namespace coop {
namespace pickups {

void QueueIntent(const net::coop::Event& event) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_intents.push_back(event);
}

void QueueAnswer(const net::coop::Event& event) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_answers.push_back(event);
}

void Reset(uint32_t epoch) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_intents.clear();
        g_answers.clear();
    }
    g_pending_epoch.store(epoch, std::memory_order_release);
    g_reset_pending.store(true, std::memory_order_release);
}

void Frame() {
    if (g_reset_pending.exchange(false, std::memory_order_acq_rel)) {
        g_epoch = g_pending_epoch.load(std::memory_order_acquire);
        g_asks.Clear();
    }
    if (IsMultiplayerPvpActive()) {
        PurgeMapPickups();
        return;
    }
    auto& world = World::Get();
    std::deque<net::coop::Event> intents, answers;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        intents.swap(g_intents);
        answers.swap(g_answers);
    }
    if (world.IsHost())
        for (const auto& event : intents)
            if (event.state.start_epoch == g_epoch) Grant(event);
    if (!client::Enabled()) return;
    for (const auto& event : answers) {
        if (event.state.start_epoch != g_epoch) continue;
        if (event.state.event_type == uint8_t(net::coop::EventType::PickupGranted)) Granted(event.state);
        else Refused(event.state);
    }
    g_asks.Prune(NowMs());
}

bool BlocksTaken(uint32_t item) { return PerPlayerItem(item) || g_asks.BlocksTaken(item, NowMs()); }

void TakeSilently(uint32_t item) {
    g_applying = true;
    Take(item);
    g_applying = false;
}

void PurgeMapPickups() {
    const uint32_t manager = R32(kManager);
    if (manager && mem::IsCommitted(manager + kUseCandidate)) {
        if (R32(manager + kUseCandidate) != 0) {
            W32(manager + kUseCandidate, 0);
        }
        for (uint32_t i = 0; i < 64; ++i) {
            const uint32_t item = manager + i * 0x160;
            if (!mem::IsCommitted(item + 0x15F)) continue;
            if (R32(item + 0xC4) != 7 || !G<uint8_t>(item + 0x13B) || G<uint8_t>(item + kTaken)) continue;
            TakeSilently(item);
        }
    }
    const uint32_t world = R32(kWorld);
    if (world && mem::IsCommitted(world + 0x5CB4)) {
        std::vector<uint32_t> to_take;
        for (uint32_t obj = R32(world + 0x5CB4), guard = 0;
             obj && mem::IsCommitted(obj + 0x15F) && guard < 4096;
             obj = R32(obj + 0xB0), ++guard) {
            if (R32(obj + 0xC4) == 7 && !G<uint8_t>(obj + kTaken)) {
                to_take.push_back(obj);
            }
        }
        for (uint32_t item : to_take) {
            if (mem::IsCommitted(item + 0x15F) && !G<uint8_t>(item + kTaken)) {
                TakeSilently(item);
            }
        }
    }
}

}  // namespace pickups
}  // namespace coop
}  // namespace game

X86_EXTERN_FUNC(__imp__sub_001BED90);
X86_FUNC(sub_001BED90) {
    const uint32_t item = ctx.esi;
    const uint32_t caller = R32(ctx.esp);
    const bool before = item && G<uint8_t>(item + kTaken);
    __imp__sub_001BED90(ctx, base);
    if (item && !before && G<uint8_t>(item + kTaken)) {
        const X86Context saved = ctx;
        OnTaken(item, caller);
        ctx = saved;
    }
}

// The callback of the query of the items around the protagonist: the hit is
// at [esp+4], its item at +0x34. The engine's own checks are mirrored on the
// client - an item of the type 7, not taken; the reach: the protagonist
// (world+0xD0) less than world+0x310 above it and [0x002888E4] around it
// (0x001EAD27, 0x001EAD46); what the engine would take (WouldTake) - and an
// item it would take is asked of the host instead of taken (spec 5). The
// kind 2 is the candidate of "use" and runs native. Every way out of the
// routine leaves AL = 1 (`ret`), so does this one.
X86_EXTERN_FUNC(__imp__sub_001EACD0);
X86_FUNC(sub_001EACD0) {
    if (IsMultiplayerPvpActive()) {
        const uint32_t hit = R32(ctx.esp + 4);
        const uint32_t item = hit ? R32(hit + kHitItem) : 0;
        if (item && mem::IsCommitted(item + 0x15F) && R32(item + 0xC4) == 7 && !G<uint8_t>(item + kTaken)) {
            const X86Context saved = ctx;
            game::coop::pickups::TakeSilently(item);
            ctx = saved;
        }
        if (const uint32_t manager = R32(kManager)) {
            if (R32(manager + kUseCandidate) != 0) W32(manager + kUseCandidate, 0);
        }
        ctx.eax = (ctx.eax & 0xFFFFFF00u) | 1u;
        ctx.esp += 4;
        return;
    }
    if (!game::coop::client::Enabled() || g_granting) {
        __imp__sub_001EACD0(ctx, base);
        return;
    }
    const uint32_t hit = R32(ctx.esp + 4);
    const uint32_t item = hit ? R32(hit + kHitItem) : 0;
    if (!item || R32(item + 0xC4) != 7 || G<uint8_t>(item + kTaken)) {
        __imp__sub_001EACD0(ctx, base);
        return;
    }
    const uint32_t kind = R32(item + kKind);
    if (kind > 4 || kind == kKindUse) {
        // The candidate of "use" is kept; its take asks after (as before).
        __imp__sub_001EACD0(ctx, base);
        return;
    }
    const uint32_t world = R32(kWorld);
    bool reach = false;
    if (world) {
        const float dx = G<float>(world + 0xD0) - G<float>(item + 0xA0);
        const float dy = G<float>(world + 0xD4) - G<float>(item + 0xA4);
        const float dz = G<float>(world + 0xD8) - G<float>(item + 0xA8);
        reach = !(dy > G<float>(world + kReachUp)) && !(std::sqrt(dx * dx + dz * dz) > G<float>(kReachAround));
    }
    if (reach) {
        const X86Context saved = ctx;
        const bool take = WouldTake(item, kind);
        ctx = saved;
        if (!take) {
            // The engine refuses it itself (its message), and takes nothing.
            __imp__sub_001EACD0(ctx, base);
            return;
        }
        Ask(item);
        ctx = saved;
    }
    ctx.eax = (ctx.eax & 0xFFFFFF00u) | 1u;
    ctx.esp += 4;  // the return: a plain `ret`
}
