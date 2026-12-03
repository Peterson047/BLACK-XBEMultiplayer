#pragma once
// The host's actors on the client (docs/COOP-CLIENTE.md, fase 2).
//
// The guest simulates no soldier: its level script does not run, so no
// soldier is born there by itself. A soldier of the host is an entity of the
// network - its identity is the host's key and generation - and the guest
// makes it because the host said so: the host's ScriptSpawn names the object
// of the level script that made it (the same address in the two processes),
// and the guest calls the same native spawner on the same object. The actor
// that comes out takes the host's generation and the host's NetId, and from
// then on the world v2's records of that NetId are its state.

#include <cstdint>

#include "net/coop_protocol.h"

namespace game {
namespace coop {
namespace actors {

// A spawn of the host (EventType::ScriptSpawn), on any thread: it waits for
// the engine's thread.
void QueueSpawn(const net::coop::Event& event);

// A damage of the host (EventType::ActorDamaged), on any thread: the client's
// copy of the actor shows the reaction and the death through the engine's own
// routine, at the top of the next update.
void QueueDamage(const net::coop::Event& event);

// Inside one of the client's own calls of a native spawner: the guard of the
// guest's spawners lets it through.
bool Spawning();

// Once a frame, on the engine's thread, at the top of the update of the
// world: the spawns that came, and the host's state on the actors.
void Frame();

// A new round: the spawns of the old one are dropped.
void Reset(uint32_t epoch);

}  // namespace actors
}  // namespace coop
}  // namespace game
