#pragma once
// The pose layer of the partner's body: our own bones written over the pose
// the engine just computed, before the draw takes it.
//
// Where the pose is (out/ghidra/decomp, sub_000925F0, sub_00091EB0,
// sub_00097410, sub_001C6150):
//
//  - the clip (`[actor+0x328]+0x54`) owns two buffers of one 4x4 matrix per
//    bone (0x40 bytes), `clip+0x54` the start of the two and `clip+0x50` the
//    one the last evaluation wrote: `sub_00091EB0` flips it before every
//    `sub_00097410`. The bone count is `clip+0x5E` (short);
//  - the matrices are in the frame of the actor and already multiplied by
//    their parents (row vectors, the row 3 the place);
//  - the skeleton is `[[clip+4]+0x1C] + (short)[clip+8] * 0x10`: the bone
//    count, then 8 byte entries {parent, flags};
//  - the renderer of a character (`sub_001C6150`) hands `[clip+0x50]` to the
//    skinned materials (types 5, 6, 7) by pointer.
//
// The body runs its own animation tick (Body::Animate), so the layer is
// called right after it, on the engine's thread.
//
// Step 1 of the work (the hook point) is diagnostic only, off unless asked:
//
//  - BLACK_COOP_POSE_DUMP=1     the body's skeleton, once: parents, flags and
//                               the place of each bone;
//  - BLACK_COOP_POSE_TEST=<n>[:x|y|z]  turns the bone n and its children back
//                               and forth (45 degrees, the actor's up axis by
//                               default), to see that a write shows up;
//                               `<n>:<axis>:<degrees>` holds a fixed angle;
//  - either one also counts the evaluations of the body's pose that do not
//    come from its own tick, which would overwrite the layer.

#include <cstdint>
#include <memory>

#include "mp_puppet_stance_pure.h"

namespace game {
namespace coop {
namespace pvp::rig { struct NativeUpper; }
namespace pose_layer {

// One body's procedural state. All access, including reset/destruction, belongs
// to the engine thread. A reset forgets guest pointers without dereferencing them.
struct Context {
    struct State;
    std::unique_ptr<State> state;
    Context();
    ~Context();
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    void Reset();
};
void BeginNativeTick(Context& context, uint32_t anim);
void EndNativeTick(Context& context, uint32_t anim);
struct Report {
    uint32_t frames=0, own_writes=0;
    float crouch=0, pitch=0;
    float recoil=0, reload=0, reload_time=0;
    uint32_t shots=0, death_generation=0;
    bool reloading=false, death_active=false, death_held=false;
    float death_elapsed=0;
    bool registered=false;
};
Report Inspect(const Context& context);

// Whether any of the diagnostics or the clips (on unless BLACK_COOP_ANIM=0) is on.
bool Enabled();

// What the body knows of the partner's movement, for the locomotion and the
// aim of the clips.
struct BodyMotion {
    uint32_t gait_flags = 0;
    float speed = 0.0f;             // units a second, the network's
    float move[2] = {0.0f, 0.0f};   // the direction of the movement in the world (x, z)
    bool has_move = false;
    float pitch = 0.0f;             // radians, up positive
    bool crouch = false;            // the partner crouches (the network's flag)
    uint32_t shots = 0;             // the shots shown so far: each new one kicks the recoil
    bool dead = false;              // PvP: one-shot death clip, hold final frame
    uint32_t generation = 0;        // reset the death timeline on respawn
    bool reload = false;            // the partner reloads (the network's flag, bit 3)
    bool throw_grenade = false;     // the partner throws a grenade
};

// Whether the layer gives the body its aim on top of the engine's torso
// (the clips on, with the native upper body): then the engine's own aim
// must stay level, or the pitch is applied twice (measured: -49 degrees of
// pitch folded the body nearly 90 degrees).
bool DrivesAim();

// The body undid this frame's tick (Body::Animate, the NaN of the shot's
// clip) by putting the pose buffers back as they were before it, so the
// buffer holds this layer's own pose of the last frame, not the engine's.
// The layer then keeps its last clean copy of the engine's pose; reading the
// buffer added the aim again every frame and the torso spun while firing.
void PoseRestored(Context& context);
// Engine thread only: neutral native torso, keyed to this load and skeleton.
bool NativeUpperFor(uint32_t skeleton, pvp::rig::NativeUpper* out);

// The shares of the aim (BLACK_COOP_ANIM_AIM) for the stance: the co-op's
// body and the PvP's rig take them from here, so both aim alike.
stance::Tuning Tuning();

// Right after the body's own animation tick, on the engine's thread.
void AfterBodyTick(Context& context, uint32_t actor, uint32_t anim, const BodyMotion& motion);

}  // namespace pose_layer
}  // namespace coop
}  // namespace game
