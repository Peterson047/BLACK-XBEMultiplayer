#pragma once
// The stage 3 of the co-op (docs/COOP-ETAPA3-IA-DANO-GATILHOS.md): the AI of
// the host sees and shoots the guest's pawn, what hurts the pawn hurts the
// guest, and the area triggers of the host are tested against both players.
//
// Host:
//  - A: the hooks of the AI's sensor offer, keep, see and aim at the pawn
//    (BLACK_COOP_PAWN_AI, BLACK_COOP_PAWN_VISION);
//  - B: a bullet, a radial record or a generic damage on the pawn goes to the
//    guest as the reliable event PartnerHurt (24);
//  - D: each area trigger is tested against one player a call, the nearer
//    one, kept while the trigger's own "inside" flag is on
//    (BLACK_COOP_PAWN_TRIGGERS).
// Guest:
//  - B: the host's PartnerHurt goes through the protagonist's own methods
//    (vtable 0x28CFE0: +0x20 the bullet, +0x2C the radial and generic) on
//    the engine's thread, and one explosion felt on both sides hurts once
//    (BLACK_COOP_RADIAL=host|local|dedupe).
//
// The engine's memory is only touched on the engine's thread; the session
// is only asked to queue (its Flush sends).

#include <cstdint>

#include "mp_combat_pure.h"
#include "net/coop_protocol.h"

namespace game {
namespace coop {
namespace combat {

// BLACK_COOP_PAWN_AI=0 turns the pawn's controller and the hooks of the AI
// off (A1-A7); BLACK_COOP_PAWN_VISION=0 the vision hook alone (A7).
bool PawnAiEnabled();
// BLACK_COOP_PAWN_AI=controller: the controller alone, without the hooks A3-A7.
bool PawnAiHooks();
bool PawnVisionEnabled();
// BLACK_COOP_PAWN_TRIGGERS=0 leaves the area triggers to the host's player.
bool PawnTriggersEnabled();

// The host: inside a sight ray of the AI (sub_001D6DD0) the pawn's collider
// is not a wall (A9; Body's hook of sub_001CDDE0 asks).
bool SightRay();

// The host: what hurt the pawn, queued for the guest (the engine's thread).
void SendHurt(const Hurt& hurt);
// The host: the pawn's native tick ran with its controller taken away (A2),
// and a soldier's melee on the pawn was kept from the native routine.
void NotePawnTick();
void NotePawnMelee();
// The host: a soldier fired (sub_001DBD50); counted by its current target.
void NoteSoldierShot(uint32_t soldier);
// The host: a soldier's bullet through the pawn's player capsule (A11),
// before the native impact dispatcher (sub_001D89E0: EAX the shot, ESI the hit).
void ResolvePawnBullet(uint32_t shot, uint32_t hit);

// The host: the test harness of B (BLACK_COOP_TEST_PAWN_HURT), once a frame.
void TestPawnHurt(uint32_t pawn);

// The guest: the host's PartnerHurt (any thread), applied at the top of the
// update of the world (GuestFrame, the engine's thread).
void QueueHurt(const net::coop::Event& event);
void GuestFrame();

// E1. The guest: an object its own physics moved in the frame (from the
// host's pose it was put at to `now`) asks the host for the push; `host` is
// the pose it is put at now. The host: the request (any thread), applied at
// the top of the update of the world (HostFrame, the engine's thread).
void GuestPush(uint16_t netid, uint32_t object, const float host[3], const float now[3]);
void QueuePush(const net::coop::Event& event);
void HostFrame();

// The round: the counters and the memories start again.
void ResetRound();
// The round's summary line (always written).
void LogSummary();

}  // namespace combat
}  // namespace coop
}  // namespace game
