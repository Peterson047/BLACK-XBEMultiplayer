#pragma once
// The guest is a client (docs/COOP-CLIENTE.md): it does not simulate the
// world, it shows the host's. This layer turns the simulation of the world
// off on the guest, and keeps what is the guest's own: its protagonist, the
// partner's body, and the presentation (effects, environment, fades, HUD).
//
// The update of the world (`sub_001F1080`) is cut call by call; the list and
// the reasons are in docs/COOP-CLIENTE.md, "Fase 1".
// BLACK_COOP_GUEST_SIM=1 gives the guest its simulation back (comparison).

#include <cstdint>

namespace game {
namespace coop {
namespace client {

// The guest of a session, and the simulation not asked back.
bool Enabled();
// BLACK_COOP_GUEST_SIM=1 in this process. The host reads it too: the
// activations and the signals of its script, which a client does not run,
// are published only for a guest that simulates (run both sides with it).
bool GuestSimulates();

// Inside the update of the world of the guest, with the simulation off.
bool Frozen();

// The scope of one update of the world: while it lives, the objects of the
// world tick no more on the guest (their tick and their sync with the physics
// do nothing) and the calls of the simulation are skipped.
class WorldUpdate {
public:
    WorldUpdate();
    ~WorldUpdate();
    WorldUpdate(const WorldUpdate&) = delete;
    WorldUpdate& operator=(const WorldUpdate&) = delete;

private:
    bool active_ = false;
};

// The object's own vtable: inside the frozen update the objects of the world
// point at copies of theirs, and an identity read there has to read through.
uint32_t OriginalVtable(uint32_t object);

// An event of the old replay (damage, spawn, destruction, signal,
// activation) that the client does not run: counted and dropped.
bool DropsReplay(uint8_t event_type);

}  // namespace client
}  // namespace coop
}  // namespace game
