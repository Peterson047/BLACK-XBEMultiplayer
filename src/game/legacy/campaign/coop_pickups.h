#pragma once
// The items of the level are one set, the host's (docs/COOP-CLIENTE.md,
// docs/COOP-REPLICACAO-V2.md 5).
//
// The engine takes an item with `sub_001BED90` (ESI = the item, ECX = the
// manager at [0x002D0D64], [esp+4] = whether it sounds): it marks the item
// taken (obj+0x154) and frees its place; the weapon, the ammunition or the
// health it gives are given by its callers. The one that walks over an item
// is `sub_001EACD0`, the callback of the query of the items around the
// protagonist.
//
// The client asks before it takes: its player over an item the engine would
// take (the kinds 0, 1, 3, 4 of item+0x140) is a request
// (EventType::PickupIntent) and nothing is given yet. The host
// takes the item in its world when it is still there and the partner is
// near it, says so (PickupGranted, before its own take) or says why not
// (PickupRefused), and the client then runs the engine's own pickup on that
// item, which gives what the item gives. That the item is gone on the host
// reaches the client as the taken bit of the world v2 (coop_replication).
// The kind 2 (the candidate of "use": a weapon taken with the button) is
// taken first and asked after, as before; BLACK_COOP_PROBE_PICKUP=1 logs who
// takes it (the caller of sub_001BED90).

#include <cstdint>

#include "net/coop_protocol.h"

namespace game {
namespace coop {
namespace pickups {

// The host: a request of the guest (EventType::PickupIntent), any thread.
void QueueIntent(const net::coop::Event& event);
// The client: the host's answer (PickupGranted, PickupRefused), any thread.
void QueueAnswer(const net::coop::Event& event);
// Once a frame on the engine's thread, at the top of the update of the
// world: the host answers, the client takes what was granted.
void Frame();
void Reset(uint32_t epoch);

// The client, the engine's thread: the host's taken bit does not take this
// item here - the guest's request for it is still unanswered (the grant
// gives it), or it is a weapon or mission item of the level, which each
// player takes for themselves (the kinds 2 and 4 with a key).
bool BlocksTaken(uint32_t item);
// The client: the item, taken through the engine's own routine, giving
// nothing and asking nothing (the host took it).
void TakeSilently(uint32_t item);
// Multiplayer PvP/TDM: silently remove all map-spawned weapons, ammo,
// grenades, and health packs so no world pickups exist during matches.
void PurgeMapPickups();

}  // namespace pickups
}  // namespace coop
}  // namespace game
