#include "coop_registry.h"

#include <algorithm>
#include <atomic>
#include <unordered_map>
#include <unordered_set>

#include "core/log.h"
#include "mp_adapter.h"
#include "coop_client.h"
#include "coop_replication.h"
#include "coop_replication_pure.h"
#include "mp_world.h"
#include "layout.h"
#include "net/coop_protocol.h"
#include "net/coop_replication_wire.h"
#include "xdk/hle.h"

using namespace kernel;

namespace {

namespace wire = net::coop::repl;
using game::coop::registry::Entry;
using game::coop::registry::Kind;
using game::coop::registry::Tomb;

constexpr uint32_t kWorldObjects = 0x5CB4;  // the list of the objects of the world
constexpr uint32_t kObjectNext = 0xB0;
constexpr uint32_t kObjectType = 0xC4;
constexpr uint32_t kObjectInWorld = 0x13B;  // set while the object is in the world
constexpr uint32_t kSweepMs = 1000;
constexpr uint32_t kTombKeepMs = 2000;
constexpr uint32_t kActorRecycled = 1;
constexpr uint32_t kDeathLingerMs = 600;

bool Replicated(uint32_t type) { return type == 3 || type == 4 || type == 7; }

// The state of the registry belongs to the engine's thread. Reset (the
// thread of the network) leaves the round in g_pending_epoch.
std::atomic<uint32_t> g_pending_epoch{0};
std::atomic<bool> g_reset_pending{false};
uint32_t g_epoch = 0;
bool g_active = false;
uint32_t g_now_ms = 0;
uint32_t g_last_sweep_ms = 0;
game::coop::repl::NetIdAllocator g_ids;
std::vector<Entry> g_entries;
std::unordered_map<uint32_t, size_t> g_by_address;
std::unordered_map<uint16_t, size_t> g_by_netid;
std::vector<Tomb> g_tombs;
uint32_t g_retired = 0;
uint32_t g_exhausted = 0;
game::coop::repl::DropOrdinals g_drop_ordinals;
uint32_t g_drops = 0;
// The actors retired a moment ago, by address: a soldier drops what it
// carried as it dies, sometimes after its entry left.
constexpr uint32_t kRetiredActorMs = 5000;
std::unordered_map<uint32_t, std::pair<uint16_t, uint32_t>> g_retired_actors;  // address -> netid, ms
// The drop this thread is in (a soldier's drop routine is running).
thread_local game::coop::registry::DropScope g_drop_scope;

void Clear() {
    g_active = false;
    g_ids.Reset();
    g_entries.clear();
    g_by_address.clear();
    g_by_netid.clear();
    g_tombs.clear();
    g_retired = 0;
    g_last_sweep_ms = 0;
    g_drop_ordinals.Clear();
    g_drops = 0;
    g_retired_actors.clear();
}

const char* KindName(Kind kind) { return kind == Kind::kActor ? "actor" : "object"; }

Entry* EntryAt(uint32_t address) {
    auto it = g_by_address.find(address);
    return it == g_by_address.end() ? nullptr : &g_entries[it->second];
}

uint16_t Add(Kind kind, uint32_t address, const char* via) {
    if (!address) return 0;
    if (Entry* existing = EntryAt(address)) return existing->netid;
    const uint16_t netid = g_ids.Allocate(g_now_ms);
    if (!netid) {
        if (g_exhausted++ % 100 == 0)
            LOGI("coop: repl what=netid side=host event=exhausted address=%08X count=%u", address, g_exhausted);
        return 0;
    }
    Entry e;
    e.netid = netid;
    e.kind = kind;
    e.address = address;
    e.key_a = R32(address + layout::coop::kActorKeyA);
    e.key_b = R32(address + layout::coop::kActorKeyB);
    e.obj_type = uint16_t(R32(address + kObjectType));
    e.class_or_gen = kind == Kind::kActor ? R32(address + layout::coop::kActorGeneration)
                                          : game::coop::client::OriginalVtable(address);
    e.born_ms = g_now_ms;
    e.def_kind = kind == Kind::kActor ? wire::kDefActor : e.obj_type == 7 ? wire::kDefPickup : wire::kDefObject;
    g_by_address[address] = g_entries.size();
    g_by_netid[netid] = g_entries.size();
    g_entries.push_back(e);
    if (kind == Kind::kActor || net::coop::Verbose())
        LOGI("coop: repl what=netid side=host event=add kind=%s via=%s netid=%u address=%08X key=%08X/%08X gen=%08X type=%u",
             KindName(kind), via, netid, address, e.key_a, e.key_b, e.class_or_gen, e.obj_type);
    return netid;
}

void Retire(size_t index, uint8_t reason, const char* why) {
    const Entry e = g_entries[index];
    g_ids.Retire(e.netid, g_now_ms);
    if (e.kind == Kind::kActor) g_retired_actors[e.address] = {e.netid, g_now_ms};
    g_tombs.push_back({e.netid, reason, g_now_ms});
    ++g_retired;
    if (e.kind == Kind::kActor || net::coop::Verbose())
        LOGI("coop: repl what=netid side=host event=retire kind=%s why=%s netid=%u address=%08X key=%08X/%08X",
             KindName(e.kind), why, e.netid, e.address, e.key_a, e.key_b);
    // A lingering entry no longer owns its address (another actor may).
    auto owner = g_by_address.find(e.address);
    if (owner != g_by_address.end() && owner->second == index) g_by_address.erase(owner);
    g_by_netid.erase(e.netid);
    const size_t last = g_entries.size() - 1;
    if (index != last) {
        g_entries[index] = g_entries[last];
        if (!g_entries[index].lingering) g_by_address[g_entries[index].address] = index;
        g_by_netid[g_entries[index].netid] = index;
    }
    g_entries.pop_back();
}

// The actors: the live list against the registry, every frame. An actor
// leaves when it is no longer in the list (EnumerateActors leaves the
// recycled ones out) or another one took its address: the generation moved,
// or a key replaced its key. The death clears the key (actor+0x08/0x0C), so a
// key that went to zero is the same actor, dead.
void DiffActors(const char* via) {
    std::vector<uint32_t> live;
    game::coop::World::Get().EnumerateActors(&live);
    std::unordered_set<uint32_t> present(live.begin(), live.end());
    for (size_t i = 0; i < g_entries.size();) {
        Entry& e = g_entries[i];
        if (e.kind != Kind::kActor) {
            ++i;
            continue;
        }
        if (e.lingering) {
            if (g_now_ms - e.left_ms >= kDeathLingerMs) Retire(i, wire::kTombLeft, "died");
            else ++i;
            continue;
        }
        if (!present.count(e.address) || R32(e.address) != layout::coop::kActorVtable ||
            R32(e.address + layout::coop::kActorState) == kActorRecycled) {
            if (e.died) {
                // Dead: it lingers with its last pose, and lets its address go.
                e.lingering = true;
                e.left_ms = g_now_ms;
                auto owner = g_by_address.find(e.address);
                if (owner != g_by_address.end() && owner->second == i) g_by_address.erase(owner);
                ++i;
                continue;
            }
            Retire(i, wire::kTombLeft, "left");
            continue;
        }
        const uint32_t a = R32(e.address + layout::coop::kActorKeyA), b = R32(e.address + layout::coop::kActorKeyB);
        const uint32_t generation = R32(e.address + layout::coop::kActorGeneration);
        const bool had_key = e.key_a || e.key_b;
        if (generation != e.class_or_gen || (had_key && (a || b) && (a != e.key_a || b != e.key_b))) {
            Retire(i, wire::kTombRecycled, "recycled");
            continue;
        }
        if (!had_key && (a || b)) {
            e.key_a = a;
            e.key_b = b;
            ++e.revision;
        }
        for (int k = 0; k < 3; ++k) e.last_pos[k] = G<float>(e.address + layout::coop::kActorPosition + k * 4);
        ++i;
    }
    for (uint32_t actor : live)
        if (!EntryAt(actor)) Add(Kind::kActor, actor, via);
}

// The objects, once a second: the world list against the registry. An
// object leaves when it is no longer linked, its class or its key changed,
// or it is out of the world (+0x13B; one linked a moment ago is given a
// second, its caller sets the byte after the link).
void SweepObjects(bool scan) {
    const uint32_t world = R32(layout::kWorld);
    if (!world) return;
    struct Seen {
        uint32_t vtable, key_a, key_b;
        bool in_world;
    };
    std::unordered_map<uint32_t, Seen> seen;
    uint32_t count = 0;
    for (uint32_t o = R32(world + kWorldObjects); o && count < 4096; o = R32(o + kObjectNext), ++count) {
        if (!mem::IsCommitted(o)) break;
        if (!Replicated(R32(o + kObjectType))) continue;
        seen[o] = {game::coop::client::OriginalVtable(o), R32(o + 8), R32(o + 0xC), G<uint8_t>(o + kObjectInWorld) != 0};
    }
    for (size_t i = 0; i < g_entries.size();) {
        const Entry& e = g_entries[i];
        if (e.kind != Kind::kObject) {
            ++i;
            continue;
        }
        auto it = seen.find(e.address);
        if (it == seen.end()) {
            Retire(i, wire::kTombLeft, "unlinked");
            continue;
        }
        if (it->second.vtable != e.class_or_gen || it->second.key_a != e.key_a || it->second.key_b != e.key_b) {
            Retire(i, wire::kTombRecycled, "recycled");
            continue;
        }
        if (!it->second.in_world && g_now_ms - e.born_ms > kSweepMs) {
            Retire(i, wire::kTombLeft, "out");
            continue;
        }
        ++i;
    }
    for (const auto& [o, s] : seen)
        if (s.in_world && !EntryAt(o)) Add(Kind::kObject, o, scan ? "scan" : "sweep");
}

}  // namespace

namespace game {
namespace coop {
namespace registry {

void Reset(uint32_t epoch) {
    g_pending_epoch.store(epoch, std::memory_order_release);
    g_reset_pending.store(true, std::memory_order_release);
}

void Frame(uint32_t host_ms) {
    g_now_ms = host_ms;
    const uint32_t session_epoch = Adapter::Get().Session().GetStartEpoch();
    if (g_reset_pending.exchange(false, std::memory_order_acq_rel)) {
        Clear();
        g_epoch = g_pending_epoch.load(std::memory_order_acquire);
    }
    if (session_epoch != g_epoch) {
        // A round the handler did not tell (the session moved on its own).
        Clear();
        g_epoch = session_epoch;
    }
    if (!World::Get().IsHost() || Adapter::Get().Session().GetPhase() != net::coop::Phase::InMission) return;
    if (!g_active) {
        // The scan of the round, in its first frame in the mission.
        g_active = true;
        DiffActors("scan");
        SweepObjects(true);
        g_last_sweep_ms = host_ms;
        uint32_t actors = 0;
        for (const Entry& e : g_entries) actors += e.kind == Kind::kActor;
        LOGI("coop: repl what=netid side=host event=scan epoch=%u actors=%u objects=%zu", g_epoch, actors,
             g_entries.size() - actors);
        return;
    }
    DiffActors("diff");
    if (host_ms - g_last_sweep_ms >= kSweepMs) {
        g_last_sweep_ms = host_ms;
        SweepObjects(false);
        g_tombs.erase(std::remove_if(g_tombs.begin(), g_tombs.end(),
                                     [&](const Tomb& t) { return host_ms - t.ms > kTombKeepMs; }),
                      g_tombs.end());
        static uint32_t sweeps = 0;
        if (net::coop::Verbose() && sweeps++ % 10 == 0) {
            uint32_t actors = 0;
            for (const Entry& e : g_entries) actors += e.kind == Kind::kActor;
            LOGI("coop: repl what=netid side=host event=summary epoch=%u live=%zu actors=%u objects=%zu retired=%u "
                 "quarantined=%zu",
                 g_epoch, g_entries.size(), actors, g_entries.size() - actors, g_retired, g_ids.Quarantined());
        }
    }
}

void NoteDeath(uint32_t actor) {
    if (Entry* e = EntryAt(actor))
        if (e->kind == Kind::kActor) e->died = true;
}

bool Active() { return g_active; }
uint32_t Epoch() { return g_epoch; }

uint16_t RegisterActor(uint32_t actor) {
    if (!g_active || !World::Get().IsHost() || !actor) return 0;
    return Add(Kind::kActor, actor, "spawn");
}

uint16_t NetIdOf(uint32_t address) {
    const Entry* e = EntryAt(address);
    return e ? e->netid : 0;
}

const Entry* Find(uint16_t netid) {
    auto it = g_by_netid.find(netid);
    return it == g_by_netid.end() ? nullptr : &g_entries[it->second];
}

const std::vector<Entry>& Entries() { return g_entries; }

std::vector<Tomb> RecentTombs(uint32_t now_ms, uint32_t window_ms) {
    std::vector<Tomb> out;
    for (const Tomb& t : g_tombs)
        if (now_ms - t.ms <= window_ms) out.push_back(t);
    return out;
}

uint16_t ActorNetIdOf(uint32_t actor) {
    uint16_t lingering = 0;
    uint32_t newest = 0;
    for (const Entry& e : g_entries) {
        if (e.kind != Kind::kActor || e.address != actor) continue;
        if (!e.lingering) return e.netid;
        if (!lingering || int32_t(e.left_ms - newest) > 0) {
            lingering = e.netid;
            newest = e.left_ms;
        }
    }
    if (lingering) return lingering;
    auto it = g_retired_actors.find(actor);
    if (it != g_retired_actors.end() && g_now_ms - it->second.second <= kRetiredActorMs) return it->second.first;
    return 0;
}

const DropScope* CurrentDrop() { return g_drop_scope.dropper ? &g_drop_scope : nullptr; }

void OnLink(uint32_t object) {
    if (!g_active || !World::Get().IsHost() || !object) return;
    if (!Replicated(R32(object + kObjectType))) return;
    const DropScope* drop = CurrentDrop();
    if (!drop) {
        Add(Kind::kObject, object, "link");
        return;
    }
    // A soldier's drop. An item of the pool linked again at the address of
    // an entry that is still there is another item: the old one is retired.
    if (EntryAt(object)) Retire(g_by_address[object], wire::kTombRecycled, "relinked");
    const uint16_t dropper = ActorNetIdOf(drop->dropper);
    const uint8_t ordinal = g_drop_ordinals.Next(dropper ? dropper : 0x10000u | drop->dropper, drop->routine);
    if (!Add(Kind::kObject, object, "drop")) return;
    Entry& e = *EntryAt(object);
    e.def_kind = wire::kDefDrop;
    e.dropper = dropper;
    e.routine = drop->routine;
    e.ordinal = ordinal;
    ++g_drops;
    if (net::coop::Verbose())
        LOGI("coop: repl what=drop side=host netid=%u object=%08X type=%u dropper=%u actor=%08X routine=%u ordinal=%u "
             "pos=%.2f,%.2f,%.2f drops=%u",
             e.netid, object, e.obj_type, dropper, drop->dropper, drop->routine, ordinal,
             G<float>(object + 0xA0), G<float>(object + 0xA4), G<float>(object + 0xA8), g_drops);
}

void OnUnlink(uint32_t object) {
    if (!g_active || !World::Get().IsHost() || !object) return;
    auto it = g_by_address.find(object);
    if (it == g_by_address.end() || g_entries[it->second].kind != Kind::kObject) return;
    Retire(it->second, wire::kTombLeft, "unlink");
}

}  // namespace registry
}  // namespace coop
}  // namespace game

// The link of an object into the world: EAX = the object, [esp+4] = the
// world; it goes in front of world+0x5CB4. `ret 4` (generated/game/
// x86_recomp.49.cpp, 001CE25F). The caller sets +0x13B after it.
X86_EXTERN_FUNC(__imp__sub_001CE1F0);
X86_FUNC(sub_001CE1F0) {
    const uint32_t object = ctx.eax;
    __imp__sub_001CE1F0(ctx, base);
    const X86Context saved = ctx;
    game::coop::registry::OnLink(object);
    // The guest keeps its own drops, numbered the host's way, to bind them.
    if (const auto* drop = game::coop::registry::CurrentDrop())
        if (game::coop::World::Get().IsGuest()) game::coop::repl::NoteGuestDrop(object, drop->dropper, drop->routine);
    ctx = saved;
}

// A dying soldier's drops (the actor's tick, 0x001F0909 and 0x001F0929): the
// weapon, sub_001EA8A0(actor, [+0x308], [+0x30C]), and the other drop,
// sub_001E7090(actor, ...). Both take the actor at [esp+4] and three words
// (`ret 0xC`, generated/game/x86_recomp.52.cpp 001EACBF and
// x86_recomp.51.cpp 001E74A7) and link what they make with sub_001CE1F0.
namespace {
template <void (*Original)(X86Context&, uint8_t*)>
void InDrop(X86Context& ctx, uint8_t* base, uint8_t routine) {
    // The client's soldiers drop only what the host's dropped: the world
    // v2 makes the host's drop again on the guest's copy of the dropper
    // (ReplayDrop). The guest's own roll - the weapon is a chance, the
    // health packs and ammunition follow the soldier's state - is not the
    // host's, and two sets of drops was what the players saw.
    if (game::coop::client::Enabled() && !game::coop::repl::ReplayingDrop() && game::coop::repl::HostDropsOnly()) {
        ctx.esp += 16;  // the return and the three arguments: `ret 0xC`
        return;
    }
    const game::coop::registry::DropScope saved = g_drop_scope;
    g_drop_scope.dropper = R32(ctx.esp + 4);
    g_drop_scope.routine = routine;
    Original(ctx, base);
    g_drop_scope = saved;
}
}  // namespace

X86_EXTERN_FUNC(__imp__sub_001EA8A0);
X86_FUNC(sub_001EA8A0) { InDrop<__imp__sub_001EA8A0>(ctx, base, 1); }

X86_EXTERN_FUNC(__imp__sub_001E7090);
X86_FUNC(sub_001E7090) { InDrop<__imp__sub_001E7090>(ctx, base, 2); }

// The unlink: ESI = the object, one byte argument on the stack; it does
// nothing when +0x13B is clear, lets the body of physics go and clears
// +0x13B. `ret 4` (001CE31E).
X86_EXTERN_FUNC(__imp__sub_001CE270);
X86_FUNC(sub_001CE270) {
    const uint32_t object = ctx.esi;
    const bool linked = object && G<uint8_t>(object + kObjectInWorld) != 0;
    __imp__sub_001CE270(ctx, base);
    if (linked) game::coop::registry::OnUnlink(object);
}
