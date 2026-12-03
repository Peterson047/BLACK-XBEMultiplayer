#pragma once
// The host's registry of the entities of the world v2
// (docs/COOP-REPLICACAO-V2.md, 1): who has which NetId.
//
// The host gives a NetId to each actor of the level and to each object of
// the world of type 3, 4 or 7 - once per round with a scan of the world,
// then at the spawn hooks (ReadSpawnActor), at the link of an object into
// the world (sub_001CE1F0) and, as a safety net, with a diff of the live
// actors every frame. An entity that leaves - the unlink (sub_001CE270), a
// sweep that finds it gone or recycled - retires its NetId: a TombRec for
// the guest, and the index waits in quarantine before it is given again.
//
// Everything here runs on the engine's thread but Reset, which only leaves
// the new round for the next Frame.

#include <cstdint>
#include <vector>

namespace game {
namespace coop {
namespace registry {

enum class Kind : uint8_t { kActor = 1, kObject = 2 };

struct Entry {
    uint16_t netid = 0;
    Kind kind = Kind::kObject;
    uint32_t address = 0;
    uint32_t key_a = 0, key_b = 0;
    // An object's class (its vtable), an actor's generation.
    uint32_t class_or_gen = 0;
    uint16_t obj_type = 0;
    uint32_t born_ms = 0;
    // Moves when the definition changed (an actor's key came after it was
    // registered): the writer sends the definition again.
    uint32_t revision = 0;
    // An actor: the host's damage routine took its life to zero. The engine
    // takes a dead soldier out of the live list at once (a corpse object
    // takes its place), so the entry lingers kDeathLingerMs after it left,
    // with its last pose, for the guest to see it dead in more than one
    // snapshot (the reconciliation of a lost death, spec 4) before its tomb.
    bool died = false;
    bool lingering = false;
    uint32_t left_ms = 0;
    float last_pos[3] = {0, 0, 0};
    // What the guest binds it by (net::coop::repl::DefKind): an actor, an
    // object, an item (type 7) or a soldier's drop.
    uint8_t def_kind = 0;
    // A drop: the soldier that dropped it (its NetId), the routine (1
    // sub_001EA8A0, 2 sub_001E7090) and the ordinal of the link among that
    // soldier's links of that routine.
    uint16_t dropper = 0;
    uint8_t routine = 0, ordinal = 0;
};

struct Tomb {
    uint16_t netid = 0;
    uint8_t reason = 0;  // net::coop::repl::TombReason
    uint32_t ms = 0;     // host engine time
};

// A new round (any thread): the registry starts over at the next Frame.
void Reset(uint32_t epoch);

// The host, once per update of the world, after it: the round, the scan of
// the round, the diff of the actors and, once a second, the sweep. `host_ms`
// is the host's engine time.
void Frame(uint32_t host_ms);

// The round's scan is done: NetIds are being given.
bool Active();
uint32_t Epoch();

// The host's spawn hooks: the NetId of an actor that was just born (0 while
// the registry is not active).
uint16_t RegisterActor(uint32_t actor);

// The NetId of an address, 0 when it has none.
uint16_t NetIdOf(uint32_t address);
const Entry* Find(uint16_t netid);

// The live entries, in no order. The engine's thread only; good until the
// next call into the registry.
const std::vector<Entry>& Entries();
// The tombs of the last `window_ms`.
std::vector<Tomb> RecentTombs(uint32_t now_ms, uint32_t window_ms);

// The host's damage routine killed an actor (World::PublishDamage).
void NoteDeath(uint32_t actor);

// The NetId of an actor's address, the lingering dead ones too.
uint16_t ActorNetIdOf(uint32_t actor);

// The scope of a soldier's drop (the hooks of sub_001EA8A0 and sub_001E7090,
// both sides): the links inside it are that soldier's drops.
struct DropScope {
    uint32_t dropper = 0;  // the actor
    uint8_t routine = 0;   // 1 sub_001EA8A0, 2 sub_001E7090
};
// The scope this thread is in, or nullptr.
const DropScope* CurrentDrop();

// The hooks.
void OnLink(uint32_t object);
void OnUnlink(uint32_t object);

}  // namespace registry
}  // namespace coop
}  // namespace game
