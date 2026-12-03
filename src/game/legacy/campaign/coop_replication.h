#pragma once
// The world replication v2 (docs/COOP-REPLICACAO-V2.md): the host's writer
// and the guest's reader, binder and clock.
//
// The host, at the end of each update of the world (the engine's thread):
// every 50 ms of its engine time, one snapshot of the world - every actor,
// the tombs of the last half second, the LiveSet once a second and, in the
// room left, the definitions by priority - packed into parts and handed to
// the session, which only queues them (CoopSession::Flush sends).
//
// The guest: the parts land on the thread of the network in the Reader
// (under its lock: the newest wins per NetId and component, the samples of
// the actors go into rings, the host's clock is sampled). At the top of each
// update of the world the engine's thread takes what came, binds the
// definitions to its own objects (the address, a search, the actor's key;
// the ScriptSpawn binds at once), advances the clock it draws at and gives
// coop_actors the pose of each bound actor at host time - 100 ms.
//
// The objects (S4) take the host's pose at the same time (written only while
// they move or when it differs), are let go to the physics as the host's
// were; the destructibles (S5) are made good from the host's stable state
// when an event was lost; the items (S6) are taken and shown as the host's,
// and the guest asks before it takes one (coop_pickups).

#include <cstdint>
#include <vector>

#include "coop_replication_pure.h"
#include "net/coop_replication_wire.h"

namespace game {
namespace coop {
namespace repl {

// A new round (any thread): the Reader starts over at once, the engine's
// state at the next frame.
void Reset(uint32_t epoch);

// The host: at the end of the update of the world.
void HostFrame();

// The guest: at the top of the update of the world, before actors::Frame.
void GuestFrame();

// The guest, the thread of the network: one decoded part (the session
// checked the room and the round).
void OnWorldPart(const net::coop::repl::DecodedPart& part);

// The guest: the v2 stream is being received, so the actors' poses come
// from it and from nothing else (not the legacy snapshot, not the actor
// tick's write).
bool GuestDrivesActors();

// The guest: the actor coop_actors made for a ScriptSpawn of the host, bound
// at once to the host's NetId.
void BindSpawned(uint16_t netid, uint32_t actor);
// The guest: the NetId a local object is bound to, 0 when none.
uint16_t GuestNetIdOf(uint32_t local);
// The guest: the binding goes (the actor was released).
void Unbind(uint16_t netid);
// The guest: the local object bound to a NetId, 0 when none.
uint32_t GuestLocalOf(uint16_t netid);
// The guest, the engine's thread: where the host's actor of this identity
// (the key, the generation, the type of its definition) is in its newest record.
bool HostActorPosition(uint32_t key_a, uint32_t key_b, uint32_t generation, uint16_t type, float pos[3]);

// The guest: one of its own soldiers dropped an item (the link inside the
// soldier's drop routine): it waits for the host's definition of the same
// drop (the dropper's NetId, the routine, the ordinal).
void NoteGuestDrop(uint32_t object, uint32_t dropper, uint8_t routine);
// The guest: a drop the replication is making again (ReplayDrop) is running.
bool ReplayingDrop();
// The guest makes no drop of its own: only the host's, again (on unless
// BLACK_COOP_GUEST_OWN_DROPS=1, the binding of the two sides' own drops).
bool HostDropsOnly();

// The guest: after a replay of an object's damage, the object's own tick
// runs in the next `updates` updates of the world (its pending part, +0x1A8,
// and what a break does after it - the collision of a wall that came down -
// are the tick's). WorldUpdate asks TakeTickOnce for each object.
void TickOnce(uint32_t object, uint32_t updates = 1);
bool TakeTickOnce(uint32_t object);

// The host, the engine's thread: a soldier's weapon fired (sub_001DBD50).
// Its next ActorRec counts the shot and says it is firing.
void NoteActorShot(uint32_t actor);

// The snapshots of this round: the ones the host sent, the distinct ones
// the guest received (the summary's `snapshots`; the guest's never more).
uint32_t SnapshotCount();
// The guest: the host's frame of the moment it draws (0 before a snapshot).
uint32_t GuestHostFrame();

// The guest: one bound actor, as the replication sees it this frame.
struct ActorView {
    uint16_t netid = 0;
    uint32_t actor = 0;               // the guest's actor
    InterpResult pose;                // at the time the guest draws
    net::coop::repl::ActorRec rec{};  // the newest record
    uint32_t host_frame = 0;          // the host's frame of that record
    DeathWatch death;
    bool gone = false;                // a tomb, or absent from two LiveSets
};
// The engine's thread, after GuestFrame: the bound actors.
const std::vector<ActorView>& Actors();
// The local time the guest uses for the death watch (ms).
uint64_t NowMs();

// The end of the session.
void LogSummary();

}  // namespace repl
}  // namespace coop
}  // namespace game
