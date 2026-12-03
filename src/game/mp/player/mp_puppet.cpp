#include "mp_puppet_anim.h"
#include "mp_character_bank.h"
#include "mp_jump.h"
#include "mp_match.h"
#include "mp_match_rig.h"
#include "mp_audio.h"
#include "mp_impact_system.h"
#include "tdm_native_session.h"
#include "sound/spatial.h"
// The partner's body: the actor that stands in for the partner in the
// local world, on both the host and the guest.
//
// The body is made the way the engine makes an actor (`0x001DF340`): it
// comes from the pool of the actor manager and goes into the list of the
// living actors, so each world has one visual actor for its remote player.
//
// The animation is driven by the state that comes over the network:
//
//  - the record at `actor+0x32C` says what the body is doing: standing (1),
//    aiming (13) and the shot (7). The table of the states and the clips
//    they produce is in `.agents/teamwork/coop/anim/STATE_TABLE.md`;
//  - the speed at `actor+0x2D8` says how fast the body is going. The
//    record does not carry the speed, and the clip of the walk is not chosen
//    by the record: it is the anim set's own choice (`0x0017E280`), which
//    asks whether the body is moving (`sub_0017AC80`) and that asks the
//    speed of the actor;
//  - the position and the direction go in with the engine's own calls
//    (`0x001CE660` and `0x001CE600`).
//
// The body has no AI controller, and that is deliberate: a live actor with
// a controller is ticked by the engine, and the tick of an actor that the
// engine did not activate wants a model, a brain and the physics of the
// level. The body has none of those, so the body drives its own animation:
// the state switch (`0x0017F270`), the anim set's own choice (`0x0017E280`)
// and the animation tick (`0x001801B0`) are the three calls the tail of the
// actor's tick makes, and the body makes them itself.
//
// The body is not an object of the level: the pair of the identity stays at
// 0/0, so the level script never gets a handle on it and the matcher of the
// objectives never matches it (LAYOUT.md §2 and §8). The activation is not
// called: it would write the identity and the generation, and the body would
// be an actor of the mission.
//
// The engine's memory is only touched on the engine's thread:
// `CurrentContext()` dereferences a thread local that is null on the thread
// that draws.

#include "mp_puppet.h"
#include "coop_client.h"
#include "mp_combat.h"
#include "mp_mode_manager.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include "core/log.h"
#include "coop_anim_probe.h"
#include "mp_puppet_pose.h"
#include "mp_adapter.h"
#include "mp_world.h"
#include "mp_weapon.h"
#include "mp_world_pure.h"
#include "layout.h"
#include "net/network.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"

using namespace kernel;

namespace game {
namespace coop {
namespace {

// The engine's addresses and offsets. Every one of them is proved in
// .agents/teamwork/coop/LAYOUT.md, section 10 and the section 11 that this
// layer added.

// the actor manager (LAYOUT.md §1)
constexpr uint32_t kActorPool = 0x79A0;       // the pool of the free actors
constexpr uint32_t kActorLiveList = 0x79B0;   // the list of the living actors
constexpr uint32_t kActorListArray = 0x79BC;  // the array of the living actors
constexpr uint32_t kActorCapacity = 0x79B4;   // how many places the list has
constexpr uint32_t kActorUsed = 0x79B8;       // how many of them are in use

// the actor (LAYOUT.md §2 and §10)
constexpr uint32_t kActorKeyA = 0x08;
constexpr uint32_t kActorKeyB = 0x0C;
constexpr uint32_t kActorType = 0xC4;
constexpr uint32_t kActorGroup = 0x388;      // the group (the level) of the actor
constexpr uint32_t kActorHealth = 0x2F0;     // float: the health of the actor
// The ghost's life, put back every frame. A life far above it (1e7) was
// tried against explosions and is not kept: the body's own blend parameters
// read the actor, and the partner standing still went missing on the guest.
constexpr float kGhostLife = 100.0f;
// The radial damage an explosion queued for an actor (the record at +0x1E0,
// its pending byte at +0x201, delivered by the actor's next tick): a car
// that blew up near the body (8400) killed it, the native death took it out
// of the tick and the partner froze. The partner's life is its own
// process's: the guest's copy of the body drops its record every frame, and
// the host's pawn hands its record to the guest as a PartnerHurt (stage 3,
// B) - the same fields `sub_001CE790` reads (0x1CE799-0x1CE812).
constexpr uint32_t kActorRadialRecord = 0x1E0;   // the origin, 16 bytes
constexpr uint32_t kRadialDamage = 0x10;         // float
constexpr uint32_t kRadialRadius = 0x14;         // float
constexpr uint32_t kRadialType = 0x18;
constexpr uint32_t kRadialFlag = 0x1C;
constexpr uint32_t kRadialDelay = 0x20;          // byte: ticks before the delivery
constexpr uint32_t kActorRadialPending = 0x201;  // byte: the record waits
constexpr uint32_t kActorWeapon = 0x29C;     // the weapon of the actor
constexpr uint32_t kActorSpeed = 0x2D8;      // float: the speed, units a second
constexpr uint32_t kActorController = 0x324; // the AI controller
constexpr uint32_t kActorAnim = 0x328;      // the animation controller
constexpr uint32_t kActorRecord = 0x32C;    // the animation state record
constexpr uint32_t kActorDescriptor = 0x320; // the unit of the level
constexpr uint32_t kActorMeshMask = 0x368;  // the meshes of the unit that are drawn, 64 bits
constexpr uint32_t kActorModel = 0xB4;       // the model of the actor
constexpr uint32_t kActorTeam = 0x39C;       // the faction of the actor
constexpr uint32_t kActorAiSlot = 0x378;     // the place of the actor in the table of the AI
constexpr uint32_t kActorState = 0x384;     // 0 alive, 1 recycled, 2 dead

// the animation controller (LAYOUT.md §10)
constexpr uint32_t kAnimSet = 0x50;    // the anim set of the character type
constexpr uint32_t kAnimClip = 0x54;   // the clip that plays
constexpr uint32_t kClipParams = 0x98C;  // the parameters of the blend trees of the clip
constexpr uint32_t kAnimSize = 0x240;  // the size of one controller
constexpr uint32_t kAnimSlot = 0xAC;   // the slot the controller claims in the table
constexpr uint32_t kAnimSlotOther = 0xB0;  // the other slot of the controller
// The blocks of the bone matrices: the controller holds eight pointers, and
// the engine's constructor gives the first five a block of their own.
constexpr uint32_t kAnimBones = 0x30;      // the first of the eight pointers
constexpr int kAnimBoneBlocks = 5;         // how many of them the engine gives
constexpr uint32_t kAnimBoneSize = 0xA0;    // two matrices and room to spare
// the table of the anim controllers: the slots, the count of them and the
// "current controller" of the anim set
constexpr uint32_t kAnimTable = 0x002D12C8;
constexpr uint32_t kAnimTableArray = 0x900;    // the array of the controllers in the slots
constexpr uint32_t kAnimTableCurrent = 0x8F8;  // the slot of the current controller
constexpr uint32_t kAnimTableOther = 0x910;    // the other controller of the anim set
// the anim set: the table of its clips
constexpr uint32_t kAnimSetClipTable = 0x0C;
// the clip: the anim set it belongs to, and the size of one
constexpr uint32_t kClipAnimSet = 0x04;
// The size of one clip. The engine's clip is 0x9D0 bytes: that is the
// stride of the engine's own pool of clips (`imul ecx, ecx, 0x9D0`,
// x86_recomp.39.cpp:17412) and the size the constructor of the animation
// controller asks for (`mov edi, 0x9D0`, x86_recomp.39.cpp:23276). The clip
// is not a small record: it holds the twelve matrices of the pose
// (`sub_000925F0`, x86_recomp.14.cpp:23408-23420), the table of the tracks
// of the clip (`sub_00096830`, x86_recomp.15.cpp:9656) and the state of the
// blend at +0x950..+0x9C8 (`sub_00097910`, x86_recomp.15.cpp:12731
// onwards), so a clip that is smaller makes the engine write over the
// memory that follows it.
constexpr uint32_t kClipSize = 0x9D0;
// the AI controller (LAYOUT.md §4)
constexpr uint32_t kAiActor = 0x8C;  // the actor of the controller
constexpr uint32_t kAiMode = 0x90;   // the mode of the hit state
constexpr uint32_t kAiBrain = 0x280; // the index of the brain, -1 is none
constexpr uint32_t kAiWalking = 0x4A;       // set: the anim set picks the walk (sub_0017FDF0)
constexpr uint32_t kAiWalkStraight = 0x20;  // non-zero: the plain walk, not a variant by direction
// the hysteresis of the walk of the body, in units a second and frames
constexpr float kWalkEnter = 0.6f;
constexpr float kWalkLeave = 0.25f;
constexpr uint32_t kWalkLeaveFrames = 8;
// The size of the controller. The body writes three fields of it, but the
// block is handed to the native code: the actor carries it at `actor+0x324`
// while the body animates, and the choice of the anim set reads it there. A
// native controller is 0x1FE0 bytes - the stride of the engine's own table
// of controllers (`ai_manager + 0x2B00`, 16 slots, LAYOUT.md §4) - and the
// decision of the AI reads it at `+0x1DB0` (`sub_001E5EF0`,
// x86_recomp.51.cpp:14825). A block smaller than that is read past its end,
// the same way the clip was.
constexpr uint32_t kAiSize = 0x1FE0;
// The pawn's permanent controller (stage 3, A1): its vtable is a block of
// the guest's memory whose entries are native functions that only return -
// `sub_001BD2F0` is a `ret`, and `+0x10` (the notification of four
// arguments, 0x1DFA34, 0x1ED5A6, 0x1EDAE4) is `sub_001F2250`, a `ret 0x10`.
// Both are entries of the dispatch: the gadgets inside other functions
// (0x1CC923) are not, and an indirect call to them traps.
constexpr uint32_t kStubVtableSize = 0x80;
constexpr uint32_t kGadgetRet = 0x001BD2F0;
constexpr uint32_t kGadgetRet10 = 0x001F2250;

// the animation state record (LAYOUT.md §10)
constexpr uint32_t kRecordState = 0x00;  // dword
constexpr uint32_t kRecordP04 = 0x04;    // dword
constexpr uint32_t kRecordP08 = 0x08;    // float
constexpr uint32_t kRecordP0C = 0x0C;    // dword
constexpr uint32_t kRecordP10 = 0x10;    // byte

// the states of the record (STATE_TABLE.md §2)
constexpr uint32_t kStateStand = 1;  // the standing poses
constexpr uint32_t kStateShot = 7;   // the shot
constexpr uint32_t kStateAim = 13;   // the aim, the pitch in the +0x08
constexpr uint32_t kStateGrenade = 14;  // native grenade throw animation (loc_0017F4B5)

// the type of the body: a soldier (the player of the process is 2)
constexpr uint32_t kTypeSoldier = 1;

// the engine's own calls (LAYOUT.md section 11)
constexpr uint32_t kPoolPop = 0x001C4A90;    // one actor out of the pool
constexpr uint32_t kListAdd = 0x001B6770;    // one actor into the living list
constexpr uint32_t kRelease = 0x001DA1A0;    // the actor goes back to the pool
constexpr uint32_t kAnimConstruct = 0x0017EAE0;  // the constructor of the controller
constexpr uint32_t kAnimAttach = 0x0017E420; // the animation controller
constexpr uint32_t kRenderRegister = 0x000C4240;  // surgical render registration
constexpr uint32_t kBoundingSphere = 0x00015930;  // the bounding sphere of an actor, in the world
constexpr uint32_t kSkinnedBasis = 0x001D6410;  // the basis of the skinning of an actor
constexpr uint32_t kStateSwitch = 0x0017F270;  // the record -> the clip
// The start of a clip by its name: EAX and EDI the controller, the name (13
// bytes) on the stack (`src/game/coop_anim_probe.cpp`).
constexpr uint32_t kStartClip = 0x0017E130;
// The clip the soldiers of the body's type stand in (measured with the anim
// probe: `TM_AR_S_001`, 682 frames, the idle of every standing soldier).
constexpr char kStandClip[16] = "SH_AR_S_001";
constexpr uint32_t kAnimChoice = 0x0017E280;   // the anim set's own choice
constexpr uint32_t kAnimTick = 0x001801B0;     // the animation tick

// the shot: how long the state 7 is held. The host says how long in the
// event; this is the length of the flash of the muzzle, the same number the
// Deathmatch uses.
constexpr float kShotSeconds = 0.12f;

// the player's own trigger
constexpr uint32_t kPlayerFireRequest = 0x32C;
// the weapon's own state: 1 is ready
constexpr uint32_t kWeaponState = 0xD8;

// the eye of a character is this far above its feet
constexpr float kEyeHeight = 1.70f;
// the chest of a character is this far above its feet: it is what a camera
// looks at when it looks at a person
constexpr float kChestHeight = 1.25f;
// the controller of the player: the yaw and the pitch, in degrees, the yaw
// to the left and the pitch down
constexpr uint32_t kControllerYaw = 0x18;
constexpr uint32_t kControllerPitch = 0x1C;
// the global table of the anim controllers has sixteen entries
constexpr uint32_t kAnimSlotCount = 16;
// the fastest a character of the game goes, in units a second. The speed of
// the body is bounded by it: the anim set reads the speed to choose the
// clip of the walk, and a speed that came from a position that jumped would
// choose a clip that no character can play.
constexpr float kMaxSpeed = 20.0f;
constexpr float kEyeHeightCrouched = 1.10f;
// the flags of the state of a player (network.h)
constexpr uint32_t kFlagCrouching = 1 << 2;
constexpr uint32_t kFlagReloading = 1 << 3;  // the weapon's state 4, 5, 6 or 8 (multiplayer.cpp)
constexpr uint32_t kFlagAiming = 1 << 1;
constexpr uint32_t kFlagFiring = 1 << 0;

// The scratch of the engine: the position and the direction go into the
// guest's memory, because the engine reads them with movaps.
uint32_t Scratch() {
    static uint32_t scratch = mem::AllocSystem(0x80, 16);  // +0x40: the name of a clip
    return scratch;
}

// The body is on unless the environment says otherwise. It is a switch
// for the gate: with the body off the two copies of the level are the same
// without it, and the difference in the log says what the body did.
bool Enabled() {
    static const bool on = [] {
        const char* value = std::getenv("BLACK_COOP_BODY");
        return value == nullptr || value[0] != '0';
    }();
    return on;
}

// The frame time of the game, in seconds.
float FrameTime() {
    const float dt = G<float>(R32(layout::kWorld) + layout::kTimerDt);
    if (dt > 0.0f && dt < 1.0f) return dt;
    const float fallback = G<float>(layout::kGameFrameTime);
    return (fallback > 0.0f && fallback < 1.0f) ? fallback : 1.0f / 60.0f;
}

// How many actors the manager holds as living, and the place of the body in
// the array of that list. The count is the one the engine's walks use, and
// includes the visual body on either peer.
uint32_t LiveCount(uint32_t manager) {
    if (!manager) return 0;
    return R32(manager + kActorUsed);
}

int LiveSlot(uint32_t manager, uint32_t actor) {
    if (!manager || !actor) return -1;
    const uint32_t array = R32(manager + kActorListArray);
    if (!array) return -1;
    uint32_t capacity = R32(manager + kActorCapacity);
    if (capacity > 64) capacity = 64;
    for (uint32_t i = 0; i < capacity; i++) {
        if (R32(array + i * 4) == actor) return static_cast<int>(i);
    }
    return -1;
}

// Whether the attach of the body's animation controller is running: its
// clip takes its memory from sub_00093F50, and the body gives it its own.
bool g_body_attaching = false;

// The collider of an actor, out of the engine's pool of twenty.
//
// sub_000DF400 takes the owner of the pool in EBX and the actor on the
// stack (`ret 0x04`); it takes the first record whose in-use byte is clear
// and fills it for the actor. It does not check that one is clear: with
// the pool full it fills the null page, so the in-use bytes are read first.
constexpr uint32_t kColliderPool = 0x002D45F4;
constexpr uint32_t kColliderInUse = 0x2960;
constexpr uint32_t kColliderCount = 20;
constexpr uint32_t kColliderTake = 0x000DF400;

bool TakeCollider(X86Context& ctx, uint32_t actor) {
    const uint32_t pool = R32(kColliderPool);
    if (!pool) return false;
    bool room = false;
    for (uint32_t i = 0; i < kColliderCount && !room; ++i) {
        room = G<uint8_t>(pool + kColliderInUse + i) == 0;
    }
    if (!room) return false;
    ctx.ebx = pool;
    CallGuest(ctx, kColliderTake, {actor});
    return R32(actor + kActorModel) != 0;
}

}  // namespace

Body& Body::Get() {
    static Body instance;
    return instance;
}

std::unique_ptr<Body> Body::MakeNativeBody() {
    if (!game::tdm::native_session::Enabled() || !Current()) return {};
    auto body = std::unique_ptr<Body>(new Body);
    body->native_body_ = true;
    return body;
}

std::unique_ptr<Body> Body::MakeRemote(uint8_t player_id) {
    if (player_id >= net::kMaxPlayers || !Current()) return {};
    auto body = std::unique_ptr<Body>(new Body);
    body->native_body_ = false;
    body->remote_id_ = player_id;
    return body;
}

uint8_t Body::RemoteId() const {
    if (remote_id_ != 0xFF) return remote_id_;
    return net::NetworkManager::Get().GetLocalPlayerId() == 0 ? 1 : 0;
}

bool Body::PawnHere() const { return !IsRemoteProxy() && IsPawn(); }

// One more remote player's body, once a frame on the engine's thread. The
// subset of Frame() that shows a player: no template, no test harness, no
// pawn, no audio or muzzle effects of its own.
void Body::FrameRemote() {
    if (!IsRemoteProxy() || !Current() || !Enabled()) return;
    const uint32_t frame = R32(layout::coop::kFrameCount);
    if (have_frame_ && frame == last_frame_) return;
    last_frame_ = frame;
    have_frame_ = true;
    // A guest makes its bodies out of the host's mould.
    if (!host_template_.valid && Get().host_template_.valid) host_template_ = Get().host_template_;

    fresh_remote_shot_ = false;
    have_shot_geometry_ = false;
    uint32_t partner_weapon = 0;
    net::PlayerSample remote;
    if (net::NetworkManager::Get().GetPlayerState(remote_id_, &remote) && remote.has_state) {
        // Reset previous position tracking when player life generation changes to
        // prevent spurious walk animation acceleration (20 m/s) on nearby respawns.
        const uint32_t current_life = pvp::Enabled() ? pvp::Generation(remote_id_) : 0;
        if (current_life != pvp_life_) {
            pvp_life_ = current_life;
            remote_have_prev_ = false;
            remote_speed_ = 0.0f;
            remote_elapsed_ = 0.0f;
        }

        // The speed from the feet, the way the host measures the partner's
        // (World::UpdateGuestPose): the state carries no speed of its own.
        remote_elapsed_ += std::max(0.0f, FrameTime());
        if (remote_have_prev_) {
            const float dx = remote.state.pos[0] - remote_prev_[0];
            const float dz = remote.state.pos[2] - remote_prev_[2];
            const float distance = std::sqrt(dx * dx + dz * dz);
            if (distance > 0.0001f) {
                remote_speed_ = distance > 6.0f ? 0.0f
                    : std::min(20.0f, distance / std::clamp(remote_elapsed_, 1.0f / 120.0f, 0.1f));
                remote_elapsed_ = 0.0f;
            }
        }
        if (remote_elapsed_ > 0.12f) remote_speed_ = 0.0f;
        std::copy_n(remote.state.pos, 3, remote_prev_);
        remote_have_prev_ = true;
        partner_weapon = remote.state.weapon_id;
        fresh_remote_shot_ = remote.shot_sequence && remote.shot_sequence != seen_shot_sequence_ && remote.just_fired;
        seen_shot_sequence_ = remote.shot_sequence;
        if (remote.just_fired) {
            have_shot_geometry_ = true;
            std::copy_n(remote.shot_origin, 3, remote_origin_);
            std::copy_n(remote.shot_direction, 3, remote_direction_);
        }
    }

    if (!Partner().valid) return;
    if (!actor_ && game::coop::World::Get().BornThisFrame()) return;
    // A remote player's corpse waits for the next life before a new body.
    if (!actor_ && corpse_) {
        if (pvp::Enabled() && pvp::Generation(RemoteId()) == corpse_life_) return;
        ReleaseCorpse();
    }
    if (!actor_ && !Create()) return;
    flash_left_.store(std::max(0.0f, flash_left_.load(std::memory_order_relaxed) - FrameTime()),
                      std::memory_order_relaxed);
    if (pvp::Enabled()) {
        EnsureRemoteWeaponBanks();
        BindRemoteGun(partner_weapon, WeaponEntryFromWire(partner_weapon));
    }
    Update();
    if (!actor_) return;
    Animate();
    PlaceGun();
    PlaceHead();
    // Remote bodies now also draw muzzle flash and play shot audio,
    // previously only the singleton (partner) did because of a PvP-era guard.
    if (flash_actor_ && gun_node_ && gun_placed_) {
        // The native muzzle transform (vfunc +4C, 1CCFA0) is the hand's
        // locator (1C6060) shifted to the barrel by the weapon definition's
        // +80 vector. 1C6060 gives the locator node ([anim+0x30]+0x40) only
        // when the controller's skeleton names the hand ([anim+0x50]+0x38
        // >= 0); otherwise it gives the actor's own matrix (+0xD0, the
        // feet), and the partner's flash was drawn at the model's origin.
        // The hand is the node PlaceGun just put in the body's real pose
        // (the gun hangs from it), so the flash starts from that matrix.
        std::memcpy(HostPtr(flash_actor_ + 0x110), HostPtr(gun_node_ + 0x40), 0x40);
        const uint32_t definition = gun_entry_ ? R32(gun_entry_ + 8) : 0;
        if (definition) {
            for (int j = 0; j < 3; ++j) {
                float offset = 0.0f;
                for (int i = 0; i < 3; ++i)
                    offset += G<float>(definition + 0x80 + i * 4) *
                                G<float>(flash_actor_ + 0x110 + i * 16 + j * 4);
                if (std::isfinite(offset)) G<float>(flash_actor_ + 0x140 + j * 4) += offset;
            }
        }
        // The draw keeps a pointer to this matrix (sub_001C5490 hands
        // &flash+0x110 to the draw list, sub_0015A820) and reads it as a
        // 4x4: the fourth column has to be 0,0,0,1, or the place of the row
        // +0x140 is lost and the flash is drawn at the feet. 1CCFA0 writes
        // the three columns only.
        for (int row = 0; row < 4; ++row) G<float>(flash_actor_ + 0x110 + row * 16 + 12) = row == 3 ? 1.0f : 0.0f;
        std::memcpy(HostPtr(flash_actor_ + 0x2C8), HostPtr(actor_ + 0x2C8), 0x40);
        // The draw of the flash places its meshes with the actor's world
        // matrix (+0x70 rows, +0xA0 place), not with +0x110: with that matrix
        // empty the flash was drawn between the feet. The muzzle's matrix
        // goes where the draw reads it.
        std::memcpy(HostPtr(flash_actor_ + 0x70), HostPtr(flash_actor_ + 0x110), 0x40);
        W32(flash_actor_ + 0x35C, R32(actor_ + 0x35C));
    }
    // Fire audio for this body's shooter (previously gated solely on the
    // singleton's effects_pending_). The per-body pvp_audio context was
    // already set up in TickRemoteAudio by RemoteId().
    if (effects_pending_) TickRemoteAudio(true);
    if (effects_pending_) {
        effects_pending_ = false;
        PlayMuzzleEffects();
        PlayShotEffects();
    }
    {   // the walk's clip has to advance (BLACK_COOP_PROBE_WALK=1)
        light_frame_ = frame;
        LightBody(actor_);
    }
}

bool Body::DetachedNativeBody() const {
    if (!native_body_ || !Current()) return false;
    const auto report=pose_layer::Inspect(pose_context_);
    return !actor_ && !report.registered && !report.frames && !report.own_writes &&
           !report.death_active && !report.reloading && report.recoil==0 && report.reload==0;
}

bool Body::TickNativeBody(const NativePose& pose) {
    if (!native_body_ || !game::tdm::native_session::Enabled() || !Current() ||
        !std::isfinite(pose.yaw)) return false;
    for (float value : pose.position) if (!std::isfinite(value)) return false;
    std::copy_n(pose.position, 3, explicit_probe_pose_.position);
    explicit_probe_pose_.yaw = pose.yaw;
    explicit_probe_pose_.valid = true;
    explicit_probe_pose_.source = "native_probe";
    if (!actor_ && !Create()) return false;
    Update();
    if (!actor_) return false;
    Animate();
    if (pose.procedural) pose_layer::AfterBodyTick(pose_context_, actor_, anim_, pose.motion);
    WriteTransform();
    const uint32_t frame = R32(layout::coop::kFrameCount);
    if (frame - light_frame_ >= 15) { light_frame_ = frame; LightBody(actor_); }
    return Alive();
}

// The events of the world. The only one the body cares about is the shot:
// the flag of the shooting of the player's state is a level trigger (the
// timer of the muzzle flash, sampled at 30 Hz) and the guest can miss a
// shot with it.
bool Body::ApplyEvent(const net::coop::Event& event) {
    if (event.state.event_type == static_cast<uint8_t>(net::coop::EventType::BodyTemplate)) {
        Template mould;
        mould.animset = event.state.extra;
        mould.unit = event.state.native_a;
        mould.slot = event.state.event_id;
        mould.mesh_mask[0] = event.state.activation.arg6;
        mould.mesh_mask[1] = event.state.activation.arg7;
        mould.clip_table = event.state.hit_state;
        mould.resource = event.state.native_b;
        mould.valid = true;
        host_template_ = mould;
        LOGI("coop: body what=template side=guest animset=%08X unit=%08X slot=%u mask=%08X/%08X", mould.animset,
             mould.unit, mould.slot, mould.mesh_mask[0], mould.mesh_mask[1]);
        return true;
    }
    if (event.state.event_type == static_cast<uint8_t>(net::coop::EventType::GrenadeThrow)) {
        TriggerGrenadeThrow();
        return true;
    }
    if (event.state.event_type != static_cast<uint8_t>(net::coop::EventType::Shot)) return false;
    shots_++;
    pending_shot_events_.fetch_add(1, std::memory_order_relaxed);
    bool valid_geom = true;
    float dir_len2 = 0.0f;
    for (int i = 0; i < 3; ++i) {
        valid_geom &= std::isfinite(event.state.pos[i]) && std::isfinite(event.state.dir[i]);
        dir_len2 += event.state.dir[i] * event.state.dir[i];
    }
    if (valid_geom && dir_len2 > 0.25f) {
        std::copy_n(event.state.pos, 3, remote_origin_);
        std::copy_n(event.state.dir, 3, remote_direction_);
        have_shot_geometry_ = true;
    }
    // The shot that arrives before the body exists is kept: the body plays
    // it as soon as it is there (the world does the same with an activation
    // that arrives before its actor).
    shot_left_.store(event.state.value > 0.0f ? event.state.value : kShotSeconds,
                     std::memory_order_relaxed);
    // A line per shot of the host: only in the verbose log (the gate turns
    // it on and checks that the shots crossed).
    if (net::coop::Verbose())
        LOGI("%s", FormatLog("body", {{"what", "shot"},
                                      {"event", "shot"},
                                      {"seq", std::to_string(event.state.event_seq)},
                                      {"seconds", LogNumber(shot_left_.load(std::memory_order_relaxed))}})
                       .c_str());
    return true;
}

// Each peer animates the body of its remote player. The host also publishes
// its confirmed local shots for the guest's body.
void Body::Frame() {
    if (!Current()) return;  // the engine's memory is only touched here
    if (!Enabled()) return;
    const net::NetMode mode = net::NetworkManager::Get().GetMode();
    // A dedicated host is nobody: its slot 0 has no body on the guests.
    if (mode == net::NetMode::Client && net::NetworkManager::Get().HostIsDedicated()) return;
    if (mode != net::NetMode::Host && mode != net::NetMode::Client) return;

    WatchProtagonist();

    // once a frame: the body is driven from the frame loop and from the
    // actor's tick, and the two are the same frame
    const uint32_t frame = R32(layout::coop::kFrameCount);
    if (have_frame_ && frame == last_frame_) return;
    last_frame_ = frame;
    have_frame_ = true;
    TickRemoteAudio(false);

    if (mode == net::NetMode::Host) {
        PublishTemplate();
        PublishLocalShot();
        TestFire();
        // The guest's shots wait for the host's engine thread. The tick of
        // an actor runs them too, but with no actor ticking they waited
        // forever: once a frame here as well.
        X86Context& hits_ctx = CurrentContext();
        const X86Context saved = hits_ctx;
        game::coop::World::Get().ProcessGuestHits();
        hits_ctx = saved;
    }
    TestWarp(frame, mode == net::NetMode::Client);

    if (!Partner().valid) return;
    // not in a frame a soldier was made again in (World::BornThisFrame)
    if (!actor_ && game::coop::World::Get().BornThisFrame()) return;
    // A remote player's corpse waits for the next life before a new body.
    if (!actor_ && corpse_) {
        if (pvp::Enabled() && pvp::Generation(RemoteId()) == corpse_life_) return;
        ReleaseCorpse();
    }
    if (!actor_ && !Create()) return;
    flash_left_.store(std::max(0.0f, flash_left_.load(std::memory_order_relaxed) - FrameTime()),
                      std::memory_order_relaxed);
    fresh_remote_shot_ = false;
    uint32_t partner_weapon = 0;
    {
        // The partner is the other one of the two players: the guest (1) on
        // the host, the host (0) on the guest. One copy, under the lock of
        // the transport, without the strings of the list of the players.
        auto& network = net::NetworkManager::Get();
        const uint8_t partner = network.GetLocalPlayerId() == 0 ? 1 : 0;
        net::PlayerSample remote;
        if (network.GetPlayerState(partner, &remote) && remote.has_state) {
            partner_weapon = remote.state.weapon_id;
            fresh_remote_shot_ = remote.shot_sequence && remote.shot_sequence != seen_shot_sequence_ && remote.just_fired;
            seen_shot_sequence_ = remote.shot_sequence;
            if (remote.just_fired) {
                have_shot_geometry_ = true;
                std::copy_n(remote.shot_origin, 3, remote_origin_);
                std::copy_n(remote.shot_direction, 3, remote_direction_);
            }
        }
    }
    if(pvp::Enabled()||game::tdm::native_session::Enabled())EnsureRemoteWeaponBanks();
    const uint32_t desired_entry = WeaponEntryFromWire(partner_weapon);
    // The gun in the partner's hands. A soldier's gun is not drawn from its
    // weapon object: the activation (`sub_001DA4F0`) puts the "AI gun model"
    // on the hand. `sub_001C58F0(actor)` sets up the attachments of the
    // locators of the bones (`J_B_Hand_Loc`...) and `sub_001C5CD0(key_a,
    // key_b)` (EBX = the actor) finds the model of the gun from the key of the
    // weapon and puts it in the first attachment (`[actor+0x258]+0xC`); both
    // turn on `actor+0x3A5`, and the draw of the character (`sub_001C6110`)
    // draws the attachments. The body takes the remote equipped gun's
    // catalogue key, with a soldier's gun as the initial fallback. The actor's
    // weapon (+0x29C) stays empty, so the body's states are its own.
    if (actor_ && !gun_given_ && !pvp::Enabled()) {
        const uint32_t manager = R32(layout::coop::kActorManager);
        const uint32_t list = manager ? R32(manager + layout::coop::kActorList) : 0;
        // Co-op keeps its original soldier fallback; PvP binds exact models below.
        const uint32_t passes = 16;
        for (uint32_t i = 0; i < passes && !gun_given_; ++i) {
            uint32_t weapon = 0;
            if (i < 16) {
                const uint32_t a = list ? R32(list + i * 4) : 0;
                if (!a || a == actor_ || R32(a) != layout::coop::kActorVtable || R32(a + kActorType) != kTypeSoldier)
                    continue;
                // a soldier of the same character type, so the locators match
                if (R32(a + 0x320) != R32(actor_ + 0x320)) continue;
                weapon = R32(a + kActorWeapon);
            }
            const uint32_t entry = desired_entry ? desired_entry : (weapon ? R32(weapon + 0xE8) : 0);
            if (!entry) continue;
            const uint32_t key_a = R32(entry), key_b = R32(entry + 4);
            if (!key_a && !key_b) continue;
            gun_given_ = true;
            gun_entry_ = entry;
            requested_gun_ = partner_weapon;
            // The attachments as the activation sets them up: each one hangs
            // from the node of its locator in the animation of the actor,
            // `*([actor+0x328] + 0x30 + i*4)`. The body is never activated, so
            // its attachments had no node and nothing could be drawn there.
            const uint32_t animation = R32(actor_ + 0x328);
            for (uint32_t k = 0; k < 8 && animation; ++k) {
                const uint32_t at = R32(actor_ + 0x258 + k * 4);
                if (!at) continue;
                W32(at + 0xC, 0);
                W32(at + 0x10, 0);
                W32(at + 0x14, 0);
                W32(at + 8, R32(animation + 0x30 + k * 4));
                G<uint8_t>(at + 0x18) = 0;
                G<uint8_t>(at + 0x19) = 0;
                G<uint8_t>(at + 0x1A) = 1;
            }
            X86Context& ctx = CurrentContext();
            const X86Context saved = ctx;
            CallGuest(ctx, 0x001C58F0, {actor_});
            ctx = saved;
            ctx.ebx = actor_;
            CallGuest(ctx, 0x001C5CD0, {key_a, key_b});
            ctx = saved;
            const uint32_t first = R32(actor_ + 0x258);
            if (first && !R32(first + 0xC) && desired_entry && weapon) {
                const uint32_t fallback = R32(weapon + 0xE8);
                if (fallback) {
                    ctx.ebx = actor_;
                    CallGuest(ctx, 0x001C5CD0, {R32(fallback), R32(fallback + 4)});
                    ctx = saved;
                }
            }
            gun_given_ = first && R32(first + 0xC);
            gun_node_ = first ? R32(first + 8) : 0;
            LOGI("%s", FormatLog("body", {{"what", "gun"},
                                          {"key", std::to_string(key_a) + "/" + std::to_string(key_b)},
                                          {"drawn", std::to_string(G<uint8_t>(actor_ + 0x3A5))},
                                          {"model", std::to_string(R32(R32(actor_ + 0x258) + 0xC))},
                                          {"node", std::to_string(R32(R32(actor_ + 0x258) + 8))}})
                           .c_str());
        }
    }
    if((pvp::Enabled()||game::tdm::native_session::Enabled())&&actor_&&desired_entry&&requested_gun_!=partner_weapon)
        BindRemoteGun(partner_weapon, desired_entry);
    if (!pvp::Enabled() && gun_given_ && desired_entry && requested_gun_ != partner_weapon) {
        // The native lookup leaves the previous attachment untouched when an
        // AI model is absent (sub_001C5CD0, 0x001C5D11/0x001C5D6D).
        X86Context& ctx = CurrentContext();
        const X86Context saved = ctx;
        ctx.ebx = actor_;
        CallGuest(ctx, 0x001C5CD0, {R32(desired_entry), R32(desired_entry + 4)});
        ctx = saved;
        requested_gun_ = partner_weapon;
        // Sound follows the equipped weapon even when its AI model is missing.
        gun_entry_ = desired_entry;
        LOGI("coop: body what=gun_change weapon_id=%u key=%08X/%08X model=%08X",
             partner_weapon, R32(desired_entry), R32(desired_entry + 4),
             R32(R32(actor_ + 0x258) + 0xC));
    }
    Update();
    Animate();
    PlaceGun();
    PlaceHead();
    if (flash_actor_ && gun_node_ && gun_placed_) {
        // The native muzzle transform (vfunc +4C, 1CCFA0) is the hand's
        // locator (1C6060) shifted to the barrel by the weapon definition's
        // +80 vector. 1C6060 gives the locator node ([anim+0x30]+0x40) only
        // when the controller's skeleton names the hand ([anim+0x50]+0x38
        // >= 0); otherwise it gives the actor's own matrix (+0xD0, the
        // feet), and the partner's flash was drawn at the model's origin.
        // The hand is the node PlaceGun just put in the body's real pose
        // (the gun hangs from it), so the flash starts from that matrix.
        std::memcpy(HostPtr(flash_actor_ + 0x110), HostPtr(gun_node_ + 0x40), 0x40);
        const uint32_t definition = gun_entry_ ? R32(gun_entry_ + 8) : 0;
        if (definition) {
            for (int j = 0; j < 3; ++j) {
                float offset = 0.0f;
                for (int i = 0; i < 3; ++i)
                    offset += G<float>(definition + 0x80 + i * 4) *
                              G<float>(flash_actor_ + 0x110 + i * 16 + j * 4);
                if (std::isfinite(offset)) G<float>(flash_actor_ + 0x140 + j * 4) += offset;
            }
        }
        // The draw keeps a pointer to this matrix (sub_001C5490 hands
        // &flash+0x110 to the draw list, sub_0015A820) and reads it as a
        // 4x4: the fourth column has to be 0,0,0,1, or the place of the row
        // +0x140 is lost and the flash is drawn at the feet. 1CCFA0 writes
        // the three columns only.
        for (int row = 0; row < 4; ++row) G<float>(flash_actor_ + 0x110 + row * 16 + 12) = row == 3 ? 1.0f : 0.0f;
        std::memcpy(HostPtr(flash_actor_ + 0x2C8), HostPtr(actor_ + 0x2C8), 0x40);
        // The draw of the flash places its meshes with the actor's world
        // matrix (+0x70 rows, +0xA0 place), not with +0x110: with that matrix
        // empty the flash was drawn between the feet. The muzzle's matrix
        // goes where the draw reads it.
        std::memcpy(HostPtr(flash_actor_ + 0x70), HostPtr(flash_actor_ + 0x110), 0x40);
        W32(flash_actor_ + 0x35C, R32(actor_ + 0x35C));
        static uint32_t debug_flash = 0;
        static const bool isolate = dev::Env("BLACK_COOP_TEST_ISOLATE_BODY") != nullptr;
        if (isolate && ++debug_flash % 120 == 0)
            LOGI("coop: muzzle_compare gun=%.3f,%.3f,%.3f flash=%.3f,%.3f,%.3f gunbasis=%.3f,%.3f,%.3f/%.3f,%.3f,%.3f/%.3f,%.3f,%.3f",
                 G<float>(gun_node_+0x70),G<float>(gun_node_+0x74),G<float>(gun_node_+0x78),
                 G<float>(flash_actor_+0x140),G<float>(flash_actor_+0x144),G<float>(flash_actor_+0x148),
                 G<float>(gun_node_+0x40),G<float>(gun_node_+0x44),G<float>(gun_node_+0x48),
                 G<float>(gun_node_+0x50),G<float>(gun_node_+0x54),G<float>(gun_node_+0x58),
                 G<float>(gun_node_+0x60),G<float>(gun_node_+0x64),G<float>(gun_node_+0x68));
    }
    if (effects_pending_) TickRemoteAudio(true);
    if (effects_pending_) {
        effects_pending_ = false;
        PlayMuzzleEffects();
        PlayShotEffects();
    }
    // The light under the feet changes as the partner walks.
    if (actor_ && frame - light_frame_ >= 15) {
        light_frame_ = frame;
        LightBody(actor_);
    }

    // The soldiers of the level, once a second, for the diagnostic that
    // asks what the engine gives an actor of the campaign.
    if (frame % 60 == 0) ProbeLevelSoldiers();
}

// The gun in the hand of a remote player (PvP/TDM): the exact AI model of the
// equipped weapon, or none, never a stale one.
void Body::BindRemoteGun(uint32_t partner_weapon, uint32_t desired_entry) {
    if (!actor_ || !desired_entry || requested_gun_ == partner_weapon) return;
    auto& ctx=CurrentContext();const auto saved=ctx;
    if(!gun_node_){
        const uint32_t animation=R32(actor_+0x328);
        for(uint32_t k=0;k<8&&animation;++k){
            const uint32_t at=R32(actor_+0x258+k*4);if(!at)continue;
            W32(at+0xC,0);W32(at+0x10,0);W32(at+0x14,0);
            W32(at+8,R32(animation+0x30+k*4));
            G<uint8_t>(at+0x18)=0;G<uint8_t>(at+0x19)=0;G<uint8_t>(at+0x1A)=1;
        }
        CallGuest(ctx,0x001C58F0,{actor_});ctx=saved;
    }
    const uint32_t first=R32(actor_+0x258),expected=RemoteWeaponModel(partner_weapon);
    if(first)W32(first+0xC,0); // a missing lookup must never retain the old gun
    if(first&&expected){
        // The successful attachment writes from sub_001C5CD0, with the model
        // already resolved through the remote-only bank fallback.
        W32(first+0xC,expected);
        if(!G<uint8_t>(first+0x1A))G<uint8_t>(first+0x1A)=1;
        G<uint8_t>(actor_+0x3A5)=1;
        G<uint8_t>(actor_+0x3AC)=0;
    }
    const uint32_t actual=first?R32(first+0xC):0;
    gun_given_=expected&&actual==expected;gun_node_=first?R32(first+8):0;
    requested_gun_=partner_weapon;gun_entry_=desired_entry;
    if(first&&!gun_given_)W32(first+0xC,0);
    LOGI("coop: body what=gun_model player=%u weapon_id=%u expected=%08X actual=%08X result=%s",
         RemoteId(),partner_weapon,expected,actual,gun_given_?"matched":"missing");
}

// The gun in the hand of the partner, every frame.
//
// The gun hangs from the node of the locator of the hand, the first block of
// the animation controller (`[actor+0x328]+0x30`, its world matrix at +0x40:
// three rows and the position). For a soldier the engine writes that node out
// of the pose; the body's bones are its own and its node stayed the identity
// at the origin of the map, so the gun was drawn there.
//
// The locator is fixed to a bone of the skeleton. The pose of a clip
// (`clip+0x54`, a matrix of 0x40 bytes per bone, in the frame of the actor)
// holds that bone; measured on the soldiers, the bone is the one closest to
// the hand (23 for the soldiers of Veblensk, 0.19 from the locator). So the
// offset of the locator from its bone is learned once from any soldier that
// holds its gun, and every frame the body's own pose gives the hand: the
// offset, times the bone of the body's pose, times the matrix of the body.
// The gun follows the partner's real pose, whatever the clip.
namespace {
using Mat = float[4][4];
// row vectors: a point is x * M; the rows 0..2 the axes, the row 3 the place
void ReadMatrix(uint32_t at, Mat m) {
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) m[i][j] = G<float>(at + i * 16 + j * 4);
}
void Affine(Mat m) {
    for (int i = 0; i < 3; ++i) m[i][3] = 0.0f;
    m[3][3] = 1.0f;
}
void Multiply(const Mat a, const Mat b, Mat out) {
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 4; ++k) {
            float v = 0.0f;
            for (int m = 0; m < 4; ++m) v += a[i][m] * b[m][k];
            out[i][k] = v;
        }
}
// the inverse of a matrix of a rotation (and a uniform scale) and a place
void InverseAffine(const Mat m, Mat out) {
    float s2 = m[0][0] * m[0][0] + m[0][1] * m[0][1] + m[0][2] * m[0][2];
    if (s2 < 1.0e-8f) s2 = 1.0f;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) out[i][j] = m[j][i] / s2;
    for (int j = 0; j < 3; ++j) out[3][j] = -(m[3][0] * out[0][j] + m[3][1] * out[1][j] + m[3][2] * out[2][j]);
    for (int i = 0; i < 3; ++i) out[i][3] = 0.0f;
    out[3][3] = 1.0f;
}
// the matrix of an actor: the rows at +0x70, +0x80, +0x90 and the place at +0xA0
void ActorMatrix(uint32_t actor, Mat m) {
    ReadMatrix(actor + 0x70, m);
    Affine(m);
}
// The pose the last evaluation wrote: the clip keeps two buffers from
// `clip+0x54` and `clip+0x50` is the one just written (sub_00091EB0 flips
// it every evaluation); `+0x54` alone was the previous frame's pose every
// other frame. The pose layer writes `+0x50` too (coop_pose.h).
uint32_t PoseOf(uint32_t actor) {
    const uint32_t anim = R32(actor + 0x328);
    const uint32_t clip = anim ? R32(anim + kAnimClip) : 0;
    return clip ? R32(clip + 0x50) : 0;
}
// The bones of that buffer (`clip+0x5E`, short).
int PoseBones(uint32_t actor) {
    const uint32_t anim = R32(actor + 0x328);
    const uint32_t clip = anim ? R32(anim + kAnimClip) : 0;
    const int n = clip ? G<int16_t>(clip + 0x5E) : 0;
    return n > 0 && n <= 128 ? n : 0;
}
}  // namespace

bool Body::SnapshotNativeBody(NativeSnapshot* out) const {
    if (!out || !native_body_ || !Current() || !Alive() || PoseBones(actor_) != 25) return false;
    NativeSnapshot snapshot;
    snapshot.actor = actor_;
    snapshot.animation = anim_;
    snapshot.clip = R32(anim_ + kAnimClip);
    snapshot.pose = PoseOf(actor_);
    if (!snapshot.pose || R32(anim_) != actor_ || R32(actor_ + kActorWeapon)) return false;
    std::memcpy(snapshot.bones.data(), HostPtr(snapshot.pose), sizeof snapshot.bones);
    for (float value : snapshot.bones) if (!std::isfinite(value)) return false;
    // A finite zeroed buffer is not a computed skeleton. Require a plausible
    // root-to-head extent before counting this as an independently posed body.
    float head_distance2 = 0;
    for (size_t i = 0; i < 3; ++i) {
        const float delta = snapshot.bones[18 * 16 + 12 + i] - snapshot.bones[12 + i];
        head_distance2 += delta * delta;
    }
    if (head_distance2 < 0.25f || head_distance2 > 16.0f) return false;
    std::memcpy(snapshot.position, HostPtr(actor_ + layout::coop::kActorPosition), sizeof snapshot.position);
    for (float value : snapshot.position) if (!std::isfinite(value)) return false;
    snapshot.procedural=pose_layer::Inspect(pose_context_);
    *out = snapshot;
    return true;
}

bool Body::HitBones(float out[25][3]) const {
    const uint32_t pose=actor_?PoseOf(actor_):0;
    if(!pose||PoseBones(actor_)!=anim::kBones)return false;
    Mat matrix;ActorMatrix(actor_,matrix);
    for(int i=0;i<anim::kBones;++i){
        const float p[3]={G<float>(pose+i*0x40+0x30),G<float>(pose+i*0x40+0x34),G<float>(pose+i*0x40+0x38)};
        for(int k=0;k<3;++k){
            out[i][k]=p[0]*matrix[0][k]+p[1]*matrix[1][k]+p[2]*matrix[2][k]+matrix[3][k];
            if(!std::isfinite(out[i][k]))return false;
        }
    }
    return true;
}

bool Body::PartnerHitBones(float out[25][3]) const {
    if(!hit_valid_.load(std::memory_order_acquire))return false;
    for(int attempt=0;attempt<3;++attempt){
        const uint32_t before=hit_sequence_.load(std::memory_order_acquire);
        if(before&1)continue;
        for(int i=0;i<25;++i)for(int k=0;k<3;++k)out[i][k]=hit_bones_[i][k].load(std::memory_order_relaxed);
        if(before==hit_sequence_.load(std::memory_order_acquire))return true;
    }
    return false;
}

bool Body::LocalHitBones(uint32_t player,float out[25][3]) const {
    const uint32_t clip=anim_?R32(anim_+kAnimClip):0,sets=clip?R32(clip+4):0;
    const uint32_t table=sets?R32(sets+0x1C):0;
    const int index=clip?G<int16_t>(clip+8):-1;
    const uint32_t skeleton=table&&index>=0?table+uint32_t(index)*0x10:0;
    const auto* library=anim::Default();
    if(!player||!skeleton||R32(skeleton)!=anim::kBones)return false;  // no clips file: the rig's bind base
    const uint32_t inverse=R32(skeleton+8),entries=R32(skeleton+4);
    if(!inverse||!entries)return false;
    pose::Mat4 inv[anim::kBones],bones[anim::kBones];int parents[anim::kBones];
    std::memcpy(inv,HostPtr(inverse),sizeof inv);
    const auto bind=anim::BindFromInverse(inv);
    for(int i=0;i<anim::kBones;++i)parents[i]=int32_t(R32(entries+i*8));
    const float fx=G<float>(player+0xF0),fz=G<float>(player+0xF8),length=std::sqrt(fx*fx+fz*fz);
    if(!std::isfinite(length)||length<0.001f)return false;
    const float sn=fx/length,c=fz/length;
    const float feet[3]={G<float>(player+0xA0),G<float>(player+0xA4),G<float>(player+0xA8)};
    const uint32_t world=R32(layout::kWorld);
    const float now=world?G<float>(world+0x20):0;
    struct LocalRig {float now=-1,feet[3]{};pvp::rig::State state;uint32_t skeleton=0,epoch=0;} ;
    static LocalRig rig;
    float dt=rig.now>=0?now-rig.now:0;
    float dx=feet[0]-rig.feet[0],dz=feet[2]-rig.feet[2];
    if(dt<0||dt>0.1f||rig.skeleton!=skeleton||rig.epoch!=epoch_||dx*dx+dz*dz>4){rig.state={};dt=0;dx=dz=0;}
    pvp::rig::Input input;
    input.gait.speed=dt>0?std::min(10.f,std::sqrt(dx*dx+dz*dz)/dt):rig.state.loco.speed;
    input.gait.dt=dt;input.gait.local_x=dx*c-dz*sn;input.gait.local_z=dx*sn+dz*c;
    input.gait.has_dir=dx*dx+dz*dz>1e-6f;
    rig.now=now;rig.skeleton=skeleton;rig.epoch=epoch_;std::copy_n(feet,3,rig.feet);
    input.crouch=jump::IsAirborne()?jump::IsCrouching():(G<float>(player+0x104)-feet[1]<stance::kCrouchEyeHeight);
    input.pitch=std::asin(std::clamp(G<float>(player+0xF4),-1.f,1.f));
    const uint32_t weapon=R32(player+0x29C),weapon_state=weapon?R32(weapon+0xD8):0;
    input.reload=weapon_state==4||weapon_state==5||weapon_state==6||weapon_state==8;
    input.shots=pvp::LocalShotCount();
    input.generation=pvp::Generation(net::NetworkManager::Get().GetLocalPlayerId());
    pvp::rig::Base base=pvp::rig::Base::Bind;
    pvp::rig::NativeUpper native;
    const bool calibrated=pose_layer::NativeUpperFor(skeleton,&native);
    if(!pvp::rig::Build(library,bind,parents,input,rig.state,bones,pose_layer::Tuning(),&base,calibrated?&native:nullptr))return false;
    local_gait_flags_.store(anim::PackGait(rig.state.loco), std::memory_order_relaxed);
    static int told=-1;
    if(told!=int(base)){told=int(base);LOGI("pvp: rig source=local base=%s",pvp::rig::BaseName(base));}
    for(int i=0;i<anim::kBones;++i){
        const auto p=anim::PlaceOf(bones[i]);
        out[i][0]=feet[0]+p.x*c+p.z*sn;out[i][1]=feet[1]+p.y;out[i][2]=feet[2]-p.x*sn+p.z*c;
        for(float v:out[i])if(!std::isfinite(v))return false;
    }
    return true;
}

void Body::TraceHitRig(uint32_t player) const {
    static const bool enabled=[] {const char* v=std::getenv("BLACK_PVP_RIG_TRACE");return v&&v[0]=='1';}();
    if(!enabled||!pvp::CanPlay())return;
    const uint64_t now=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    static uint64_t next=0;if(now<next)return;next=now+250;
    static float previous[2][3]{};static uint64_t sampled[2]{};
    const uint8_t me = net::NetworkManager::Get().GetLocalPlayerId();
    for(int local=0;local<2;++local){
        const uint8_t id=local?me:1-me;
        if(pvp::Health(id)<=0)continue;
        float bones[25][3];if(!(local?LocalHitBones(player,bones):HitBones(bones)))continue;
        const uint32_t target=local?player:actor_;if(!target)continue;
        const float feet[3]={G<float>(target+0xA0),G<float>(target+0xA4),G<float>(target+0xA8)};
        float fx=local?G<float>(player+0xF0):G<float>(actor_+0x90);
        float fz=local?G<float>(player+0xF8):G<float>(actor_+0x98);
        const float length=std::sqrt(fx*fx+fz*fz);if(length<0.001f)continue;fx/=length;fz/=length;
        std::string values;char number[96];
        for(const auto& bone:bones){
            const float dx=bone[0]-feet[0],dz=bone[2]-feet[2];
            std::snprintf(number,sizeof number,"%.4f,%.4f,%.4f;",dx*fz-dz*fx,bone[1]-feet[1],dx*fx+dz*fz);values+=number;
        }
        const bool crouch=local?(jump::IsAirborne()?jump::IsCrouching():(G<float>(player+0x104)-feet[1]<stance::kCrouchEyeHeight)):((partner_state_.flags&kFlagCrouching)!=0);
        const float pitch=local?std::asin(std::clamp(G<float>(player+0xF4),-1.f,1.f)):partner_state_.pitch;
        const float dx=feet[0]-previous[id][0],dz=feet[2]-previous[id][2];
        const float speed=sampled[id]&&now>sampled[id]?std::sqrt(dx*dx+dz*dz)*1000/(now-sampled[id]):0;
        std::copy_n(feet,3,previous[id]);sampled[id]=now;
        const uint32_t weapon=local?R32(player+0x29C):0,weapon_state=weapon?R32(weapon+0xD8):0;
        const bool reload=local?(weapon_state==4||weapon_state==5||weapon_state==6||weapon_state==8):(partner_state_.flags&kFlagReloading)!=0;
        LOGI("pvp: rig side=%s player=%u life=%u source=%s ms=%llu crouch=%u pitch=%.4f feet=%.3f,%.3f,%.3f speed=%.3f reload=%u bones=%s",
             me==0?"host":"guest",id,pvp::Generation(id),local?"local":"remote",static_cast<unsigned long long>(now),crouch?1:0,pitch,feet[0],feet[1],feet[2],speed,reload?1:0,values.c_str());
    }
}

void Body::PlaceGun() {
    gun_placed_ = false;
    if (!actor_ || !gun_given_) return;
    const uint32_t first = R32(actor_ + 0x258);
    if (!first || !gun_node_) return;
    W32(first + 8, gun_node_);

    // Learn the offset of the locator from its bone, once.
    if (gun_bone_ < 0) {
        const uint32_t manager = R32(layout::coop::kActorManager);
        const uint32_t list = manager ? R32(manager + layout::coop::kActorList) : 0;
        for (uint32_t i = 0; i < 16 && list && gun_bone_ < 0; ++i) {
            const uint32_t a = R32(list + i * 4);
            if (!a || a == actor_ || R32(a) != layout::coop::kActorVtable || R32(a + kActorType) != kTypeSoldier) continue;
            if (R32(a + kActorState) != 0 || R32(a + 0x320) != R32(actor_ + 0x320)) continue;
            const uint32_t at = R32(a + 0x258);
            const uint32_t node = at ? R32(at + 8) : 0;
            const uint32_t pose = PoseOf(a);
            if (!node || !R32(at + 0xC) || !pose) continue;
            Mat world, actor, inverse, hand;
            ReadMatrix(node + 0x40, world);
            Affine(world);
            ActorMatrix(a, actor);
            InverseAffine(actor, inverse);
            Multiply(world, inverse, hand);  // the hand in the frame of the soldier
            const float reach = hand[3][0] * hand[3][0] + hand[3][1] * hand[3][1] + hand[3][2] * hand[3][2];
            if (reach > 4.0f) continue;
            // A gun at the soldier's own origin is not in a hand yet: the
            // node of a soldier just made (the client's, coop_actors) goes to
            // the hand when the engine first draws it. Learnt from there, the
            // body's gun took the bone 0 and stayed on the floor.
            if (reach < 0.16f) continue;
            int best = -1;
            float best_error = 0.5f;
            for (int j = 0, n = PoseBones(a); j < n; ++j) {
                const uint32_t b = pose + j * 0x40;
                const float e = std::fabs(G<float>(b + 0x30) - hand[3][0]) + std::fabs(G<float>(b + 0x34) - hand[3][1]) +
                                std::fabs(G<float>(b + 0x38) - hand[3][2]);
                if (e < best_error) { best_error = e; best = j; }
            }
            if (best < 0) continue;
            Mat bone, bone_inverse;
            ReadMatrix(pose + best * 0x40, bone);
            Affine(bone);
            InverseAffine(bone, bone_inverse);
            Multiply(hand, bone_inverse, gun_offset_);
            gun_bone_ = best;
            LOGI("%s", FormatLog("body", {{"what", "gun_hand"},
                                          {"bone", std::to_string(best)},
                                          {"error", LogNumber(best_error)},
                                          {"from", game::coop_anim::ClipOf(a)}})
                           .c_str());
        }
        if (gun_bone_ < 0 && pvp::Enabled()) {
            // The arena has no soldier to learn from. Without the hand the
            // gun is not drawn and its shot event (flash, smoke) goes off at
            // the feet (PlayMuzzleEffects). The offset learnt in Veblensk from
            // TM_AR_S_001 is the same on both instances, so it stands in.
            constexpr int kHandBone = 23;
            static constexpr float kHand[4][4] = {{-0.57315f, 0.00409f, -0.81945f, 0.0f},
                                                  {-0.70766f, 0.50166f, 0.49748f, 0.0f},
                                                  {0.41317f, 0.86507f, -0.28455f, 0.0f},
                                                  {-0.05263f, 0.10780f, 0.00853f, 1.0f}};
            std::memcpy(gun_offset_, kHand, sizeof(gun_offset_));
            gun_bone_ = kHandBone;
            LOGI("%s", FormatLog("body", {{"what", "gun_hand"}, {"bone", std::to_string(kHandBone)}, {"from", "default"}})
                           .c_str());
        }
        if (gun_bone_ < 0) {
            // no soldier to learn from yet: the gun is not drawn rather than
            // drawn at the origin (the draw skips an attachment with no node)
            W32(first + 8, 0);
            return;
        }
    }

    const uint32_t pose = PoseOf(actor_);
    if (!pose) {
        W32(first + 8, 0);
        return;
    }
    Mat bone, local, actor, world;
    ReadMatrix(pose + gun_bone_ * 0x40, bone);
    Affine(bone);
    Multiply(gun_offset_, bone, local);
    ActorMatrix(actor_, actor);
    Multiply(local, actor, world);
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) G<float>(gun_node_ + 0x40 + i * 16 + j * 4) = world[i][j];
    gun_placed_ = true;
}

// The head of the body, for the partner's tag: the highest bone of the
// body's own pose, in the world (the pose is in the frame of the actor). It
// follows the clip - a crouch, an aim - where the feet of the pose do not.
void Body::PlaceHead() {
    float hit[25][3];
    if(HitBones(hit)){
        hit_sequence_.fetch_add(1,std::memory_order_acq_rel);
        for(int i=0;i<25;++i)for(int k=0;k<3;++k)hit_bones_[i][k].store(hit[i][k],std::memory_order_relaxed);
        hit_sequence_.fetch_add(1,std::memory_order_release);
        hit_valid_.store(true,std::memory_order_release);
    }else hit_valid_.store(false,std::memory_order_release);
    head_valid_.store(false, std::memory_order_release);
    const uint32_t pose = actor_ ? PoseOf(actor_) : 0;
    if (!pose) return;
    Mat actor;
    ActorMatrix(actor_, actor);
    float best[3] = {0.0f, -1.0e9f, 0.0f};
    for (int j = 0, n = PoseBones(actor_); j < n; ++j) {
        const uint32_t b = pose + j * 0x40;
        const float local[3] = {G<float>(b + 0x30), G<float>(b + 0x34), G<float>(b + 0x38)};
        if (!std::isfinite(local[0] + local[1] + local[2]) || std::fabs(local[1]) > 3.0f) continue;
        float world[3];
        for (int k = 0; k < 3; ++k)
            world[k] = local[0] * actor[0][k] + local[1] * actor[1][k] + local[2] * actor[2][k] + actor[3][k];
        if (world[1] > best[1]) std::memcpy(best, world, sizeof best);
    }
    const float feet = G<float>(actor_ + layout::coop::kActorPosition + 4);
    if (!(best[1] > feet + 0.3f) || best[1] > feet + 2.5f) return;
    for (int k = 0; k < 3; ++k) head_[k].store(best[k], std::memory_order_relaxed);
    head_valid_.store(true, std::memory_order_release);
}

// The muzzle as an actor's matrix: the rows of the body turned to the
// partner's aim (the shot's own direction when it came with the shot), the
// place where the barrel ends (Frame: the hand plus the weapon's muzzle
// offset). False while the gun is not in the hand.
bool Body::MuzzleMatrix(float m[4][4]) const {
    if (!actor_ || !flash_actor_ || !gun_placed_) return false;
    float front[3];
    const float cp = std::cos(partner_state_.pitch);
    front[0] = std::sin(partner_state_.yaw) * cp;
    front[1] = std::sin(partner_state_.pitch);
    front[2] = std::cos(partner_state_.yaw) * cp;
    if (have_shot_geometry_) {
        const float length2 = remote_direction_[0] * remote_direction_[0] +
                              remote_direction_[1] * remote_direction_[1] +
                              remote_direction_[2] * remote_direction_[2];
        if (std::isfinite(length2) && length2 > 0.5f && length2 < 1.5f)
            for (int i = 0; i < 3; ++i) front[i] = remote_direction_[i] / std::sqrt(length2);
    }
    const auto cross = [](const float a[3], const float b[3], float out[3]) {
        out[0] = a[1] * b[2] - a[2] * b[1];
        out[1] = a[2] * b[0] - a[0] * b[2];
        out[2] = a[0] * b[1] - a[1] * b[0];
    };
    const auto normalize = [](float v[3]) {
        const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (!(length > 1e-4f) || !std::isfinite(length)) return false;
        for (int i = 0; i < 3; ++i) v[i] /= length;
        return true;
    };
    if (!normalize(front)) return false;
    const float world_up[3] = {0.0f, 1.0f, 0.0f};
    float right[3], up[3];
    cross(world_up, front, right);
    if (!normalize(right)) return false;
    cross(front, right, up);
    // the same handedness as the body's own rows (right, up, front)
    float rows[3][3], turn[3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) rows[i][j] = G<float>(actor_ + 0x70 + i * 16 + j * 4);
    cross(rows[0], rows[1], turn);
    const float own = turn[0] * rows[2][0] + turn[1] * rows[2][1] + turn[2] * rows[2][2];
    cross(right, up, turn);
    const float made = turn[0] * front[0] + turn[1] * front[1] + turn[2] * front[2];
    if (own * made < 0.0f)
        for (float& v : right) v = -v;
    for (int j = 0; j < 3; ++j) {
        m[0][j] = right[j];
        m[1][j] = up[j];
        m[2][j] = front[j];
        m[3][j] = G<float>(flash_actor_ + 0x140 + j * 4);
    }
    m[0][3] = m[1][3] = m[2][3] = 0.0f;
    m[3][3] = 1.0f;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            if (!std::isfinite(m[i][j])) return false;
    return true;
}

// Positional weapon audio uses EnemyWeapon records, independently of the
// render FX below. Mirror C2760/DB860 and BB010; never touch PlayerWeapon.
void Body::TickRemoteAudio(bool fire) {
    if (!pvp::Enabled()) { pvp_audio::Reset(); return; }
    static const bool enabled = [] {
        const char* value = std::getenv("BLACK_PVP_REMOTE_AUDIO");
        return !value || value[0] != '0';
    }();
    if (!enabled) { pvp_audio::Reset(); return; }
    const uint32_t listener_world = R32(layout::kWorld);
    if (listener_world) {
        const uint32_t player = listener_world + layout::kWorldPlayer;
        float eye[3];
        for (int i = 0; i < 3; ++i) eye[i] = G<float>(player + 0x100 + i * 4);
        const float yaw = G<float>(player + 0x508) * 3.14159265f / 180;
        const float front[3] = {std::sin(yaw), 0, std::cos(yaw)};
        sound::SetEmitterListener(eye, front);
    }
    const uint32_t root = R32(0x002D0D60);
    const uint32_t audio = root ? R32(root + 0xD3C8) : 0;
    const uint32_t manager = audio ? R32(audio + 0x14) : 0;
    const uint32_t pool = manager ? R32(manager + 0x268) : 0;
    if (manager != audio_manager_ || pool != audio_pool_) {
        // A replaced native manager owns the old records and their handles.
        // Do not dereference a record from a previous world.
        audio_context_ = audio_entry_ = 0;
        audio_ready_ = false;
        audio_manager_ = manager;
        audio_pool_ = pool;
    }
    // a dead player's weapon is silent, and a new life starts with a new context
    const uint32_t life = pvp::Generation(RemoteId());
    if (audio_context_ && (life != audio_life_ || (pvp::Ready() && pvp::Health(RemoteId()) <= 0))) ReleaseAudio(true);
    audio_life_ = life;
    // this body registers its own context under its own player: every frame
    // re-asserts it (a zero drops a stale one, e.g. after the world changed)
    pvp_audio::SetContext(RemoteId(), PlayableAudio(), requested_gun_);
    if (!manager || !pool) return;
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    static const bool audit = [] {
        const char* value = std::getenv("BLACK_PVP_AUDIO_AUDIT");
        return value && value[0] == '1';
    }();
    static uint32_t audited_pool = 0;
    if (audit && fire && pool != audited_pool) {
        audited_pool = pool;
        for (uint32_t id : {1u, 12u, 15u, 4u, 9u, 10u, 16u, 6u, 5u, 13u, 3u}) {
            const uint32_t entry = WeaponEntryFromWire(id);
            uint32_t definition = 0;
            if (entry) definition = CallGuest(ctx, 0x0013FD40,
                {0, R32(entry), R32(entry + 4), 0, 0});
            LOGI("pvp: audio what=catalogue weapon=%u definition=%08X", id, definition);
        }
    }
    // The two native pools that decide whether a shot is heard at all: the
    // records of the weapon audio (the context of each body takes one, and
    // the manager gives none when they run out) and the channels of the
    // mixer (the submission takes one, and it is silent when they run out).
    // The numbers say when a limit is the cause and not the code.
    auto report_pools = [&](const char* what) {
        const uint32_t records = R32(manager + 0x270);
        uint32_t used = 0;
        for (uint32_t i = 0; i < records && i < 64; ++i)
            if (G<uint8_t>(pool + i * 0x80 + 0x78)) ++used;
        const uint32_t channels = R32(manager + 0x240);
        uint32_t busy = 0;
        for (uint32_t i = 0; i < channels && i < 64; ++i)
            if (G<uint8_t>(manager + i * 12 + 8)) ++busy;
        LOGI("pvp: audio what=pool result=%s player=%u records=%u used=%u channels=%u busy=%u", what, RemoteId(),
             records, used, channels, busy);
    };
    if (audio_context_ && audio_entry_ != gun_entry_) {
        ctx.eax = audio_context_;
        CallGuest(ctx, 0x0013FB40, {}); // native weapon teardown (BB010)
        audio_context_ = audio_entry_ = 0;
        audio_ready_ = false;
    }
    if (fire && actor_ && gun_entry_ && !audio_context_) {
        ctx.eax = manager;
        audio_context_ = CallGuest(ctx, 0x0013FB70, {});
        if (audit && !audio_context_) report_pools("exhausted");
        if (audio_context_) {
            audio_entry_ = gun_entry_;
            const uint32_t descriptor = R32(actor_ + 0x320);
            // EAX is a variation seed in 13D530. Zero selects the first
            // native variant; it is not a pointer to a weapon object.
            ctx.eax = 0;
            CallGuest(ctx, 0x001457C0,
                      {audio_context_, R32(gun_entry_), R32(gun_entry_ + 4),
                       descriptor ? R32(descriptor + 4) : 0});
            const uint32_t variant = R32(audio_context_ + 0x58);
            uint32_t resolved = 0, expected = 0;
            if (variant) {
                expected = R32(variant + 0x90);
                for (uint32_t i = 0; i < expected && i < 10; ++i)
                    resolved += R32(audio_context_ + 0x20 + i * 4) != 0;
                if (G<uint8_t>(variant + 0xAC)) {
                    expected += 2;
                    resolved += R32(audio_context_ + 0x48) != 0;
                    resolved += R32(audio_context_ + 0x4C) != 0;
                }
                for (uint32_t i = 0; i < 2; ++i) {
                    if (R32(variant + 0x78 + i * 8) || R32(variant + 0x7C + i * 8)) {
                        ++expected;
                        resolved += R32(audio_context_ + 0x50 + i * 4) != 0;
                    }
                }
            }
            audio_ready_ = variant && resolved > 0;
            LOGI("pvp: audio what=prepare weapon=%u player=%u context=%08X definition=%08X samples=%u expected=%u%s",
                 requested_gun_, RemoteId(), audio_context_, variant, resolved, expected,
                 audio_ready_ ? "" : " (silent: no samples)");
            if (audit) report_pools("reserved");
            pvp_audio::SetContext(RemoteId(), PlayableAudio(), requested_gun_);
        }
    }
    if (audio_ready_ && audio_context_ && R32(audio_context_ + 0x58)) {
        static uint32_t observed = 0;
        if (fire && observed++ < 8)
            LOGI("pvp: audio what=cue weapon=%u previous_state=%u voice=%08X",
                 requested_gun_, R32(audio_context_ + 0x5C), R32(audio_context_ + 0x20));
        if (fire && actor_) {
            const uint32_t definition = R32(gun_entry_ + 8);
            ctx.eax = audio_context_;
            CallGuest(ctx, 0x0013FC20,
                      {actor_ + 0xA0, definition ? R32(definition + 0x30 + 0x20) : 0});
            // Guarantee audio trigger flag is set and context state is in single-shot mode (2)
            // so sub_0014E180 immediately triggers sub_0014AE60 for all weapons
            G<uint8_t>(audio_context_ + 0x79) = 1;
            W32(audio_context_ + 0x5C, 2);
        }
        // Native functional weapons normally tick this, including after
        // releasing the trigger so automatic fire can finish its tail.
        if (!fire) {
            float dt = FrameTime();
            uint32_t bits;
            std::memcpy(&bits, &dt, sizeof(bits));
            ctx.eax = audio_context_;
            CallGuest(ctx, 0x0013FC90, {bits});
        }
    }
    pvp_audio::SetContext(RemoteId(), PlayableAudio(), requested_gun_);
    ctx = saved;
}

// Generic native muzzle FX. 169960 is a render event submission; its
// last argument selects an attachment frame, not an audio channel.
void Body::PlayMuzzleEffects() {
    if (!actor_) return;
    const uint32_t effects = gun_entry_ ? R32(gun_entry_ + 0x10) : 0;
    uint32_t key_a = effects ? R32(effects + 0x10) : 0, key_b = effects ? R32(effects + 0x14) : 0;
    const bool generic = !key_a && !key_b;
    if (generic) {
        key_a = 0x1B5F6830u;  // the generic shot of the native shot
        key_b = 0x9731828Du;
    }
    const uint32_t effects_system = R32(0x002D1990);
    if (!effects_system) return;
    // The event definition includes flash, light (159A30) and smoke
    // (15E5D0). With mode 1 the event
    // takes its place from the actor's matrix (+0x70 rows, +0xA0 place,
    // sub_00169960), the body's feet, and the partner's flash and smoke came
    // out of the floor. For the call the matrix is the muzzle's, turned to
    // where the partner aims; the event copies it at once, and the body's
    // own matrix is put back right after.
    float muzzle[4][4];
    const bool at_muzzle = MuzzleMatrix(muzzle);
    // Never fall back to actor_+0x70 (feet) when the weapon bone matrix is not ready:
    // spawning flash/smoke at the floor is visibly broken.
    if (!at_muzzle) return;
    uint8_t own[0x40];
    std::memcpy(own, HostPtr(actor_ + 0x70), sizeof(own));
    std::memcpy(HostPtr(actor_ + 0x70), muzzle, sizeof(own));
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    ctx.esi = effects_system + 0x65690;
    CallGuest(ctx, 0x00169960, {key_a, key_b, actor_, 1, 0});
    ctx = saved;
    std::memcpy(HostPtr(actor_ + 0x70), own, sizeof(own));
    static uint32_t told = 0;
    if (told++ < 3)
        LOGI("%s", FormatLog("body", {{"what", "muzzle_fx"}, {"key", std::to_string(key_a) + "/" + std::to_string(key_b)},
                                      {"generic", generic ? "1" : "0"}})
                       .c_str());
}

// Cosmetic native ray, tracer, impact presentation and glass shatter in multiplayer.
// ImpactSystem handles raycast, 0x00168E20 tracer, 0x0016A140 surface impact (decal, dust,
// sparks, ricochet sound on ground/walls) and 0x001E8D80 glass shattering.
void Body::PlayShotEffects() {
    if (!actor_ || !gun_node_ || !gun_given_) return;
    float origin[3], direction[3];
    const float cp = std::cos(partner_state_.pitch);
    direction[0] = std::sin(partner_state_.yaw) * cp;
    direction[1] = std::sin(partner_state_.pitch);
    direction[2] = std::cos(partner_state_.yaw) * cp;
    for (int i = 0; i < 3; ++i) origin[i] = G<float>(gun_node_ + 0x70 + i * 4);

    // A received shot supplies its actual ray; constrain it to the remote
    // actor before using it for effects. No remote address is dereferenced.
    if (have_shot_geometry_) {
        float distance2 = 0.0f, length2 = 0.0f;
        for (int i = 0; i < 3; ++i) {
            distance2 += (remote_origin_[i] - origin[i]) * (remote_origin_[i] - origin[i]);
            length2 += remote_direction_[i] * remote_direction_[i];
        }
        if (std::isfinite(distance2) && distance2 < 25.0f &&
            std::isfinite(length2) && length2 > 0.5f && length2 < 1.5f) {
            for (int i = 0; i < 3; ++i) {
                origin[i] = remote_origin_[i];
                direction[i] = remote_direction_[i] / std::sqrt(length2);
            }
        }
    }

    // Bound the cosmetic ray by the weapon's native range.
    const uint32_t definition = gun_entry_ ? R32(gun_entry_ + 8) : 0;
    float range = definition ? G<float>(definition + 0x14) : 100.0f;
    if (!std::isfinite(range) || range <= 0.0f) return;
    range = std::min(range, 1000.0f);

    game::mp::ImpactSystem::Get().OnShotFired(origin, direction, range, gun_entry_, actor_);
}

// The parameters of the blend trees of the body (docs/COOP-PLANO.md, F4).
//
// The trees of a character's clips choose and mix their children with a
// vector of parameters (`clip+0x98C`: the values, how many at +0x118).
// For a soldier the engine fills about seventy of them out of its AI
// controller - most of them the same in every soldier, a few that change
// with the movement (measured: 0, 1, 2, 21 and 22). The body has no AI to
// fill them: it had three, the trees read the rest as zero, and walking
// the partner fell over and dragged itself along the ground.
//
// The body takes the vector of a soldier of the level doing what it does -
// walking when it walks, standing when it stands - and keeps the last one
// of each, so it still has them when no such soldier is around. Only
// floats are copied: nothing of the soldier is shared.
void Body::BorrowBlendParameters() {
    const uint32_t clip = anim_ ? R32(anim_ + kAnimClip) : 0;
    const uint32_t params = clip ? R32(clip + kClipParams) : 0;
    if (!params) return;
    // The vector of a walking soldier, kept fresh whenever one is around, so
    // the body has it from the first step it takes.
    const uint32_t manager = R32(layout::coop::kActorManager);
    const uint32_t array = manager ? R32(manager + kActorListArray) : 0;
    uint32_t capacity = manager ? R32(manager + kActorCapacity) : 0;
    if (capacity > 64) capacity = 64;
    for (uint32_t i = 0; array && i < capacity; ++i) {
        const uint32_t other = R32(array + i * 4);
        if (!other || other == actor_ || R32(other + kActorType) != kTypeSoldier) continue;
        if (R32(other + kActorState) != 0 || G<float>(other + kActorSpeed) <= 0.5f) continue;
        const uint32_t other_anim = R32(other + kActorAnim);
        // Only a soldier of the body's own character type: the trees of
        // another type read other parameters (the allies of the level are
        // another type, and with theirs the partner tumbled).
        if (!other_anim || R32(other_anim + kAnimSet) != animset_) continue;
        const uint32_t other_clip = other_anim ? R32(other_anim + kAnimClip) : 0;
        const uint32_t other_params = other_clip ? R32(other_clip + kClipParams) : 0;
        const uint32_t count = other_params ? std::min<uint32_t>(R32(other_params + 0x118), kMaxBlendParameters) : 0;
        if (count <= kOwnBlendParameters) continue;
        std::memcpy(walking_params_.values, HostPtr(other_params), count * 4);
        walking_params_.count = count;
        break;
    }
    const uint32_t have = std::min<uint32_t>(R32(params + 0x118), kMaxBlendParameters);
    // The body's own vector, as the engine made it, from before the first
    // step: with it the body stands on its feet.
    if (!walking_ && frames_since_step_ == 0xFFFF && own_params_at_ != params) {
        own_params_.count = R32(params + 0x118);
        std::memcpy(own_params_.values, HostPtr(params), kMaxBlendParameters * 4);
        own_params_at_ = params;
    }
    // The clip of the walk is still mixed out for a moment after the body
    // stops, and its trees read the parameters all that time: the walk's
    // are kept for a second after the last step (measured: zeroed at once,
    // the partner lay on the ground for three quarters of a second).
    if (walking_) {
        frames_since_step_ = 0;
    } else if (frames_since_step_ < 0xFFFF) {
        ++frames_since_step_;
    }
    if (walking_ || frames_since_step_ < 30) {
        if (!walking_params_.count) return;
        std::memcpy(HostPtr(params), walking_params_.values, walking_params_.count * 4);
        if (have < walking_params_.count) W32(params + 0x118, walking_params_.count);
    } else if (own_params_at_ == params) {
        // Standing, the body gets its own vector back, the count with it (a
        // standing soldier is as often in cover as on its feet). Zeroing
        // the borrowed values and keeping the walk's count was not the
        // same: the trees read seventy zeros and the partner lay on the
        // ground every time it stopped.
        std::memcpy(HostPtr(params + kOwnBlendParameters * 4), own_params_.values + kOwnBlendParameters,
                    (kMaxBlendParameters - kOwnBlendParameters) * 4);
        W32(params + 0x118, own_params_.count);
    } else if (have > kOwnBlendParameters) {
        std::memset(HostPtr(params + kOwnBlendParameters * 4), 0, (have - kOwnBlendParameters) * 4);
    }
}

// The light of the body, from the level under its feet: `sub_001D6410`
// (cdecl) takes the world (`[0x002D45D4]`), the position (`actor+0xA0`),
// where the light goes (`actor+0x2C8`) and the group of the actor
// (`actor+0x388`, -1 for the body: every light of the level counts).
void Body::LightBody(uint32_t actor) {
    const uint32_t world = R32(0x002D45D4);
    if (!world || !actor) return;
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    CallGuest(ctx, kSkinnedBasis, {world, actor + layout::coop::kActorPosition, actor + 0x2C8,
                                   R32(actor + kActorGroup)});
    ctx = saved;
}

// The level goes away (docs/COOP-PLANO.md, F6).
//
// At the end of the mission the engine releases every living actor of the
// manager (`sub_001DA3A0`), the body too, and the release takes the place
// of the actor out of the table of the AI. The pawn's place was taken by
// the mod, outside the path the release undoes, and both sides died in it
// right after the end. The table of the AI goes away with the level, so
// the body gives up its place without the release touching the table, and
// forgets the actor: the next level makes a new body.
void Body::RetireNativeBody() {
    if (!native_body_ || !actor_) return;
    const uint32_t actor=actor_,manager=manager_;
    OnLevelTeardown(manager);
    auto& context=CurrentContext();const auto saved=context;
    CallGuest(context,kRelease,{manager,actor});context=saved;
}

void Body::ReleaseAudio(bool native) {
    if (audio_context_ && native) {
        const uint32_t root = R32(0x002D0D60);
        const uint32_t audio = root ? R32(root + 0xD3C8) : 0;
        const uint32_t manager = audio ? R32(audio + 0x14) : 0;
        // only a record of the manager that is still the live one
        if (manager && manager == audio_manager_ && R32(manager + 0x268) == audio_pool_) {
            X86Context& ctx = CurrentContext();
            const X86Context saved = ctx;
            ctx.eax = audio_context_;
            CallGuest(ctx, 0x0013FB40, {}); // native weapon teardown (BB010)
            ctx = saved;
            LOGI("pvp: audio what=released player=%u context=%08X", RemoteId(), audio_context_);
        }
    }
    audio_context_ = audio_entry_ = 0;
    audio_ready_ = false;
    pvp_audio::SetContext(RemoteId(), 0);
}

void Body::ReleaseActor() {
    if (!actor_) return;
    const uint32_t actor = actor_, manager = manager_;
    ReleaseAudio(true);
    OnLevelTeardown(manager);
    // only into the pool it came from, while that pool is the live one
    if (!manager || manager != R32(layout::coop::kActorManager) || R32(actor) != layout::coop::kActorVtable) return;
    auto& context = CurrentContext();
    const auto saved = context;
    CallGuest(context, kRelease, {manager, actor});
    context = saved;
    LOGI("coop: body what=released actor=%u player=%u", actor, RemoteId());
}

void Body::OnLevelTeardown(uint32_t manager) {
    hit_valid_.store(false,std::memory_order_release);
    // a corpse of the level that goes away is not this side's to release in the next one
    if (corpse_manager_ == manager) corpse_ = corpse_manager_ = corpse_life_ = 0;
    if (manager != manager_) return;
    pose_context_.Reset();
    if (!actor_) return;
    ReleaseAudio(false); // the world's audio goes with the world
    W32(actor_ + kActorAiSlot, 0xFFFFFFFF);
    // The pawn's controller is the mod's: the release must not reach it.
    if (pawn_ai_) W32(actor_ + kActorController, 0);
    pawn_ai_ = false;
    LOGI("%s", FormatLog("body", {{"what", "teardown"}, {"actor", std::to_string(actor_)}}).c_str());
    actor_ = 0;
    clip_.clear();
    slot_ = -1;
}

// The life of the local protagonist (docs/COOP-PLANO.md, D3).
//
// The player object has the layout of an actor: the health at +0x2F0
// (1200 when full). Each player is shot by the soldiers of its own copy of
// the level, so the life is local; its death is not: the co-op is lost on
// both sides, the way the loss of the pawn's life already is.
void Body::WatchProtagonist() {
    if (pvp::Enabled()) return;
    const uint32_t world = R32(layout::kWorld);
    if (!world) return;
    const uint32_t player = world + layout::kWorldPlayer;
    // BLACK_COOP_TEST_DIE=guest|host: that side's protagonist has its life
    // put at zero at the frame 900, so the loss of the co-op on a death
    // can be measured without waiting for the soldiers to do it.
    {
        static const char* die = dev::Env("BLACK_COOP_TEST_DIE");
        static bool died = false;
        const bool guest = net::NetworkManager::Get().GetMode() == net::NetMode::Client;
        if (die && !died && std::strcmp(die, guest ? "guest" : "host") == 0 &&
            R32(layout::coop::kFrameCount) >= 900 && epoch_) {
            died = true;
            G<float>(player + kActorHealth) = 0.0f;
        }
    }
    // BLACK_COOP_TEST_LIFE=n: the protagonist's life is put at n at the frame
    // 850, once, so a blast the test sets off can be measured without the
    // death it would be (the radial dedupe, stage 3 B).
    {
        static const float life = [] {
            const char* v = dev::Env("BLACK_COOP_TEST_LIFE");
            return v ? static_cast<float>(std::atof(v)) : 0.0f;
        }();
        static bool given = false;
        if (life > 0.0f && !given && epoch_ && R32(layout::coop::kFrameCount) >= 850) {
            given = true;
            G<float>(player + kActorHealth) = life;
        }
    }
    const float health = G<float>(player + kActorHealth);
    const uint32_t epoch = epoch_;
    if (epoch != watched_epoch_) {
        watched_epoch_ = epoch;
        protagonist_dead_ = false;
        protagonist_alive_ = false;
    }
    if (protagonist_dead_ || epoch == 0) return;
    // The game's frame watches from before the level made its protagonist:
    // a life of zero is only a death after the protagonist had one.
    if (health > 0.0f) {
        protagonist_alive_ = true;
        return;
    }
    if (!protagonist_alive_) return;
    protagonist_dead_ = true;
    LOGI("%s", FormatLog("protagonist", {{"what", "dead"},
                                          {"health", LogNumber(health)},
                                          {"frame", std::to_string(R32(layout::coop::kFrameCount))}})
                   .c_str());
}

// The warp of the test (docs/COOP-PLANO.md, F2).
//
// A run without a person stays at the spawn, and the soldiers of Veblensk
// never come there: no AI ever has a target, and nothing about the combat
// can be measured. BLACK_COOP_WARP=x,y,z puts the protagonist there, once,
// when the frame counter reaches BLACK_COOP_WARP_FRAME (300 by default:
// the level is in by then). The guest goes three units to the side, so the
// two players do not stand in each other.
//
// The feet of the protagonist are `player+0xA0`; the warp writes them and
// says, a second later, where the feet are, so a run shows whether the
// engine kept them.
void Body::TestWarp(uint32_t frame, bool guest) {
    static const char* value = dev::Env("BLACK_COOP_WARP");
    if (!value || !value[0]) return;
    static float target[3] = {0.0f, 0.0f, 0.0f};
    static const bool parsed = std::sscanf(value, "%f,%f,%f", &target[0], &target[1], &target[2]) == 3;
    if (!parsed) return;
    static const uint32_t at = [] {
        const char* v = dev::Env("BLACK_COOP_WARP_FRAME");
        return v ? static_cast<uint32_t>(std::atoi(v)) : 300u;
    }();
    static bool done = false;
    static uint32_t done_frame = 0;
    const uint32_t world = R32(layout::kWorld);
    if (!world) return;
    const uint32_t player = world + layout::kWorldPlayer;
    if (!done && frame >= at) {
        done = true;
        done_frame = frame;
        G<float>(player + 0xA0) = target[0] + (guest ? 3.0f : 0.0f);
        G<float>(player + 0xA4) = target[1];
        G<float>(player + 0xA8) = target[2];
        LOGI("%s", FormatLog("warp", {{"what", "done"}, {"frame", std::to_string(frame)}}).c_str());
    } else if (done && done_frame && frame == done_frame + 60 && [&] {
                   // BLACK_COOP_WARP2=x,y,z: a second step two seconds later,
                   // short enough (under 3 units) that the host sweeps the
                   // pawn's area triggers along it (stage 3, D).
                   static float second[3] = {0.0f, 0.0f, 0.0f};
                   static const char* v = dev::Env("BLACK_COOP_WARP2");
                   static const bool ok = v && std::sscanf(v, "%f,%f,%f", &second[0], &second[1], &second[2]) == 3;
                   if (!ok) return false;
                   G<float>(player + 0xA0) = second[0] + (guest ? 3.0f : 0.0f);
                   G<float>(player + 0xA4) = second[1];
                   G<float>(player + 0xA8) = second[2];
                   LOGI("%s", FormatLog("warp", {{"what", "second"}, {"frame", std::to_string(frame)}}).c_str());
                   return true;
               }()) {
    } else if (done && done_frame && frame >= done_frame + 30 && (frame - done_frame) % 60 == 30) {
        // where the feet are, and the life of the protagonist: the player
        // object has the layout of an actor (the feet at +0xA0, the health
        // at +0x2F0)
        LOGI("%s", FormatLog("warp", {{"what", "after"},
                                       {"pos", LogNumber(G<float>(player + 0xA0)) + "," +
                                                   LogNumber(G<float>(player + 0xA4)) + "," +
                                                   LogNumber(G<float>(player + 0xA8))},
                                       {"health", LogNumber(G<float>(player + kActorHealth))},
                                       {"state", std::to_string(R32(player + kActorState))},
                                       {"ammo", [&] {
                                            const uint32_t weapon = R32(player + kActorWeapon);
                                            const uint32_t inventory = weapon ? R32(weapon + 0xF4) : 0;
                                            return std::to_string(inventory ? G<uint16_t>(inventory + 0x18) : 0);
                                        }()},
                                       {"frame", std::to_string(frame)}})
                       .c_str());
    }
}

// The pawn of the host: the body that shows the guest. It is defined below,
// with the flag that turns it off.
bool BodyIsPawn();

// Whether this copy of the body is the pawn: the one that lives in the
// world of the host, that the AI of the campaign perceives, and that has
// life.
bool Body::IsPawn() const { return BodyIsPawn(); }

// The damage the pawn took.
//
// The pawn is what the soldiers of the host aim at; it has no life of its
// own (docs/COOP-PLANO.md, D3). The guest's life is its protagonist's, in
// the guest's copy of the level, where the soldiers - who follow the plan
// of the host, and so aim where the pawn is - shoot it with the engine's
// own damage. Taking life off the pawn as well was a second life for the
// same player. The hit is counted, so a run shows the AI of the host
// shooting at the guest.
void Body::ApplyDamage(float amount) {
    if (!BodyIsPawn()) return;
    if (amount <= 0.0f) return;
    hits_taken_++;
    LOGI("%s", FormatLog("body", {{"what", "hit"},
                                  {"actor", std::to_string(actor_)},
                                  {"damage", LogNumber(amount)},
                                  {"hits", std::to_string(hits_taken_)}})
                   .c_str());
}

// Diagnostic only. A controller that retains the protagonist or the partner
// actor pointer is useful evidence about target selection; the scan does not
// alter the controller state and does not skip any native AI work.
//
// The scan is one controller: a controller of the motor is 0x1FE0 bytes -
// the stride of the engine's table of controllers (`ai_manager + 0x2B00`,
// 16 slots) - and the decision of the AI reads it at `+0x1DB0`, so a scan
// of that size stays inside the block.
//
// The decision happens many times a frame and the scan is two thousand
// words, so the scan runs twice a second and the log only says something
// when the references of a controller changed.
void Body::ProbeAIDecision(uint32_t controller) {
    static const bool enabled = [] {
        const char* value = std::getenv("BLACK_COOP_AI_PROBE");
        return value && value[0] != '\0' && value[0] != '0';
    }();
    if (!enabled || !Current() || !controller) return;

    const uint32_t frame = R32(layout::coop::kFrameCount);
    if (frame % 30 != 0) return;

    const uint32_t world = R32(layout::kWorld);
    const uint32_t actor = R32(controller + kAiActor);
    if (!world || !actor || R32(actor) != layout::coop::kActorVtable) return;

    const uint32_t protagonist = world + layout::kWorldPlayer;
    uint32_t hash = 2166136261u;
    uint32_t protagonist_refs = 0;
    uint32_t partner_refs = 0;
    uint32_t first_protagonist_offset = 0;
    uint32_t first_partner_offset = 0;
    for (uint32_t offset = 0; offset + 4 <= kAiSize; offset += 4) {
        const uint32_t value = R32(controller + offset);
        uint32_t kind = 0;
        if (value == protagonist) {
            kind = 1;
            if (!protagonist_refs) first_protagonist_offset = offset;
            ++protagonist_refs;
        } else if (actor_ && value == actor_) {
            kind = 2;
            if (!partner_refs) first_partner_offset = offset;
            ++partner_refs;
        }
        if (kind) {
            hash = (hash ^ offset ^ (kind << 24)) * 16777619u;
        }
    }

    static std::unordered_map<uint32_t, uint32_t> previous;
    const auto it = previous.find(controller);
    const bool changed = it == previous.end() || it->second != hash;
    previous[controller] = hash;
    if (!changed) return;

    // the target the controller is thinking of: the record of the brain, at
    // the end of the controller, and the actor in it.
    //
    // The line is written when the target changes, and not when the
    // references change: a soldier that keeps the same target says nothing
    // new, and a soldier that takes one says everything.
    const uint32_t target_record = controller + 0x1EF0;
    const uint32_t target = R32(target_record + 0x10);
    {
        static std::unordered_map<uint32_t, uint32_t> last_target;
        const auto it = last_target.find(controller);
        const bool moved = it == last_target.end() || it->second != target;
        last_target[controller] = target;
        if (moved) {
            LOGI("%s", FormatLog("ai_target", {{"controller", std::to_string(controller)},
                                                {"actor", std::to_string(actor)},
                                                {"target", std::to_string(target)},
                                                {"is_partner", (target == actor_ && actor_) ? "1" : "0"},
                                                {"is_protagonist", (target == R32(layout::kWorld) + layout::kWorldPlayer)
                                                                         ? "1"
                                                                         : "0"},
                                                {"frame", std::to_string(R32(layout::coop::kFrameCount))}})
                           .c_str());
        }
    }
    LOGI("%s", FormatLog("ai_probe", {{"what", "controller_refs"},
                                        {"controller", std::to_string(controller)},
                                        {"actor", std::to_string(actor)},
                                        {"target", std::to_string(target)},
                                        {"is_partner", (target == actor_ && actor_) ? "1" : "0"},
                                        {"protagonist_refs", std::to_string(protagonist_refs)},
                                        {"protagonist_offset", protagonist_refs ? std::to_string(first_protagonist_offset) : "none"},
                                        {"partner_refs", std::to_string(partner_refs)},
                                        {"partner_offset", partner_refs ? std::to_string(first_partner_offset) : "none"},
                                        {"frame", std::to_string(frame)}})
                   .c_str());
}

// The pawn can be turned off: BLACK_COOP_BODY_PHYSICS=0 leaves the body of
// the host a ghost, with no place in the table of the AI and no life. The
// name of the variable is older than the decision that the pawn has no
// body of physics (docs/COOP-PLANO.md, D1): it is kept so the scripts and
// the logs of the project still mean the same thing.
bool BodyPhysicsEnabled() {
    static const bool allowed = [] {
        // the variable turns the pawn OFF when the project wants the ghost
        const char* value = dev::Env("BLACK_COOP_BODY_PHYSICS");
        return !(value && value[0] == '0');
    }();
    return allowed;
}

// The pawn of the host: the body that shows the guest.
//
// The copy of the body that lives in the world of the HOST is the
// participant: the AI of the campaign can name it, and it has life. It has
// no body of physics: the guest owns its own movement, with the native
// collision of its own protagonist, and the pawn is put where the guest
// says its feet are (docs/COOP-PLANO.md, D1). The copy that lives in the
// world of the GUEST is presentation only: it shows the host's player.
//
// In PvP/TDM the body is not the pawn of the co-op: it is a remote player.
// The pawn's controller (the stub of the campaign's AI, at actor+0x324)
// makes the engine tick the actor and choose its clips by itself: the
// state switch of the record's state 1 asks the anim set for the stand,
// and the anim set answers with the soldiers' backward roll (SH_AR_S_560)
// now and then. The body rolls on the ground for two seconds and the layer
// draws the roll's native torso over the gait: the contortion (the torso
// upside down, the hands on the floor). It only happens on the host, the
// peer that installs the pawn's controller. In PvP the body is driven by
// our layer alone, the way the bodies of the guests are.
bool BodyIsPawn() {
    if (!BodyPhysicsEnabled()) return false;
    if (pvp::Enabled()) return false;
    return net::NetworkManager::Get().GetMode() == net::NetMode::Host;
}

// The soldiers of the level, as they are.
//
// A diagnostic for the question of the real actor: what does the engine
// give an actor of the campaign that the body of the partner does not
// have. It reads the fields of the actors of the level and changes nothing.
//
// The question that matters is the model: the actors of the same type of
// character share it, and the body would have to take it too. The log says
// how many actors point at the same model, so the sharing is visible.
void Body::ProbeLevelSoldiers() {
    static const bool enabled = [] {
        const char* value = std::getenv("BLACK_COOP_PROBE_SOLDIERS");
        return value && value[0] == '1' && value[1] == '\0';
    }();
    if (!enabled || !Current()) return;

    const uint32_t manager = R32(layout::coop::kActorManager);
    if (!manager) return;
    const uint32_t array = R32(manager + kActorListArray);
    if (!array) return;
    uint32_t capacity = R32(manager + kActorCapacity);
    if (capacity > 64) capacity = 64;

    // the protagonist, to read the soldiers against: its team and its feet
    if (const uint32_t world = R32(layout::kWorld)) {
        const uint32_t player = world + layout::kWorldPlayer;
        LOGI("%s", FormatLog("protagonist", {{"team", std::to_string(R32(player + kActorTeam))},
                                              {"pos", LogNumber(G<float>(player + 0xA0)) + "," +
                                                          LogNumber(G<float>(player + 0xA4)) + "," +
                                                          LogNumber(G<float>(player + 0xA8))},
                                              {"frame", std::to_string(R32(layout::coop::kFrameCount))}})
                       .c_str());
    }
    // how many actors point at the same model
    std::unordered_map<uint32_t, uint32_t> models;
    // and how many share the same anim set: the anim set is what decides the
    // appearance of a character, so the actors that share it are the actors
    // of the same type of character
    std::unordered_map<uint32_t, uint32_t> animsets;
    for (uint32_t i = 0; i < capacity; ++i) {
        const uint32_t other = R32(array + i * 4);
        if (!other) continue;
        const uint32_t model = R32(other + kActorModel);
        if (model) models[model]++;
        const uint32_t anim = R32(other + kActorAnim);
        if (anim) {
            const uint32_t set = R32(anim + kAnimSet);
            if (set) animsets[set]++;
        }
    }
    for (const auto& entry : animsets) {
        // the name of the clip that plays says what the character looks like
        std::string clip = "none";
        for (uint32_t i = 0; i < capacity; ++i) {
            const uint32_t other = R32(array + i * 4);
            if (!other) continue;
            const uint32_t anim = R32(other + kActorAnim);
            if (!anim) continue;
            if (R32(anim + kAnimSet) != entry.first) continue;
            clip = game::coop_anim::ClipOf(other);
            if (clip != "none") break;
        }
        LOGI("%s", FormatLog("chartype", {{"animset", std::to_string(entry.first)},
                                           {"actors", std::to_string(entry.second)},
                                           {"clip", clip.empty() ? "none" : clip},
                                           {"frame", std::to_string(R32(layout::coop::kFrameCount))}})
                       .c_str());
    }

    for (uint32_t i = 0; i < capacity; ++i) {
        const uint32_t other = R32(array + i * 4);
        if (!other) continue;
        if (R32(other + kActorType) != kTypeSoldier) continue;
        const uint32_t model = R32(other + kActorModel);
        LOGI("%s", FormatLog("soldier", {{"actor", std::to_string(other)},
                                         {"type", std::to_string(R32(other + kActorType))},
                                         {"model", std::to_string(model)},
                                         {"model_uses", std::to_string(models[model])},
                                         {"anim", std::to_string(R32(other + kActorAnim))},
                                         {"animset", std::to_string(R32(other + kActorAnim)
                                                                     ? R32(R32(other + kActorAnim) + kAnimSet)
                                                                     : 0)},
                                         {"controller", std::to_string(R32(other + kActorController))},
                                         {"unit", std::to_string(R32(other + kActorDescriptor))},
                                         {"flag_3ac", std::to_string(R32(other + 0x3AC))},
                                         {"flag_3ad", std::to_string(R32(other + 0x3AD))},
                                         {"no_physics", std::to_string(R32(other + 0x3AF))},
                                         {"speed", LogNumber(G<float>(other + kActorSpeed))},
                                         {"team", std::to_string(R32(other + kActorTeam))},
                                         {"col", [&] {
                                              const uint32_t rec = R32(other + kActorModel);
                                              const uint32_t obj = rec ? R32(rec + 0x34) : 0;
                                              const uint32_t a = obj ? R32(obj + 0x0C) : 0;
                                              const uint32_t m = a ? R32(a + 0x58) : 0;
                                              if (!m) return std::string("none");
                                              std::string out;
                                              for (uint32_t off : {0x30u, 0x70u, 0x90u, 0xB0u}) {
                                                  out += std::to_string(off) + ":" + LogNumber(G<float>(m + off)) + "/" +
                                                         LogNumber(G<float>(m + off + 4)) + "/" + LogNumber(G<float>(m + off + 8)) + ";";
                                              }
                                              return out;
                                          }()},
                                         {"health", LogNumber(G<float>(other + kActorHealth))},
                                         {"pos", LogNumber(G<float>(other + layout::coop::kActorPosition)) + "," +
                                                     LogNumber(G<float>(other + layout::coop::kActorPosition + 4)) + "," +
                                                     LogNumber(G<float>(other + layout::coop::kActorPosition + 8))},
                                         {"frame", std::to_string(R32(layout::coop::kFrameCount))}})
                       .c_str());
    }
}

// The body of the remote partner, on either peer.
//
// The actor comes from the pool of the manager and goes into the list of
// the living actors, the way `0x001DF340` does it. The identity stays at
// 0/0, the activation is not called, and the weapon is left empty: with no
// weapon the tick of the actor goes straight from the record to the clip.
bool Body::Create() {
    const uint32_t manager = R32(layout::coop::kActorManager);
    if (!manager) return false;
    if (manager_ && manager_ != manager) {
        // the level came again: its pooled actor is gone. The system-memory
        // animation blocks remain valid and can be reused for the next body.
        pose_context_.Reset();
        actor_ = 0;
        pawn_ai_ = false;
    }
    manager_ = manager;

    // The unit and animation set are immutable level resources. In the
    // arena they come directly from the loader's descriptor table; normal
    // co-op also supports finding them through a living soldier. Wait until
    // a compatible pair is resident before allocating the body's actor.
    uint32_t animset = 0;
    uint32_t unit = 0;
    int slot = -1;
    uint32_t mesh_mask[2] = {0, 0};
    if (!FindBodyResources(&animset, &unit, &slot, mesh_mask)) {
        if (failed_++ < 4) {
            LOGI("%s", FormatLog("body", {{"what", "create"},
                                          {"reason", "no_soldier"},
                                          {"manager", std::to_string(manager)}})
                           .c_str());
        }
        return false;
    }
    if (!R32(animset + kAnimSetClipTable)) {
        if (failed_++ < 4) {
            LOGI("%s", FormatLog("body", {{"what", "create"},
                                          {"reason", "no_anim_set"},
                                          {"manager", std::to_string(manager)}})
                           .c_str());
        }
        return false;
    }

    // Allocate persistent animation blocks before mutating the engine's live
    // actor list. Reuse them across retries so a transient allocation failure
    // cannot strand a pooled actor or leak one block per frame.
    if (!anim_) anim_ = mem::AllocSystem(kAnimSize, 16);
    if (!controller_) controller_ = mem::AllocSystem(kAiSize, 16);
    if (!clip_resource_) clip_resource_ = mem::AllocSystem(kClipSize, 16);
    if (!anim_ || !controller_ || !clip_resource_) {
        if (failed_++ < 4) {
            LOGI("coop: body_create_failed reason=no_memory anim=0x%08X controller=0x%08X clip=0x%08X",
                 anim_, controller_, clip_resource_);
        }
        return false;
    }
    std::memset(HostPtr(anim_), 0, kAnimSize);
    std::memset(HostPtr(controller_), 0, kAiSize);
    std::memset(HostPtr(clip_resource_), 0, kClipSize);

    // The AI controller of the body is not copied: copying a block that
    // belongs to the AI table of a soldier of the level into the body would
    // leave two controllers with the same block, and the engine's own code
    // would touch one through the other. The body drives its own animation
    // with the three calls of the tail of the tick of the actor.

    // The blocks of the bone matrices. The engine's constructor of the
    // animation controller gives the controller five of them, each one two
    // matrices, and the attach of the engine sets them with the identity
    // basis. A controller without them has no skeleton: the character comes
    // out collapsed and lying on the floor. The blocks are allocated here,
    // once, and the body keeps them for its whole life.
    for (uint32_t& bone : bones_) {
        if (!bone) bone = mem::AllocSystem(kAnimBoneSize, 16);
        if (!bone) {
            if (failed_++ < 4) {
                LOGI("coop: body_create_failed reason=no_bones");
            }
            return false;
        }
    }
    for (int i = 0; i < kAnimBoneBlocks; ++i) {
        std::memset(HostPtr(bones_[i]), 0, kAnimBoneSize);
        W32(anim_ + kAnimBones + static_cast<uint32_t>(i) * 4, bones_[i]);
    }

    // The slot of the body in the table of the anim controllers.
    //
    // The anim set's methods find the controller they work on through the
    // "current controller" of the table, and that is a SLOT: the
    // controller is the one the array of the slots holds. A body that
    // works through a slot that holds another controller animates that
    // controller, and its bones come out as the bones of somebody else.
    //
    // The level fills every slot (measured: no slot is ever free), so the
    // body has none of its own. It borrows the slot of the soldier it was
    // made from - the slot of the same character type - for the length of
    // its own calls, on the engine thread, and puts the soldier's
    // controller back right after (LendSlot / ReturnSlot).
    //
    // ON by default (BLACK_COOP_BODY_LEND_SLOT=0 turns it off, and the body
    // animates through the slot zero, another character type's controller).
    // The soldiers that died in the advance of their clips with this on died
    // of two other things, both fixed: the idle variation the body drew
    // (`SH_AR_S_003`) and the memory the attach gave the body's clip, which
    // was a soldier's (the hook of sub_00093F50).
    static const bool lend_slot = [] {
        const char* value = std::getenv("BLACK_COOP_BODY_LEND_SLOT");
        return !(value && value[0] == '0');
    }();
    slot_ = lend_slot ? slot : -1;
    W32(anim_ + kAnimSlot, slot_ >= 0 ? static_cast<uint32_t>(slot_) : 0);
    W32(anim_ + kAnimSlotOther, 0);

    // The engine's context is needed only from here on: the calls below
    // mutate the guest memory of the body.
    X86Context& ctx = CurrentContext();

    // The clip of the controller. The attach of the engine writes the anim
    // set into the clip, so the clip has to be there before the attach: a
    // controller without a clip would have the engine write to the null
    // page. The clip of the body is its own, because a clip of the level
    // would be shared with the soldier that plays it and the two would
    // fight over the fade.
    W32(anim_ + kAnimClip, clip_resource_);

    // Construct the clip's bone records with unit scale, as the native
    // animation-controller constructor does. A zero-filled clip collapses
    // the skeleton even when its time and clip name advance correctly.
    ctx.ecx = clip_resource_;
    CallGuest(ctx, 0x00016300, {});

    // one actor out of the pool
    ctx.edx = manager + kActorPool;
    const uint32_t actor = CallGuest(ctx, kPoolPop, {});
    if (!actor) {
        if (failed_++ < 4) {
            LOGI("%s", FormatLog("body", {{"what", "create"}, {"reason", "no_actor"}}).c_str());
        }
        return false;
    }

    // and out of the pool, into the list of the living actors of the
    // manager: the engine's own call, the one `0x001DF340` makes. Being in
    // that list is what makes the engine walk the body: the draw walk
    // (`0x00180AA0`) and the lookup of the level script (`0x001B9DB0`) both
    // walk it.
    //
    // The engine does not tick the body: the tick of a living actor is
    // dispatched by the AI, and the body has no AI controller
    // (`actor+0x324` stays zero), so the tick of the actor returns at
    // `0x001F0DCB`, before the model of the actor is read. That is why the
    // body needs no model of its own.
    ctx.esi = manager + kActorLiveList;
    ctx.ebx = actor;
    const uint32_t added = CallGuest(ctx, kListAdd, {});
    if (!added) {
        // the list is full: the actor goes back to the pool and the body
        // tries again on the next frame. The release takes the actor first
        // and the manager second (`x86_recomp.50.cpp:13099`: `mov ebp,
        // [esp+0x10]`, o primeiro argumento da pilha).
        CallGuest(ctx, kRelease, {manager, actor});
        if (failed_++ < 4) {
            LOGI("%s", FormatLog("body", {{"what", "create"},
                                          {"reason", "list_full"},
                                          {"manager", std::to_string(manager)}})
                           .c_str());
        }
        return false;
    }

    // the identity of the level stays at 0/0: the body is not a script
    // object, so the level script never gets a handle on it and the matcher
    // of the objectives never matches it
    W32(actor + kActorKeyA, 0);
    W32(actor + kActorKeyB, 0);
    W32(actor + layout::coop::kActorGeneration, 0);
    W32(actor + kActorType, kTypeSoldier);
    W32(actor + kActorState, 0);      // alive
    W32(actor + kActorWeapon, 0);     // no weapon: the tick goes straight to the clip
    W32(actor + kActorController, 0); // no AI: the body drives its own animation
    W32(actor + kActorRecord + kRecordState, pvp::Enabled() ? kStateAim : kStateStand);
    // The group of the actor is the level it belongs to, and the walk that
    // takes a level away (`0x001DA2F0`) looks for the actors of that group.
    // The body belongs to no level: the group is a value no level uses, so
    // the body is never taken away with the level of the host.
    W32(actor + kActorGroup, 0xFFFFFFFF);
    // No place in the table of the AI until the pawn takes one: an actor of
    // the pool keeps the place of whoever had it before, and the release of
    // the actor would take that place out of the table
    // (`0x001ABCC0` reads `actor+0x378`).
    W32(actor + kActorAiSlot, 0xFFFFFFFF);
    // The body is a ghost: it has a life, so a stray shot does not turn it
    // into a corpse (the routine of the death would put it in the list of
    // the dead and would touch the flags of the mission).
    G<float>(actor + kActorHealth) = kGhostLife;

    // the three rows of the matrix are the axes of the actor: the identity,
    // as the activation writes them
    std::memcpy(HostPtr(actor + layout::coop::kActorBasis), HostPtr(0x002ACE70), 48);
    std::memcpy(HostPtr(actor + layout::coop::kActorPosition), HostPtr(0x002F4390), 16);

    // the unit of the level of a soldier of the level: the bone update of
    // the animation reads it, and the attach of the animation controller
    // reads it with no null test
    W32(actor + kActorDescriptor, unit);
    // The skin's meshes are immutable level resources; its material commands
    // are per actor. The pool constructor supplies these two independent
    // buffers, but activation normally fills them from the unit template.
    const uint32_t resource = R32(unit);
    const uint32_t material_bytes = resource ? R32(resource + 0x3C) : 0;
    const uint32_t command_bytes = resource ? R32(resource + 0x44) : 0;
    if (!resource || !R32(actor + 0x34C) || !R32(actor + 0x350) ||
        material_bytes > G<uint16_t>(actor + 0x37C) || command_bytes > G<uint16_t>(actor + 0x37E)) {
        CallGuest(ctx, kRelease, {manager, actor});
        LOGE("coop: body_create_failed reason=skin_buffers materials=%u commands=%u", material_bytes, command_bytes);
        return false;
    }
    std::memcpy(HostPtr(actor + 0x60), HostPtr(resource), 16);
    ctx.edx = actor;
    CallGuest(ctx, 0x001C5C60, {});
    G<float>(actor + 0xC0) = 1.0f;
    G<float>(actor + 0x2FC) = 1.0f;
    W32(actor + 0x348, 0);  // the model of the detail: there is none
    W32(actor + 0x3A8, 0);  // and the flag that says there is one
    // Which meshes of the unit are drawn: the draw of a character
    // (`sub_001C5B40`) draws the mesh i only when the bit i of this 64-bit
    // mask is on. The pool gives zero, and a body with no bit on was a body
    // the engine drew without drawing anything - the reason the partner was
    // never seen. The body shows the meshes the soldier it was made from
    // shows (measured: 4, the mesh 2).
    W32(actor + kActorMeshMask, mesh_mask[0]);
    W32(actor + kActorMeshMask + 4, mesh_mask[1]);

    // The collider of the body: its own, made the way the factory of the
    // actors of the campaign makes it (`0x001DF421`).
    //
    // `actor+0xB4` is not a shared resource of the level: it is a record of
    // a pool of twenty (`[0x002D45F4] + 0x2320`, stride 0x50, the in-use
    // bytes at `+0x2960`), one per actor, that `sub_000DF400` takes and
    // `sub_000DF120` fills (it writes `actor+0xB4`). The release of an actor
    // (`0x001DA1A0`) gives it back with `sub_000DBBE0`. Borrowing the record
    // of a soldier was a use after free waiting: the soldier's release gave
    // the record back while the body still pointed at it, and the body's
    // release gave back the soldier's record. And the raycast of the world
    // (`0x001CDDE0`) needs the record: an actor without one makes it walk a
    // pointer that is not there.
    //
    // `sub_000DF400` does not check the pool: with no record free it fills
    // the null page. The body checks first, and waits for a free one.
    if (!TakeCollider(ctx, actor)) {
        CallGuest(ctx, kRelease, {manager, actor});
        if (failed_++ < 4) {
            LOGI("%s", FormatLog("body", {{"what", "create"}, {"reason", "no_collider"}}).c_str());
        }
        return false;
    }

    // The registration of the body in the world of the engine: this is
    // what makes the engine draw it.
    //
    // The draw of a character does not go through the list of the living
    // actors: it goes through the list of the render objects of the world
    // (`world+0x4968`), and the callback of that list
    // (`0x001B7440`) is what calls the renderer of the character
    // (`0x001C6150`). An actor that is in the list of the living actors
    // and is not in the list of the render objects is a body that nobody
    // sees - the body was standing in the world, in the right place, and
    // the screen showed nothing.
    //
    // The registration is the engine's own (`0x001CE1F0`), the one the
    // factory of the actors of the campaign makes (`0x001DF42F`). It links
    // the render object of the actor - which lives inside the actor, at
    // `actor+0x20` - into the list of the world, and it writes the
    // back-pointer of the object (`actor+0x54`), which the callback reads
    // to find the actor.
    //
    // The registration also puts the body in the list of the objects of the
    // world (`world+0x5CB4`), and the world walks that list once a frame
    // to move the objects. The body is moved by the co-op, not by the
    // world, so the two fields the world moves it with are put at zero.
    const uint32_t world = R32(layout::kWorld);
    if (!world) {
        CallGuest(ctx, kRelease, {manager, actor});
        LOGE("coop: body_create_failed reason=no_world");
        return false;
    }
    // The light of the character: `actor+0x2C8`, twelve bytes that the draw
    // of a character (`sub_001C5B40`) hands to every mesh of skin. The
    // activation fills them with the engine's own routine (`0x001D6410`,
    // from `0x001DA9C3`), which reads the light of the level under the
    // feet; the body does it in LightBody, when it is made and as it moves.
    G<float>(actor + 0x190) = 0.0f;
    G<float>(actor + 0x2DC) = 0.0f;
    LightBody(actor);
    // Surgical registration: put the render object of the body into the
    // list of the render objects of the world (`world+0x4960`), so that the
    // character renderer is called for it, without putting it in the list
    // of the objects of the world (`world+0x5CB4`) that the world walks
    // once a frame to move the objects. The body is moved by the co-op,
    // not by the world.
    //
    // sub_000C4240 is cdecl (`ret 0x08`): EAX = the render object
    // (actor+0x20), ECX = the sixteen bytes it copies into the object,
    // [esp+4] = the list (world+0x4960: the head is at +8) and [esp+8] = the
    // owner, written at object+0x34. The engine's own registration
    // (`0x001CE1F0`, inlined) copies the bounding sphere of the actor in
    // world space, which `sub_00015930` makes (ESI = the actor, EDI = where
    // it goes) out of the sphere at `actor+0x60` and the matrix at
    // `actor+0x70`.
    //
    // The two arguments used to be the other way round: the routine took
    // the actor for the list and walked `actor+8`, the identity the body
    // keeps at zero, and the guest died at the address four.
    //
    // ON by default (BLACK_COOP_BODY_RENDER_REG=0 turns it off, and the
    // partner is shown by its tag only). The engine draws the body as a
    // soldier with the mask of the meshes, the light and its own poses.
    static const bool register_render = [] {
        const char* value = std::getenv("BLACK_COOP_BODY_RENDER_REG");
        return !(value && value[0] == '0');
    }();
    static uint32_t sphere = 0;
    if (register_render) {
        if (!sphere) sphere = mem::AllocSystem(16, 16);
        if (!sphere) {
            CallGuest(ctx, kRelease, {manager, actor});
            LOGE("coop: body_create_failed reason=no_memory_sphere");
            return false;
        }
        ctx.esi = actor;
        ctx.edi = sphere;
        CallGuest(ctx, kBoundingSphere, {});
        ctx.eax = actor + 0x20;
        ctx.ecx = sphere;
        CallGuest(ctx, kRenderRegister, {world + 0x4960, actor});
    } else {
        // Not in the list of the render objects. The release of the actor
        // (`sub_001BEB40`, from `0x001DA20E`) takes the render object out of
        // that list by hand when it has no owner of its list
        // (`object+0x10`): it writes the next node into the previous one
        // (`object+0x18`) and the previous one into the next (`object+0x14`).
        // A node that was never linked has zeros there and the guest died
        // at the address zero at the end of the mission. A node that points
        // at itself makes the unlinking write itself into itself.
        const uint32_t node = actor + 0x20 + 0x14;
        W32(actor + 0x20 + 0x10, 0);
        W32(node, node);
        W32(actor + 0x20 + 0x18, node);
    }
    // The body has no body of physics, and the flag that says so is the
    // one the engine itself uses (`actor+0x3AF`). The anim set of the
    // character type gives the actor a physics body (`0x0017AD70`), and
    // with the flag on it does not: the body is a ghost and the engine
    // never asks the physics about it.
    W32(actor + 0x3AF, 1);
    // The flags of the physics stay off: the body has no body of physics,
    // and the tick of the actor would ask the physics for one that is not
    // there.
    if (BodyIsPawn()) {
        // The place of the partner in the table of the AI.
        //
        // The AI does not look for what to shoot in the world: it looks at
        // a list of candidates that is built by hand - the protagonist and
        // the actors of the other controllers of the AI. The partner is in
        // neither, so the AI would never see it, and the capsule would
        // only make the bullet land.
        //
        // The place is the engine's own: the routine that allocates it is
        // the one the engine uses for an actor of the campaign, and it
        // writes the actor in the table. The partner does not think - it
        // has no controller in the table of the controllers - it is only
        // nameable, which is what the AI needs to offer it.
        const uint32_t ai = R32(0x002D1988);
        if (ai) {
            X86Context& slot_ctx = CurrentContext();
            slot_ctx.edx = ai + 0xFA8;
            const uint32_t slot = CallGuest(slot_ctx, 0x001880C0, {actor});
            if (slot < 64) {
                W32(actor + kActorAiSlot, slot);
                LOGI("coop: body_ai_slot actor=0x%08X slot=%u", actor, slot);
            }
        }
        // The team of the protagonist: the soldiers of the campaign treat
        // the partner the way they treat the player, which is what a
        // second participant is.
        const uint32_t world = R32(layout::kWorld);
        if (world) W32(actor + kActorTeam, R32(world + layout::kWorldPlayer + kActorTeam));

    }
    W32(actor + 0x3AC, 0);
    W32(actor + 0x3AD, 0);

    // The clip of the controller. The attach of the engine writes the anim
    // set into the clip, so the clip has to be there before the attach: a
    // controller without a clip would have the engine write to the null
    // page. The clip of the body is its own, because a clip of the level
    // would be shared with the soldier that plays it and the two would
    // fight over the fade.
    //
    // The clip has to be the size of the engine's clip (kClipSize): the
    // attach and the advance of a clip write and read the whole of it (the
    // twelve matrices of the pose at +0x1D0, the tracks at +0x8C and the
    // state of the blend at +0x950..+0x9C8), so a clip that is smaller
    // makes the engine walk over the memory that follows it. That is what
    // killed the body: with a clip of 0x200 bytes the engine wrote the
    // twelve matrices of the pose (0x780 bytes from +0x1D0) over the
    // allocations that follow the clip, and the advance of the clip read
    // the pointers of its tracks from there - one of them was zero and the
    // guest died in it (`sub_0009B360`, x86_recomp.15.cpp:24591).
    //
    // The controller, the clip and the AI block are the persistent members
    // allocated above. They have to be the same blocks the attach is given:
    // a clip written into a controller the attach does not know about leaves
    // the attached controller without a clip, and the engine writes to the
    // null page.
    //
    // The clip table of the anim set goes into the clip before the attach.
    // The advance of a clip resolves the tracks of the clip it switches to
    // through it: without it the body lives until the anim set picks a clip
    // it had not played yet (the idle `SH_AR_S_003`, ~14 s in) and the
    // advance reads a track out of a null table (`sub_0009AA80`).
    W32(clip_resource_ + kClipAnimSet, R32(animset + kAnimSetClipTable));
    // Attach stores actor at anim+0 and reads its descriptor at actor+0x320.
    // There is no descriptor field at anim+0x320 (outside this allocation).

    // The attach of the engine registers the controller in the global table
    // of the anim controllers, in the slot that the controller claims
    // (`anim+0xAC`). The body has no slot of its own: the table has
    // sixteen entries and the level fills every one of them, and the body
    // does not need a slot - it drives its own animation, with the three
    // calls of the tail of the tick of the actor.
    //
    // The attach would still write in the table, in the slot zero, and it
    // would take the controller of another character type and reset the
    // "current controller" of the anim set. What it changes in the table is
    // put back after it: the body is a ghost that the engine does not tick,
    // and the table belongs to the characters of the level.
    uint32_t lent[3];
    LendSlot(lent);

    // The flags of the controller are the ones the engine's constructor
    // sets: the flag that says the clip is running (`anim+0x234`), and the
    // four that say the controller is alive (`0xB4`, `0xB5`, `0xBA` and
    // `0xBB`). The choice of the anim set only runs when the first is on.
    G<uint8_t>(anim_ + 0x234) = 1;
    G<uint8_t>(anim_ + 0xBB) = 1;
    G<uint8_t>(anim_ + 0xB4) = 1;
    G<uint8_t>(anim_ + 0xB5) = 1;
    G<uint8_t>(anim_ + 0xBA) = 1;

    ctx.eax = actor;
    ctx.esi = anim_;
    // The memory of the clip is the body's own (sub_00093F50 below).
    own_params_at_ = 0;
    frames_since_step_ = 0xFFFF;
    g_body_attaching = true;
    CallGuest(ctx, kAnimAttach, {animset});
    g_body_attaching = false;

    ReturnSlot(lent);

    // The controller that the anim set's own choice reads. It is not the
    // controller of the actor: the actor has none, so the tick of the engine
    // leaves the body alone. The choice only reads the mode of the hit state
    // of the controller, and the mode 0 is the one that lets the speed of
    // the actor decide whether the body walks.
    W32(controller_ + kAiActor, actor);  // the actor of the controller
    W32(controller_ + kAiMode, 0);       // the mode that lets the speed decide
    W32(controller_ + kAiBrain, 0xFFFFFFFF);  // no brain: the AI does not think
    pawn_ai_ = false;
    path_frames_ = 0;
    if (BodyIsPawn() && combat::PawnAiEnabled()) InstallPawnController(actor);

    actor_ = actor;
    gun_given_ = false;
    gun_entry_ = gun_node_ = requested_gun_ = 0;
    gun_bone_ = -1;
    have_shot_geometry_ = effects_pending_ = false;
    fresh_remote_shot_ = false;
    flash_left_.store(0.0f, std::memory_order_relaxed);
    // Activation loads the same muzzle effect resource for native soldiers
    // at 0x001DA8B7. The body keeps its weapon object empty.
    if (!flash_actor_) flash_actor_ = mem::AllocSystem(0x400, 16);
    if (flash_actor_) std::memset(HostPtr(flash_actor_), 0, 0x400);
    const X86Context flash_saved = ctx;
    const uint32_t resources = R32(0x002D45D8);
    if (resources) W32(actor_ + 0x35C, CallGuest(ctx, 0x001F83E0,
                                             {resources, 0xA06B0000, 0x54461526}));
    ctx = flash_saved;
    animset_ = animset;
    created_++;
    speed_ = 0.0f;
    // the time of the shot is NOT reset: a shot that arrived before the
    // body was made is played now
    clip_.clear();
    clip_changes_ = 0;
    LOGI("%s", FormatLog("body", {{"what", "created"},
                                  {"actor", std::to_string(actor)},
                                  {"anim", std::to_string(anim_)},
                                  {"animset", std::to_string(animset)},
                                  {"unit", std::to_string(R32(actor + kActorDescriptor))},
                                  {"live", std::to_string(LiveCount(manager))},
                                  {"slot", std::to_string(LiveSlot(manager, actor))},
                                  {"mode", net::NetworkManager::Get().GetMode() == net::NetMode::Host ? "host" : "client"},
                                  {"bones", "own"},
                                  {"pawn_ai", pawn_ai_ ? "1" : "0"},
                                  {"threshold", LogNumber(G<float>(0x00295CE4))}})
                   .c_str());
    return true;
}

// A compatible third-person rig: the host template on a guest, resident
// Veblensk resources in the arena, or a soldier's resources in normal co-op.
// The unit, animation set and visible mesh must belong to the same character.
bool Body::FindBodyResources(uint32_t* animset, uint32_t* unit, int* slot, uint32_t mesh_mask[2]) const {
    // Veblensk arena: the loader owns these descriptors even with no soldiers.
    // 0x001C4C30 fills 44 records at manager+0x7A20 (stride 0x40).
    // Team 0 (Black Ops): Descriptor 30 (BC1_TOM, blue tactical uniform in StLevel.bin).
    // Team 1 (Seventh Wave): Descriptor 36 (bc1_rg1_mil, brown militia uniform in StUnit01.bin),
    // with fallback to Descriptor 39 (bc1_lr1_mil, khaki/brown militia in StLevel.bin).
    if (pvp::Enabled() || native_body_) {
        const uint32_t manager = R32(layout::coop::kActorManager);
        const uint32_t table = R32(kAnimTable);
        if (!manager || !table) return false;

        const uint8_t remote = RemoteId();
        const uint8_t team = mp::ModeManager::Get().GetTeam(remote);
        if (team == 0) {
            const auto descriptor = manager + 0x7A20 + 30 * 0x40;
            const auto resource = R32(descriptor);
            if (!resource || !mem::IsCommitted(resource) || R32(descriptor + 4) != 30 ||
                R32(descriptor + 8) != 6 || R32(resource + 0x24) != 3)
                EnsureBlackOpsBodyResource(manager);
        }
        const uint32_t candidates[2] = {
            (team == 1) ? 36u : 30u,
            (team == 1) ? 39u : 29u,
        };

        uint32_t desc_index = 0;
        uint32_t descriptor = 0;
        uint32_t resource = 0;
        uint32_t type = 0;
        for (uint32_t candidate : candidates) {
            const uint32_t d = manager + 0x7A20 + candidate * 0x40;
            const uint32_t r = R32(d);
            const uint32_t t = R32(d + 8);
            if (r && mem::IsCommitted(r) && R32(d + 4) == candidate &&
                (t == 0 || t == 6) && R32(r + 0x24) == 3) {
                desc_index = candidate;
                descriptor = d;
                resource = r;
                type = t;
                break;
            }
        }
        if (!descriptor || !resource) return false;

        // Both Black Ops (type 6) and Militia (type 0) share the 25-bone GAME_RIG skeleton.
        // Bind animset 6 so all players share the calibrated skeleton and clip table.
        uint32_t set = table + 0xF8 + 6 * 0x60;
        uint32_t clips = R32(set + kAnimSetClipTable);
        if (!clips || !mem::IsCommitted(clips)) {
            set = table + 0xF8 + type * 0x60;
            clips = R32(set + kAnimSetClipTable);
        }
        const uint32_t slots = R32(table + kAnimTableArray);
        const uint32_t defaults = R32(table + 0x8FC);
        if (!clips || !mem::IsCommitted(clips) || !slots || !defaults || !R32(defaults)) return false;
        *animset = set;
        *unit = descriptor;
        *slot = 2;
        mesh_mask[0] = 1u << 2;
        mesh_mask[1] = 0;
        LOGI("pvp: body_resource player=%u team=%u desc_index=%u descriptor=%08X set=%08X slot=2 mask=4 source=resident",
             remote, team, desc_index, descriptor, set);
        return true;
    }
    // The client's soldiers are frozen copies of the level's start: the
    // host's mould comes first (docs/COOP-CLIENTE.md).
    if (client::Enabled() && HostTemplate(animset, unit, slot, mesh_mask)) return true;
    // The protagonist uses first-person arms (FP_*), not a full character.
    // A remote player needs the third-person soldier rig and its descriptor.
    const uint32_t manager = R32(layout::coop::kActorManager);
    if (!manager) return false;
    const uint32_t array = R32(manager + kActorListArray);
    if (!array) return false;
    uint32_t capacity = R32(manager + kActorCapacity);
    if (capacity > 64) capacity = 64;
    for (uint32_t i = 0; i < capacity; i++) {
        const uint32_t other = R32(array + i * 4);
        if (!other || other == actor_) continue;
        if (R32(other + kActorType) != kTypeSoldier) continue;
        const uint32_t anim = R32(other + kActorAnim);
        if (!anim) continue;
        const uint32_t set = R32(anim + kAnimSet);
        if (!set) continue;
        const uint32_t descriptor = R32(other + kActorDescriptor);
        if (!descriptor) continue;
        const uint32_t claimed = R32(anim + kAnimSlot);
        if (claimed >= kAnimSlotCount) continue;
        *animset = set;
        *unit = descriptor;
        *slot = static_cast<int>(claimed);
        mesh_mask[0] = R32(other + kActorMeshMask);
        mesh_mask[1] = R32(other + kActorMeshMask + 4);
        return true;
    }
    // No soldier of its own: the guest simulates none (docs/COOP-CLIENTE.md).
    // The mould comes from the host.
    return HostTemplate(animset, unit, slot, mesh_mask);
}

// The host's mould goes out once a round: the one of the host's own body of
// the partner, the body the host draws. The first soldier of the list can be
// one whose meshes are all off (measured: a mask of zero), and a body made
// out of it is drawn with nothing.
void Body::PublishTemplate() {
    if (template_published_ && template_epoch_ == epoch_) return;
    if (!actor_ || !animset_) return;
    const uint32_t animset = animset_;
    const uint32_t unit = R32(actor_ + kActorDescriptor);
    const int slot = slot_;
    const uint32_t mask[2] = {R32(actor_ + kActorMeshMask), R32(actor_ + kActorMeshMask + 4)};
    if (slot < 0 || !R32(animset + kAnimSetClipTable) || !unit || !R32(unit) || !(mask[0] | mask[1])) return;
    net::coop::Event event;
    event.state.start_epoch = epoch_;
    event.state.event_type = static_cast<uint8_t>(net::coop::EventType::BodyTemplate);
    event.state.extra = animset;
    event.state.native_a = unit;
    event.state.native_b = R32(unit);
    event.state.event_id = static_cast<uint32_t>(slot);
    event.state.activation.arg6 = mask[0];
    event.state.activation.arg7 = mask[1];
    event.state.hit_state = R32(animset + kAnimSetClipTable);
    template_published_ = true;
    template_epoch_ = epoch_;
    LOGI("coop: body what=template side=host epoch=%u animset=%08X unit=%08X slot=%d mask=%08X/%08X", epoch_, animset,
         unit, slot, mask[0], mask[1]);
    if (publisher_) publisher_(event);
}

// The host's mould, used only when the words the host read are the words
// here: the level's data is at the same addresses in the two processes, and
// a mould that does not match is never used.
bool Body::HostTemplate(uint32_t* animset, uint32_t* unit, int* slot, uint32_t mesh_mask[2]) const {
    const Template& mould = host_template_;
    if (!mould.valid || mould.slot >= kAnimSlotCount) return false;
    if (!mem::IsCommitted(mould.animset) || !mem::IsCommitted(mould.unit)) return false;
    if (R32(mould.animset + kAnimSetClipTable) != mould.clip_table || !mould.clip_table) return false;
    if (R32(mould.unit) != mould.resource || !mould.resource) return false;
    *animset = mould.animset;
    *unit = mould.unit;
    *slot = static_cast<int>(mould.slot);
    mesh_mask[0] = mould.mesh_mask[0];
    mesh_mask[1] = mould.mesh_mask[1];
    return true;
}

// The partner's state, as the network has it.
//
// The guest's own player is not in the list of the network: the list holds
// the other side. The position of the list is the interpolated one, so the
// speed of the partner does not step with the packets.
// The partner, as the body sees it.
//
// The body follows the pose that the HOST confirmed. The client does not
// say where anybody is: the guest says what it wants to do, and the host
// says where that became. So:
//
//   on the host, the body shows the guest, and it follows the pose the
//   host owns for the guest;
//   on the guest, the body shows the host, and it follows the pose the
//   host published.
//
// There is no fallback to the state that the client reported. That state
// is where the authority was inverted, and the body is the one place where
// it showed.
//
// The angles of the pose are in the convention of the engine: the degrees,
// the left positive, the down positive. The body works in radians, with
// the right positive and the up positive, so the pitch changes its sign
// here and the yaw does not.
Body::PartnerState Body::Partner() const {
    if (IsRemoteProxy()) {
        PartnerState state;
        net::PlayerSample remote;
        if (net::NetworkManager::Get().GetPlayerState(remote_id_, &remote) && remote.has_state) {
            state.position[0] = remote.state.pos[0];
            state.position[1] = remote.state.pos[1];
            state.position[2] = remote.state.pos[2];
            state.yaw = remote.state.yaw;
            state.pitch = remote.state.pitch;
            state.speed = remote_speed_;
            state.flags = remote.state.flags;
            state.valid = true;
            state.source = "net";
        }
        return state;
    }
    if (native_body_) return explicit_probe_pose_;
    PartnerState state;

    const uint32_t world = R32(layout::kWorld);
    if (!world) return state;

    if (net::NetworkManager::Get().GetMode() == net::NetMode::Host) {
        // The host owns the pose of the guest: it integrated the intent it
        // drained into it.
        const game::coop::PartnerPose pose = game::coop::World::Get().Partner();
        state.position[0] = pose.position[0];
        state.position[1] = pose.position[1];
        state.position[2] = pose.position[2];
        state.yaw = pose.yaw * kDegreesToRadians;
        state.pitch = -pose.pitch * kDegreesToRadians;
        state.speed = pose.speed;
        state.flags = pose.flags;
        state.valid = true;
        state.source = "host";
        return state;
    }

    // The guest waits for the pose the host published. Until it arrives
    // the body has no partner to show: it does not fall back to the place
    // the client itself reported.
    net::coop::PlayerPose published;
    if (!Adapter::Get().Session().GetLastPlayerPose(0, &published)) return state;
    state.position[0] = published.state.position[0];
    state.position[1] = published.state.position[1];
    state.position[2] = published.state.position[2];
    state.yaw = published.state.yaw * kDegreesToRadians;
    state.pitch = -published.state.pitch * kDegreesToRadians;
    state.speed = published.state.speed;
    state.flags = published.state.flags;
    state.valid = true;
    state.source = "net";
    return state;
}

// The place of the partner, as the body sees it.
bool Body::PartnerPlace(float position[3], float* speed, uint32_t* flags) const {
    const PartnerState state = Partner();
    if (!state.valid) return false;
    for (int i = 0; i < 3; ++i) position[i] = state.position[i];
    if (speed) *speed = state.speed;
    if (flags) *flags = state.flags;
    return true;
}

// The body is still the one this layer made.
// The pawn's permanent controller (stage 3, A1). The body's own controller
// block is the controller: it is zeroed at Create, carries the pawn at +0x8C,
// the mode 0 at +0x90 (every test of the target's controller is `== 1`, and
// the body's animation needs 0) and no brain at +0x280. Its vtable only
// returns, so the native code that notifies or detaches a controller
// (`+0x08`, `+0x10`) does nothing to the pawn.
void Body::InstallPawnController(uint32_t actor) {
    if (!stub_vtable_) stub_vtable_ = mem::AllocSystem(kStubVtableSize, 16);
    if (!stub_vtable_ || !controller_) return;
    for (uint32_t i = 0; i < kStubVtableSize; i += 4) W32(stub_vtable_ + i, kGadgetRet);
    W32(stub_vtable_ + 0x10, kGadgetRet10);
    W32(controller_, stub_vtable_);
    W32(controller_ + kAiActor, actor);
    W32(controller_ + kAiMode, 0);
    W32(controller_ + kAiBrain, 0xFFFFFFFF);
    W32(actor + kActorController, controller_);
    pawn_ai_ = true;
    LOGI("coop: pawn_ai what=controller actor=%08X controller=%08X vtable=%08X slot=%d collider=%08X/%08X/%08X",
         actor, controller_, stub_vtable_, static_cast<int32_t>(R32(actor + kActorAiSlot)), R32(actor + 0xB4),
         R32(actor + 0xB8), R32(actor + 0xBC));
}

uint32_t Body::AiPawn() const {
    if (!pawn_ai_ || !actor_ || R32(actor_ + kActorController) != controller_) return 0;
    return actor_;
}

bool Body::PawnPath(float from[3], float to[3]) const {
    if (!actor_ || path_frames_ < 2) return false;
    for (int i = 0; i < 3; ++i) {
        from[i] = path_from_[i];
        to[i] = path_to_[i];
    }
    return true;
}

// The pawn's radial record, the way `sub_001CE790` delivers it
// (0x1CE799-0x1CE812): while it is pending, the delay goes down a tick at a
// time, and at zero the record is delivered and is no longer pending. The
// delivery is the guest's: the host sends it as a PartnerHurt of kind 2 and
// the pawn's own life is not touched.
void Body::DeliverPawnRadial() {
    const uint32_t record = actor_ + kActorRadialRecord;
    if (!G<uint8_t>(actor_ + kActorRadialPending)) return;
    uint8_t& delay = G<uint8_t>(record + kRadialDelay);
    if (delay > 0) --delay;
    if (delay != 0) return;
    G<uint8_t>(actor_ + kActorRadialPending) = 0;
    combat::Hurt hurt;
    hurt.kind = combat::HurtKind::kRadial;
    for (int i = 0; i < 3; ++i) hurt.pos[i] = G<float>(record + i * 4);
    combat::DirectionFrom(hurt.pos, target_position_, hurt.dir);
    hurt.damage = G<float>(record + kRadialDamage);
    hurt.radius = G<float>(record + kRadialRadius);
    hurt.type = R32(record + kRadialType);
    hurt.flags = R32(record + kRadialFlag);
    combat::SendHurt(hurt);
}

extern uint32_t g_native_death_actor;  // mp_world.cpp, the damage override

// The soldiers' own death for a remote player's body: the engine's damage
// routine with a lethal hit, pushed away from the killer. It plays the
// soldiers' dying clips and drops the body as a ragdoll, which the custom
// body.bca pose could not. The actor leaves the body (actor_ = 0) and stays
// as a corpse until the player's next life (ReleaseCorpse).
bool Body::NativeDeath(uint32_t life) {
    // Experimental (dev builds, BLACK_TDM_NATIVE_DEATH=1): the soldiers' death
    // runs through their AI brain (sub_002057D0), which the body does not have;
    // without one the routine faults and the body.bca pose stays in use.
    if (const char* on = dev::Env("BLACK_TDM_NATIVE_DEATH"); !on || on[0] != '1') return false;
    if (!pvp::Enabled() || BodyIsPawn() || !Alive()) return false;
    // Cosmetic: a dedicated server draws nobody.
    if (net::NetworkManager::Get().IsDedicated()) return false;
    static uint32_t scratch = 0, controller = 0, vtable = 0;
    if (!scratch) scratch = mem::AllocSystem(0x80, 16);
    // The soldiers' damage reads the actor's AI controller (its mode at +0x90,
    // the part hit at +0xCA8) and releases it on death. The body has none:
    // a zeroed block of a controller's size, no brain, a vtable that only returns.
    if (!controller) controller = mem::AllocSystem(kAiSize + 0x20, 16);
    if (!vtable) vtable = mem::AllocSystem(kStubVtableSize, 16);
    if (!scratch || !controller || !vtable) return false;
    for (uint32_t i = 0; i < kStubVtableSize; i += 4) W32(vtable + i, kGadgetRet);
    W32(vtable + 0x10, kGadgetRet10);
    const uint32_t actor = actor_;
    const uint8_t victim = RemoteId();
    float at[3];
    for (int i = 0; i < 3; ++i) at[i] = G<float>(actor + layout::coop::kActorPosition + i * 4);
    // From the killer to the victim, flat; the killer is the newest feed line naming the victim.
    float dir[4] = {0.0f, 0.0f, 1.0f, 0.0f};
    {
        const auto feed = mp::match::KillFeedSnapshot();
        for (auto it = feed.rbegin(); it != feed.rend(); ++it) {
            if (it->victim_id != victim || it->killer_id == victim || it->killer_id == 255) continue;
            net::PlayerSample killer;
            if (net::NetworkManager::Get().GetPlayerState(it->killer_id, &killer) && killer.has_state) {
                const float dx = at[0] - killer.state.pos[0], dz = at[2] - killer.state.pos[2];
                const float length = std::sqrt(dx * dx + dz * dz);
                if (length > 0.01f) { dir[0] = dx / length; dir[2] = dz / length; }
            }
            break;
        }
    }
    std::memcpy(HostPtr(scratch), dir, 16);
    const uint32_t event = scratch + 0x20;
    const float origin[4] = {at[0] - dir[0] * 0.3f, at[1] + 1.2f, at[2] - dir[2] * 0.3f, 0.0f};
    std::memcpy(HostPtr(event), origin, 16);
    const float damage = 1000.0f, radius = 1.0f;
    std::memcpy(HostPtr(event + layout::coop::kDamageEventDamage), &damage, 4);
    std::memcpy(HostPtr(event + layout::coop::kDamageEventRadius), &radius, 4);
    W32(event + layout::coop::kDamageEventType, 1);
    W32(event + layout::coop::kDamageEventFlag, 0);
    W32(event + 0x20, 0);
    W32(event + 0x24, 0);
    uint32_t damage_bits, radius_bits;
    std::memcpy(&damage_bits, &damage, 4);
    std::memcpy(&radius_bits, &radius, 4);
    ReleaseAudio(true);
    std::memset(HostPtr(controller), 0, kAiSize + 0x20);
    W32(controller, vtable);
    W32(controller + kAiActor, actor);
    W32(controller + kAiMode, 0);
    W32(controller + kAiBrain, 0xFFFFFFFF);
    const uint32_t own_controller = R32(actor + kActorController);
    if (!own_controller) W32(actor + kActorController, controller);
    G<float>(actor + kActorHealth) = 1.0f;
    X86Context& ctx = CurrentContext();
    const X86Context saved = ctx;
    g_native_death_actor = actor;
    ctx.ecx = actor;
    try {
        CallGuest(ctx, layout::coop::kDamageMethod,
                  {actor + layout::coop::kActorPosition, scratch, damage_bits, event, radius_bits, 1, 0});
    } catch (const std::exception& error) {
        const uint32_t last_icall = ctx.last_icall;  // the faulting call, before the context is restored
        g_native_death_actor = 0;
        ctx = saved;
        if (R32(actor + kActorController) == controller) W32(actor + kActorController, 0);
        G<float>(actor + kActorHealth) = kGhostLife;
        LOGE("pvp: native_death result=failed player=%u actor=%08X state=%u last_icall=%08X error=%s", victim, actor,
             R32(actor + kActorState), last_icall, error.what());
        return false;
    }
    g_native_death_actor = 0;
    ctx = saved;
    if (R32(actor + kActorController) == controller) W32(actor + kActorController, 0);
    const uint32_t state = R32(actor + kActorState);
    LOGI("pvp: native_death player=%u actor=%08X life=%u state=%u ragdoll=%08X dir=%.2f,%.2f",
         victim, actor, life, state, R32(actor + 0x348), dir[0], dir[2]);
    const uint32_t manager = manager_;
    OnLevelTeardown(manager);  // the body lets go of the actor; the engine owns the corpse
    corpse_ = actor;
    corpse_manager_ = manager;
    corpse_life_ = life;
    return true;
}

void Body::ReleaseCorpse() {
    const uint32_t corpse = corpse_, manager = corpse_manager_;
    corpse_ = corpse_manager_ = corpse_life_ = 0;
    // Only while it is still this level's corpse: the engine recycles the
    // oldest corpses for new soldiers.
    if (!corpse || !manager || manager != R32(layout::coop::kActorManager) ||
        R32(corpse) != layout::coop::kActorVtable || R32(corpse + kActorState) != 2)
        return;
    auto& context = CurrentContext();
    const auto saved = context;
    CallGuest(context, kRelease, {manager, corpse});
    context = saved;
    LOGI("pvp: native_death what=corpse_released actor=%08X player=%u", corpse, RemoteId());
}

bool Body::Alive() const {
    if (!actor_) return false;
    if (R32(actor_) != layout::coop::kActorVtable) return false;
    if (R32(actor_ + kActorState) != 0) return false;  // alive
    if (R32(actor_ + kActorKeyA) != 0 || R32(actor_ + kActorKeyB) != 0) return false;
    if (R32(actor_ + kActorAnim) != anim_) return false;
    // and it is still in the list of the living actors: the engine's walks
    // find it there
    return LiveSlot(manager_, actor_) >= 0;
}

// The camera of the diagnostic looks at the partner.
//
// The partner is a character in the world, and a first person camera does
// not turn to it by itself: to see the partner, the player has to look for
// it. This is the way to look at it without a person at the keyboard.
//
// The angles are the ones of the engine: the yaw turns around the up axis
// and the pitch tilts it, and the world direction of a yaw is the one
// `AnglesToDirection` builds in the world layer - `(sin, 0, cos)` for the
// yaw, so the yaw of a direction is `atan2(x, z)`.
//
// The controller of the player is the one the mouse writes to: the yaw at
// `+0x18` and the pitch at `+0x1C`, in degrees, the yaw to the left and the
// pitch down. The player keeps its own copy of the two, at `+0x508` and
// `+0x50C`, and the two are written together here: the engine copies the
// controller into the player, and the copy the other way round is what
// `sub_001BD800` does.
// The nearest living soldier of another team than the protagonist's, within
// forty units: the target of the camera of the test. Not the body, and not
// the invulnerable allies of the level (their health is the largest float).
uint32_t Body::NearestEnemy(uint32_t player) const {
    const uint32_t manager = R32(layout::coop::kActorManager);
    const uint32_t array = manager ? R32(manager + kActorListArray) : 0;
    if (!array) return 0;
    uint32_t capacity = R32(manager + kActorCapacity);
    if (capacity > 64) capacity = 64;
    const uint32_t team = R32(player + kActorTeam);
    uint32_t best = 0;
    float best_distance = 40.0f * 40.0f;
    for (uint32_t i = 0; i < capacity; ++i) {
        const uint32_t other = R32(array + i * 4);
        if (!other || other == actor_) continue;
        if (R32(other + kActorType) != kTypeSoldier) continue;
        if (R32(other + kActorState) != 0) continue;
        if (R32(other + kActorTeam) == team) continue;
        const float health = G<float>(other + kActorHealth);
        if (!(health > 0.0f) || health > 1.0e6f) continue;
        const float dx = G<float>(other + layout::coop::kActorPosition) - G<float>(player + 0xA0);
        const float dz = G<float>(other + layout::coop::kActorPosition + 8) - G<float>(player + 0xA8);
        const float distance = dx * dx + dz * dz;
        if (distance < best_distance) {
            best_distance = distance;
            best = other;
        }
    }
    return best;
}

bool Body::LookAtPartner(uint32_t controller) {
    static const bool on = [] {
        const char* value = dev::Env("BLACK_COOP_LOOK_AT_PARTNER");
        return value && value[0] == '1' && value[1] == '\0';
    }();
    // BLACK_COOP_LOOK_AT=enemy turns the camera to the nearest living
    // soldier of another team instead (docs/COOP-PLANO.md, F2): with the
    // trigger of the test, a run with nobody at the keyboard shoots at the
    // soldiers of the level, and the combat can be measured.
    static const bool enemy = [] {
        const char* value = dev::Env("BLACK_COOP_LOOK_AT");
        return value && std::strcmp(value, "enemy") == 0;
    }();
    // The diagnostic is off unless the environment asks for it: a person at
    // the keyboard keeps the camera, and the camera that follows the partner
    // on its own is not what a player wants.
    // BLACK_COOP_LOOK_AT_POINT=x,y,z turns it to a point of the level (a
    // door, an object), so a run can show it on both sides.
    static float point[3] = {0.0f, 0.0f, 0.0f};
    static const bool at_point = [] {
        const char* value = dev::Env("BLACK_COOP_LOOK_AT_POINT");
        return value && std::sscanf(value, "%f,%f,%f", &point[0], &point[1], &point[2]) == 3;
    }();
    if ((!on && !enemy && !at_point) || !controller) return false;
    const uint32_t world = R32(layout::kWorld);
    if (!world) return false;
    const uint32_t player = world + layout::kWorldPlayer;
    const uint32_t look_at = at_point ? 0 : enemy ? NearestEnemy(player) : actor_;
    if (!look_at && !at_point) return false;

    // The eye of the local player, and the chest of the partner: the body is
    // drawn from its feet, and the chest is what the camera looks at.
    const float eye[3] = {G<float>(player + 0x100), G<float>(player + 0x104),
                          G<float>(player + 0x108)};
    const float feet[3] = {at_point ? point[0] : G<float>(look_at + layout::coop::kActorPosition),
                           at_point ? point[1] - kChestHeight : G<float>(look_at + layout::coop::kActorPosition + 4),
                           at_point ? point[2] : G<float>(look_at + layout::coop::kActorPosition + 8)};
    float target[3] = {feet[0], feet[1] + kChestHeight, feet[2]};
    // Opt-in native validation only, and only under the existing camera takeover.
    static const int aim_bone=[] {const char* s=std::getenv("BLACK_PVP_AIM_BONE");return s?std::atoi(s):-1;}();
    if(pvp::Enabled()&&on&&aim_bone>=0&&aim_bone<25){
        float bones[25][3];if(HitBones(bones))std::copy_n(bones[aim_bone],3,target);
    }

    const float dx = target[0] - eye[0];
    const float dy = target[1] - eye[1];
    const float dz = target[2] - eye[2];
    const float flat = std::sqrt(dx * dx + dz * dz);
    if (flat < 0.05f) return false;

    // the yaw of the direction, in degrees, the left positive: the engine's
    // convention is the one of `atan2(x, z)`.
    const float yaw = std::atan2(dx, dz) * 180.0f / 3.14159265f;
    // the pitch of the direction, in degrees, the down positive.
    const float pitch = -std::atan2(dy, flat) * 180.0f / 3.14159265f;

    G<float>(controller + kControllerYaw) = yaw;
    G<float>(controller + kControllerPitch) = pitch;
    const uint32_t player_yaw = player + 0x508;
    const uint32_t player_pitch = player + 0x50C;
    G<float>(player_yaw) = yaw;
    G<float>(player_pitch) = pitch;
    return true;
}

// The slot of the soldier, lent to the body.
//
// The slot holds the controller of the soldier's character type; for the
// length of the body's own calls it holds the body's controller, and the
// "current controller" and the "other controller" of the table are kept,
// because the calls write them.
void Body::LendSlot(uint32_t saved[3]) {
    const uint32_t table = R32(kAnimTable);
    const uint32_t slots = table ? R32(table + kAnimTableArray) : 0;
    saved[0] = (slots && slot_ >= 0) ? R32(slots + static_cast<uint32_t>(slot_) * 4) : 0;
    saved[1] = table ? R32(table + kAnimTableCurrent) : 0;
    saved[2] = table ? R32(table + kAnimTableOther) : 0;
    if (slots && slot_ >= 0) W32(slots + static_cast<uint32_t>(slot_) * 4, anim_);
}

void Body::ReturnSlot(const uint32_t saved[3]) {
    const uint32_t table = R32(kAnimTable);
    if (!table) return;
    const uint32_t slots = R32(table + kAnimTableArray);
    if (slots && slot_ >= 0) W32(slots + static_cast<uint32_t>(slot_) * 4, saved[0]);
    W32(table + kAnimTableCurrent, saved[1]);
    W32(table + kAnimTableOther, saved[2]);
}

// The body follows the partner.
//
// The position and the direction go in with the engine's own calls, the
// speed goes into the field the anim set's own choice reads, and the record
// says what the body is doing.
void Body::Update() {
    if (!Alive()) {
        // The pooled actor may have been recycled. Keep the system-memory
        // animation blocks so a later retry does not allocate every frame.
        pose_context_.Reset();
        actor_ = 0;
        pawn_ai_ = false;
        clip_.clear();
        slot_ = -1;
        return;
    }
    PartnerState partner = Partner();
    if (!partner.valid) return;
    if(pvp::Enabled()) {
        const uint8_t remote = RemoteId();
        if (const uint32_t manager = R32(layout::coop::kActorManager)) {
            const uint8_t team = mp::ModeManager::Get().GetTeam(remote);
            const uint32_t candidates[2] = {
                (team == 1) ? 36u : 30u,
                (team == 1) ? 39u : 29u,
            };
            uint32_t desired_desc = 0;
            uint32_t desired_res = 0;
            uint32_t desired_idx = 0;
            for (uint32_t candidate : candidates) {
                const uint32_t d = manager + 0x7A20 + candidate * 0x40;
                const uint32_t r = R32(d);
                const uint32_t t = R32(d + 8);
                if (r && mem::IsCommitted(r) && R32(d + 4) == candidate &&
                    (t == 0 || t == 6) && R32(r + 0x24) == 3) {
                    desired_desc = d;
                    desired_res = r;
                    desired_idx = candidate;
                    break;
                }
            }
            if (desired_desc && desired_desc != R32(actor_ + kActorDescriptor)) {
                const uint32_t mat_bytes = R32(desired_res + 0x3C);
                const uint32_t cmd_bytes = R32(desired_res + 0x44);
                if (R32(actor_ + 0x34C) && R32(actor_ + 0x350) &&
                    mat_bytes <= G<uint16_t>(actor_ + 0x37C) && cmd_bytes <= G<uint16_t>(actor_ + 0x37E)) {
                    W32(actor_ + kActorDescriptor, desired_desc);
                    std::memcpy(HostPtr(actor_ + 0x60), HostPtr(desired_res), 16);
                    X86Context& ctx = CurrentContext();
                    const X86Context saved = ctx;
                    ctx.edx = actor_;
                    CallGuest(ctx, 0x001C5C60, {});
                    ctx = saved;
                    LOGI("pvp: body_resource_updated player=%u team=%u desc_index=%u descriptor=%08X",
                         remote, team, desired_idx, desired_desc);
                }
            }
        }
        const uint32_t life=pvp::Generation(remote);
        float death_position[3]{};
        const bool dead=pvp::Ready() && presentation::DeathPoseActive(life,
            pvp::Health(remote)<=0 && pvp::DeathPosition(remote,death_position));
        if(life!=pvp_life_){presentation_.Reset();aim_hold_=(pvp::Enabled()&&!dead)?1.0f:0.0f;shot_left_.store(0);pvp_life_=life;pvp_dead_=dead;}
        if(dead&&!pvp_dead_&&NativeDeath(life)){pvp_dead_=true;return;}
        if(dead&&!pvp_dead_)death_yaw_=partner.yaw;
        if(dead){
            pvp::DeathPosition(remote,partner.position);
            partner.yaw=death_yaw_;partner.pitch=0;partner.speed=0;partner.flags=0;
            presentation_.Reset();
        }
        pvp_dead_=dead;
    } else pvp_dead_=false;
    presentation::Pose target;
    std::copy_n(partner.position, 3, target.position);
    target.yaw = partner.yaw;
    target.pitch = partner.pitch;
    target.speed = partner.speed;
    target.flags = partner.flags;
    const auto& displayed = presentation_.Update(target, FrameTime());
    std::copy_n(displayed.position, 3, partner.position);
    partner.yaw = displayed.yaw;
    partner.pitch = displayed.pitch;
    partner.speed = displayed.speed;
    pose_source_ = partner.source;
    partner_state_ = partner;

    const uint32_t frame = R32(layout::coop::kFrameCount);

    // The speed of the partner, in units a second. The pose carries it:
    // the host measured it, and the anim set's own choice asks the speed
    // of the actor to choose the clip of the walk.
    //
    // The speed is bounded. It is what the anim set reads to choose the
    // clip of the walk and to mix the poses, and a speed that came from a
    // position that jumped would make the body run in place. No character
    // of the game walks faster than this.
    speed_ = partner.speed;
    // NaN passes both clamps below, and the speed goes into the clip: a NaN
    // here became a NaN time of the clip (see Animate).
    if (!std::isfinite(speed_)) speed_ = 0.0f;
    if (speed_ > kMaxSpeed) speed_ = kMaxSpeed;
    if (speed_ < 0.0f) speed_ = 0.0f;
    G<float>(actor_ + kActorSpeed) = speed_;

    // A synthetic hit on the pawn, once, when it is made
    // (BLACK_COOP_TEST_DAMAGE=n). The pawn has no life (D3): the hit is
    // counted and logged. The loss of the co-op on a death is measured with
    // BLACK_COOP_TEST_DIE instead.
    if (BodyIsPawn()) {
        static const float synthetic = [] {
            const char* value = dev::Env("BLACK_COOP_TEST_DAMAGE");
            return value ? static_cast<float>(std::atof(value)) : 0.0f;
        }();
        if (synthetic > 0.0f && !damaged_) {
            damaged_ = true;
            ApplyDamage(synthetic);
        }
    }

    // Where the partner has to be: the position of the pose.
    for (int i = 0; i < 3; ++i) target_position_[i] = partner.position[i];
    // The path of the pawn, for the area triggers of the host (D).
    for (int i = 0; i < 3; ++i) {
        path_from_[i] = path_frames_ ? path_to_[i] : target_position_[i];
        path_to_[i] = target_position_[i];
    }
    if (path_frames_ < 2) ++path_frames_;
    // These feet have already passed through the remote protagonist's native
    // collision. A second ray from a freshly pooled actor at world origin
    // strands it on an unrelated wall before it ever reaches its spawn.
    blocked_ = false;

    // The body is a ghost: it keeps a life, so a stray shot does not turn
    // it into a corpse.
    G<float>(actor_ + kActorHealth) = kGhostLife;
    if (BodyIsPawn()) {
        combat::TestPawnHurt(actor_);
        DeliverPawnRadial();
    } else {
        G<uint8_t>(actor_ + kActorRadialPending) = 0;
    }

    // The flags of the physics stay off: the body has no body of physics,
    // and the tick of the actor would ask the physics for one. The flag
    // that says the actor is not solid stays on too, so the anim set does
    // not give the body a physics body.
    W32(actor_ + 0x3AC, 0);
    W32(actor_ + 0x3AD, 0);
    W32(actor_ + 0x3AF, 1);

    // the record: what the body is doing. The shot is the state 7 and it is
    // held for the length of the shot; the aim is the state 13 and the pitch
    // is in the +0x08, in degrees, the way the player writes it; and with
    // nothing the body stands (the state 1).
    //
    // The states 10 and 11 (the weapon in the hands, the weapon shouldered)
    // are NOT used: their method asks the anim set for a clip of the weapon
    // (`0x0017B850`), the body has no weapon, and the clip that comes back
    // is not one the anim set of the character has - the guest dies in the
    // advance of that clip.
    uint32_t state = (pvp::Enabled() && !pvp_dead_) ? kStateAim : kStateStand;
    if (partner.flags & kFlagAiming) state = kStateAim;
    float shot_left = shot_left_.load(std::memory_order_relaxed);
    // In PvP the sampled firing flag also carries the held trigger through
    // burst gaps. Hosts can see it before a guest Shot event. It drives
    // visuals only: damage is
    // handled by the world layer's authoritative combat path.
    //
    // The shot's clip (7) held by the trigger is started over before its
    // end (Animate, clip_time_sane): played to its end it went NaN and the
    // body was not drawn. BLACK_COOP_BODY_SHOT_AIM=1 shows a shot with the
    // aim's pose (13) instead; BLACK_COOP_TEST_BODY_SHOT=1 holds the shot.
    static const bool shot_aim = [] { const char* v = std::getenv("BLACK_COOP_BODY_SHOT_AIM"); return v && v[0] == '1'; }();
    static const bool test_shot_state = [] { const char* v = dev::Env("BLACK_COOP_TEST_BODY_SHOT"); return v && v[0] == '1'; }();
    const bool firing_now = shot_left > 0.0f || (partner.flags & kFlagFiring) || test_shot_state;
    if (firing_now) {
        // With the pose layer the shot is the aim's pose and a procedural
        // recoil (coop_pose.h): the shot's own clip (SH_AR_S_103) goes NaN,
        // and its undo put the layer's pose back in the buffer.
        state = shot_aim || pose_layer::DrivesAim() ? kStateAim : kStateShot;
        shot_left_.store(std::max(0.0f, shot_left - FrameTime()), std::memory_order_relaxed);
    }
    // A presentation pulse per confirmed shot, rather than an invented
    // 0.11-second cadence (which doubled a pistol shot held for 0.12s).
    // Guests consume the reliable host Shot event; hosts consume guest
    // Shoot packets. Sampled flags drive animation only.
    //
    // The event only names the host's own shot and only reaches the
    // singleton body (the host confirms its own shot to everybody). The
    // shot of the other players comes in the state sample, relayed by the
    // host: the host reads it there, and so must a guest. With the event
    // alone a guest never fired the bodies of the other guests, and heard
    // no other guest at all.
    const uint32_t events = pending_shot_events_.exchange(0, std::memory_order_relaxed);
    const bool host = net::NetworkManager::Get().GetMode() == net::NetMode::Host;
    const bool pulse = !pvp_dead_ && ((host || IsRemoteProxy()) ? fresh_remote_shot_ : events > 0);
    if (pulse) {
        shot_pulses_++;
        // the gun's event (its sound, flash, light and smoke) goes with the
        // effects, after PlaceGun puts the muzzle where the gun is (Frame)
        effects_pending_ = true;
        static const float flash_seconds = [] {
            const char* value = dev::Env("BLACK_COOP_TEST_FLASH_SECONDS");
            const float seconds = value ? std::strtof(value, nullptr) : 0.04f;
            return std::isfinite(seconds) && seconds > 0.0f ? std::min(seconds, 3.0f) : 0.04f;
        }();
        flash_left_.store(flash_seconds, std::memory_order_relaxed);
    }
    // With the pose layer, the aim is held for a while after the last shot,
    // as in CS: the firing flag is a pulse of 0.12 s a shot, and without the
    // hold the torso went into the aim and cut back to the rifle carried low
    // at every shot of a burst (seen in play).
    if (pose_layer::DrivesAim()) {
        // PvP: once firing raised the rifle, keep that native torso through
        // movement and reload gaps. Otherwise the one-second shot hold expires
        // into S_MOV (guard) while the synchronized legs keep walking.
        // Walking alone must not raise a rifle that was already at rest.
        const bool moving=speed_>=kWalkLeave||(partner.flags&(1u<<4));
        aim_hold_=presentation::CombatAimHold(aim_hold_,FrameTime(),pvp::Enabled(),
            firing_now||pulse,moving,(partner.flags&kFlagReloading)!=0,pvp_dead_);
        if (aim_hold_ > 0.0f) state = kStateAim;
    } else {
        aim_hold_ = (pvp::Enabled() && !pvp_dead_) ? 1.0f : 0.0f;
    }
    if (pvp_dead_) {
        state = kStateStand;
        shot_left_.store(0);
        flash_left_.store(0);
        effects_pending_ = false;
        aim_hold_ = 0;
    } else if (throw_left_.load(std::memory_order_relaxed) > 0.0f) {
        state = kStateGrenade;
    } else if (pvp::Enabled()) {
        state = kStateAim;
    }
    W32(actor_ + kActorRecord + kRecordState, state);
    W32(actor_ + kActorRecord + kRecordP04, 0);
    // The aim's pitch, in degrees, for the engine's aim clips. With the pose
    // layer turning the spine by the pitch (coop_pose.h), the engine's aim
    // stays level so the pitch is not applied twice.
    G<float>(actor_ + kActorRecord + kRecordP08) =
        (state == kStateAim) ? (pose_layer::DrivesAim() ? 0.0f : partner.pitch * 180.0f / 3.14159265f) : 1.0f;
    W32(actor_ + kActorRecord + kRecordP0C, 0);
    W32(actor_ + kActorRecord + kRecordP10, 0);

    // The two fields the engine zeroes when it builds an actor: the pool
    // constructor (0x001C5CA9) and the activation (0x001DF1E6) both clear
    // them. The body takes the actor from the pool, and the pool does not
    // clear them for the actor that comes out of it, so a recycled value
    // stays: the field is 4 for the body and 0 for every actor of the
    // level.
    W32(actor_ + 0x368, 0);
    W32(actor_ + 0x36C, 0);

    // the transform of the body
    WriteTransform();
}

// The position and the direction of the body, with the engine's own calls.
//
// The engine's own "set the position" and "set the direction" rebuild the
// spatial structure of the world and the bounding box of the actor, so the
// body is in the world the way the level's actors are.
void Body::WriteTransform() {
    const PartnerState& partner = partner_state_;
    if (!partner.valid) return;
    const float position[3] = {target_position_[0], target_position_[1], target_position_[2]};
    // Keep the feet upright. Pitch belongs in the upper-body animation,
    // otherwise looking up/down tilts the entire character into the floor.
    const float direction[3] = {std::sin(partner.yaw), 0.0f, std::cos(partner.yaw)};
    WriteTransform(position, direction);
    // The facing of the body. The engine's "set the direction" does not
    // turn an actor: it says where to turn, and the native tick of the actor
    // turns it - which the body does not have (measured: the axes stayed the
    // identity whatever the yaw, and the partner always faced +z, sideways
    // to where its player looked). The body's axes are written here: the
    // rows at `actor+0x70` are the right, the up and the front, and the
    // front of a yaw is (sin, 0, cos), the engine's own convention.
    const float c = std::cos(partner.yaw);
    const float sn = std::sin(partner.yaw);
    const uint32_t basis = actor_ + layout::coop::kActorBasis;
    G<float>(basis + 0) = c;
    G<float>(basis + 4) = 0.0f;
    G<float>(basis + 8) = -sn;
    G<float>(basis + 16) = 0.0f;
    G<float>(basis + 20) = 1.0f;
    G<float>(basis + 24) = 0.0f;
    G<float>(basis + 32) = sn;
    G<float>(basis + 36) = 0.0f;
    G<float>(basis + 40) = c;
}

void Body::WriteTransform(const float* position3, const float* direction3) {
    if (!actor_ || !position3 || !direction3) return;
    float position[4] = {position3[0], position3[1], position3[2], 1.0f};
    float direction[4] = {direction3[0], direction3[1], direction3[2], 0.0f};
    std::memcpy(HostPtr(Scratch()), position, 16);
    std::memcpy(HostPtr(Scratch() + 0x10), direction, 16);

    X86Context& ctx = CurrentContext();
    ctx.eax = Scratch();
    ctx.ecx = actor_;
    CallGuest(ctx, layout::coop::kSetPosition, {});
    ctx.eax = Scratch() + 0x10;
    ctx.ecx = actor_;
    CallGuest(ctx, layout::coop::kSetDirection, {});
}

// The draw of the characters.
//
// The body has no model of its own, and the draw of a character does not use
// the model of the actor: it uses the animation controller and the position.
// This hook says whether the characters are drawn at all, because a body
// that is not drawn is a body nobody sees.
//
// The measurement: in the runs of the gate the walk skips the characters
// entirely - the flag of the render context is zero - so NEITHER the
// partner NOR the soldiers of the level are drawn there. What the partner
// looks like is not a question the gate can answer; it needs a run with the
// render on.
X86_EXTERN_FUNC(__imp__sub_00180AA0);
X86_FUNC(sub_00180AA0) {
    static const bool enabled = [] {
        const char* value = std::getenv("BLACK_COOP_PROBE_DRAW");
        return value && value[0] == '1' && value[1] == '\0';
    }();
    if (enabled) {
        static uint32_t walks = 0;
        ++walks;
        if (walks <= 2 || walks % 60 == 0) {
            // the walk skips the characters when the flag of the render
            // context is zero, and the loop runs over the living list
            const uint32_t context = ctx.eax;
            LOGI("coop: draw_probe walks=%u flag42=%u bound=%u", walks,
                 context ? G<uint8_t>(context + 0x42) : 0u, ctx.ebp ? R32(ctx.ebp) : 0u);
        }
    }
    __imp__sub_00180AA0(ctx, base);
}

// The candidates of the AI.
//
// The AI of the campaign does not look for what to shoot in the world: it
// has a list of candidates that is built by hand, in two places only. The
// protagonist and the actors of the other controllers of the AI are offered
// to the shooter; nothing else is.
//
// The partner of the guest is a player in the world of the host, so the
// soldiers have to be able to shoot at it. The partner cannot be in the
// list by itself - the list is the engine's - so the mod offers it here,
// after the engine offered its own candidates.
//
// The offer is the engine's own routine, with the partner as the candidate:
// the same team test, the same sensor volume and the same mask apply to it
// as to the protagonist. Nothing of the decision of the AI is changed.

// The vision path: the sensor of the shooter, once a frame.
X86_EXTERN_FUNC(__imp__sub_001AD040);
X86_FUNC(sub_001AD040) {
    const uint32_t shooter_ctx = ctx.eax;
    const uint32_t shooter_controller = ctx.ebx;
    __imp__sub_001AD040(ctx, base);
    const uint32_t partner = game::coop::Body::Get().Actor();
    if (!partner || !game::coop::Body::Get().IsPawn()) return;
    ctx.eax = shooter_ctx;
    ctx.edi = partner;
    // the routine takes the controller of the shooter on the stack
    CallGuest(ctx, 0x001AB2F0, {shooter_controller});
}

// The sound path: the player made a noise.
X86_EXTERN_FUNC(__imp__sub_001AD120);
X86_FUNC(sub_001AD120) {
    const uint32_t shooter_ctx = ctx.edi;
    __imp__sub_001AD120(ctx, base);
    const uint32_t partner = game::coop::Body::Get().Actor();
    if (!partner || !game::coop::Body::Get().IsPawn()) return;
    ctx.eax = shooter_ctx;
    ctx.ecx = partner;
    CallGuest(ctx, 0x001AB380, {});
}

// The animation of the body.
//
// The three calls the tail of the actor's tick makes: the state switch
// reads the record and starts the clip the state chose, the anim set's own
// choice asks whether the body is moving and starts the clip of the walk,
// and the animation tick advances the clip and writes the bones.
//
// The anim set's own choice reads the controller of the actor, so the
// controller of the body is put in place for the call and taken away
// after: the actor has no controller of its own, and the tick of the engine
// has to leave the body alone.
void Body::Animate() {
    if (!actor_ || !anim_) return;
    X86Context& ctx = CurrentContext();

    // The controller of the body is put in place for the three calls and
    // taken away after: the anim set's methods read the controller of the
    // actor, and the tick of the engine has to leave the body alone (an
    // actor with a controller is ticked, and the tick of an actor that the
    // engine did not activate wants a model).
    W32(actor_ + kActorController, controller_);

    // the state switch: the record -> the clip
    ctx.eax = actor_ + kActorRecord;
    // The table of the anim controllers belongs to the characters of the
    // level, and the calls below write in it: the tick of the animation
    // writes the slot of the controller as the "current controller" of the
    // anim set (`table+0x8F8`), and the body has no slot - it is not a
    // character type of the level. What the tick would write is minus one,
    // and the level reads that slot when it builds the clip of a character:
    // a slot of minus one is a clip built out of a wrong anim set, and the
    // guest dies in it.
    //
    // So the table is put back after the three calls of the body. The
    // attach does the same thing, for the same reason. And for the length
    // of the three calls the slot of the soldier's character type holds
    // the body's controller, so the anim set works on the body.
    uint32_t lent[3];
    LendSlot(lent);

    // Whether the body walks has a hysteresis: the speed that arrives from
    // the network goes up and down between two samples (measured: 4.4, 0.2,
    // 2.2, 4.4, 0 while the host walked), and every time the walk was not
    // asked for the body fell back to standing and the walk started over.
    if (speed_ > kWalkEnter) {
        walking_ = true;
        slow_frames_ = 0;
        walk_speed_ = speed_;
    } else if (walking_ && speed_ < kWalkLeave && ++slow_frames_ >= kWalkLeaveFrames) {
        walking_ = false;
    } else if (speed_ >= kWalkLeave) {
        slow_frames_ = 0;
        if (walking_) walk_speed_ = speed_;
    }
    // While the walk is held through a dip of the speed, its clip still
    // reads the speed of the actor, and at zero it pulled the partner over
    // (measured: upside down for half a second each time it stopped). It
    // gets the last speed of the walk until the walk is over.
    if (walking_ && speed_ < kWalkLeave) G<float>(actor_ + kActorSpeed) = walk_speed_;
    // The switch of the state of the record to its clip.
    //
    // Not while the body walks: the record says "stand", and the switch put
    // the stand back over the walk the anim set had just picked (measured:
    // the walk lasted three frames, then the body stood while it walked).
    //
    // Nor while it stands: the state 1 with the body's record names
    // `SH_AR_S_560`, which is not a stand - it is the soldiers' backward
    // roll, 127 frames that end on the ground (measured: every time the
    // clip started, after a walk or after a shot, the partner rolled onto
    // its back, lay there for two seconds and sprang up when the clip was
    // over; the soldiers of the level go from the walk to `560` only to
    // dodge). Standing, the body plays the clip the soldiers of its type
    // stand in, by its name.
    const bool standing = !walking_ && R32(actor_ + kActorRecord + kRecordState) == kStateStand && (!pvp::Enabled() || pvp_dead_);
    // With the pose layer the legs are the clips', so the engine only gives
    // the torso: aiming or firing, it plays the aim's clip on the move too
    // (the switch below), and the walk's own choice is not asked for (it
    // would put the rifle carried at the run back over the aim).
    const bool torso_aim = pose_layer::DrivesAim() && R32(actor_ + kActorRecord + kRecordState) == kStateAim;
    const bool grenade_throw = R32(actor_ + kActorRecord + kRecordState) == kStateGrenade;
    // before the switch below, which picks the aim's clip by it (see the
    // walking flag further down): the first shot picked the rifle held low
    if (torso_aim) G<uint8_t>(controller_ + kAiWalking) = 1;
    if (standing) {
        // Asked once: the change of clip waits until the last request is
        // older than 0.07 s (`sub_0017B130`), and a request every frame
        // kept the body in the clip of the shot for seconds. The name that
        // waits to play is at `anim+0x76`.
        {
            static uint32_t dbg_n = 0;
            if (net::coop::Verbose() && game::coop_anim::ClipOf(actor_) != kStandClip && (++dbg_n % 30) == 1) {
                const uint32_t world = R32(0x002D45D4);
                LOGI("coop: dbg_stand cur=%s pend=%s p90=%08x p98=%08x a0=%.3f now=%.3f walk=%d b4=%u t14=%.2f len=%.2f",
                     game::coop_anim::ClipOf(actor_).c_str(), ReadCString(anim_ + 0x76, 13).c_str(), R32(anim_ + 0x90), R32(anim_ + 0x98),
                     G<float>(anim_ + 0xA0), world ? G<float>(world + 0x20) : 0.0f, walking_ ? 1 : 0, G<uint8_t>(anim_ + 0xB4), G<float>(R32(anim_ + kAnimClip) + 0x14), G<float>(R32(anim_ + kAnimClip) + 0x1C));
            }
        }
        const std::string cur_clip = game::coop_anim::ClipOf(actor_);
        if ((cur_clip != kStandClip && ReadCString(anim_ + 0x76, 13) != kStandClip) || cur_clip == "SH_AR_S_560") {
            std::memcpy(HostPtr(Scratch() + 0x40), kStandClip, sizeof(kStandClip));
            ctx.eax = anim_;
            ctx.edi = anim_;  // what it calls (`sub_0017DE10`) reads the controller in EDI
            CallGuest(ctx, kStartClip, {Scratch() + 0x40});
        }
    } else if (!walking_ || torso_aim || grenade_throw) {
        ctx.eax = actor_ + kActorRecord;
        ctx.ecx = anim_;
        CallGuest(ctx, kStateSwitch, {});
    }
    // BLACK_COOP_BODY_TEST_UPPER=name,name,... (or =1 for the candidates of
    // the reload): the body plays each clip in turn, one every 4 s, by name
    // (the clip's own layer decides where it plays: the soldier's upper layer
    // plays over the rest). It is for looking at the clips the anim set has
    // and finding the one that is the reload; the log says which one plays.
    {
        static const std::vector<std::string> test_upper = [] {
            std::vector<std::string> names;
            const char* v = dev::Env("BLACK_COOP_BODY_TEST_UPPER");
            if (!v || !*v) return names;
            std::string list = std::string(v) == "1"
                                   ? "SH_AR_U_112,SH_AR_U_113,SH_AR_S_120,SH_AR_S_600,SH_AR_S_601,SH_AR_S_602,"
                                     "SH_AR_S_603,SH_AR_S_610,SH_AR_S_611,SH_AR_S_612,SH_AR_S_613,SH_AR_S_630,"
                                     "SH_AR_S_640,SH_AR_S_005,SH_AR_U_101,SH_AR_U_SHO"
                                   : std::string(v);
            size_t at = 0;
            while (at <= list.size()) {
                const size_t end = list.find(',', at);
                const std::string name = list.substr(at, end == std::string::npos ? std::string::npos : end - at);
                if (!name.empty() && name.size() < 13) names.push_back(name);
                if (end == std::string::npos) break;
                at = end + 1;
            }
            return names;
        }();
        static int last = -1;
        static uint32_t told = 0;
        const uint32_t world = R32(0x002D45D4);
        if (!test_upper.empty() && world) {
            const float now = G<float>(world + 0x20);
            const int index = static_cast<int>(now / 4.0f) % static_cast<int>(test_upper.size());
            if (index != last) {
                last = index;
                const std::string& name = test_upper[static_cast<size_t>(index)];
                std::memset(HostPtr(Scratch() + 0x40), 0, 16);
                std::memcpy(HostPtr(Scratch() + 0x40), name.c_str(), name.size());
                ctx.eax = anim_;
                ctx.edi = anim_;
                CallGuest(ctx, kStartClip, {Scratch() + 0x40});
                told = 0;
                LOGI("coop: body what=test_upper n=%d of=%zu clip=%s", index + 1, test_upper.size(), name.c_str());
            }
            if (told++ % 60 == 30)
            {
                const uint32_t upper = R32(anim_ + 0x58);  // the upper layer's clip (the tick: anim+0x58, +0x94)
                LOGI("coop: body what=test_upper_playing layer0=%s layer1=%s t=%.2f len=%.2f", ReadCString(anim_ + 0x5C, 13).c_str(),
                     ReadCString(anim_ + 0x69, 13).c_str(), upper ? G<float>(upper + 0x14) : -1.0f,
                     upper ? G<float>(upper + 0x1C) : -1.0f);
            }
        }
    }

    // the anim set's own choice: the walk and the idle.
    //
    // Only while the body moves. Standing, the choice draws the idle
    // variations (`SH_AR_S_003`), and the first time the body starts one
    // a SOLDIER of the level dies a moment later in the advance of its own
    // clip (`sub_0009AA80`, a null track; every crash of F0 and F2 came
    // right after the body's `clip=SH_AR_S_003`, in any slot). Standing,
    // the state switch above keeps the body in the clip of its state - the
    // stand, the aim, the shot - which the soldiers play too.

    // The clip of the movement is the anim set's own pick (`sub_0017FDF0`),
    // and it reads the AI controller of the actor: with `+0x4A` clear it
    // picks `S_MVI` - the stand of a moving character - and with it set it
    // picks the walk, `S_MOV` (with `+0x20` clear it would pick a variant of
    // the walk by the direction at `+0x70`, which the body does not fill).
    // The body has no AI to set them: it sets them while it walks.
    // The aim's clip is the anim set's pick too (`sub_0017CAF0`, the state 13):
    // with `+0x4A` set it picks the rifle aimed (`S_150/151/160/161`, what the
    // soldiers aim with), clear the rifle held low (`S_162/163`). The record's
    // +0x08 is not the pitch there but the angle to the target across the
    // front (-180..180, the bands at 55, 115 and 120 degrees): 0 is
    // `S_160`, straight ahead. With the pose layer the aim and the shot are
    // the rifle aimed, standing still too (seen in play: firing from a stand
    // showed the rifle at the hip).
    G<uint8_t>(controller_ + kAiWalking) = walking_ || torso_aim ? 1 : 0;
    // The walk by direction. With `+0x20` clear and the actor's speed over
    // the native threshold, the choice goes to `sub_0017FC50`, which compares
    // the direction of the movement (`controller+0x70`, in the world) with
    // the front of the actor and picks the forward walk (`S_MOV`) or the
    // variants (`S_092`..`S_095`, the ones the soldiers strafe and back up
    // with). The body forced the straight walk, so sideways and backwards
    // it slid with its legs walking forward. The direction is the
    // partner's own movement between frames, smoothed; with no direction
    // yet the straight walk stays.
    {
        const float* here = target_position_;
        float d[3] = {here[0] - move_last_[0], 0.0f, here[2] - move_last_[2]};
        const float step = std::sqrt(d[0] * d[0] + d[2] * d[2]);
        if (have_move_last_ && step > 0.002f && step < 2.0f) {
            for (int i : {0, 2}) move_dir_[i] = move_dir_[i] * 0.7f + (d[i] / step) * 0.3f;
            const float n = std::sqrt(move_dir_[0] * move_dir_[0] + move_dir_[2] * move_dir_[2]);
            if (n > 0.01f) { move_dir_[0] /= n; move_dir_[2] /= n; have_move_dir_ = true; }
        }
        for (int i = 0; i < 3; ++i) move_last_[i] = here[i];
        have_move_last_ = true;
    }
    // Measured with two windows: the variants (`S_092`..`S_095`) do not
    // advance with the body's own tick - their time stood still and the body
    // slid with fixed legs. Until what drives them is known the straight walk
    // stays; BLACK_COOP_BODY_STRAFE=1 turns the variants on for that work.
    static const bool strafe = [] { const char* v = std::getenv("BLACK_COOP_BODY_STRAFE"); return v && v[0] == '1'; }();
    const bool by_direction = strafe && walking_ && have_move_dir_;
    G<float>(controller_ + kAiWalkStraight) = walking_ && !by_direction ? 1.0f : 0.0f;
    if (by_direction) {
        // The engine picks the variant by the angle between the movement and
        // the front. A movement on the border of two variants (a diagonal),
        // with the noise of the network, crossed it every few frames
        // (measured: a hundred changes of clip in 30 s). The body picks the
        // quarter itself - forward, right, back, left of its front - with
        // 15 degrees of slack before it changes, and gives the engine the
        // middle of that quarter.
        const float yaw = partner_state_.yaw;
        const float front[2] = {std::sin(yaw), std::cos(yaw)};
        const float right[2] = {front[1], -front[0]};
        const float along = move_dir_[0] * front[0] + move_dir_[2] * front[1];
        const float across = move_dir_[0] * right[0] + move_dir_[2] * right[1];
        const float angle = std::atan2(across, along);  // 0 forward, +pi/2 right
        constexpr float kQuarter = 1.57079633f;
        constexpr float kSlack = 0.26179939f;  // 15 degrees
        const float center = move_quarter_ * kQuarter;
        float off = angle - center;
        while (off > 3.14159265f) off -= 6.28318531f;
        while (off < -3.14159265f) off += 6.28318531f;
        if (std::fabs(off) > kQuarter * 0.5f + kSlack) {
            int q = static_cast<int>(std::lround(angle / kQuarter));
            move_quarter_ = ((q % 4) + 4) % 4;
            if (move_quarter_ == 3) move_quarter_ = -1;
        }
        const float a = move_quarter_ * kQuarter;
        const float dx = front[0] * std::cos(a) + right[0] * std::sin(a);
        const float dz = front[1] * std::cos(a) + right[1] * std::sin(a);
        G<float>(controller_ + 0x70) = dx;
        G<float>(controller_ + 0x74) = 0.0f;
        G<float>(controller_ + 0x78) = dz;
        G<float>(controller_ + 0x7C) = 0.0f;
    }
    // With the speed under the leaving one the choice would draw an idle
    // variation (`SH_AR_S_001`): it is only asked while the body moves.
    if (walking_ && speed_ >= kWalkLeave && !torso_aim) {
        // The choice only runs with `anim+0x234` set, and the engine clears
        // it once the clip it chose is playing (measured: the walk played
        // for three frames, then the body stood for seconds while it
        // walked). The flag is set again for every frame of the walk.
        G<uint8_t>(anim_ + 0x234) = 1;
        ctx.esi = anim_;  // sub_0017E280 takes its controller in ESI, not EAX
        CallGuest(ctx, kAnimChoice, {});
    }

    BorrowBlendParameters();
    // The time of the clip (`clip+0x14`) must be a number. Measured in a
    // played session: after a shot the host's copy of the guest's body had
    // the time of the shot clip at NaN; the clip never ended, the stand clip
    // waited behind it forever, and the pose came out of NaN - the body was
    // not drawn while it stood and flickered while it walked. A time that is
    // not a number goes back to zero, before and after the tick.
    auto clip_time_sane = [this](const char* when) {
        const uint32_t clip = R32(anim_ + kAnimClip);
        if (!clip) return;
        const float t = G<float>(clip + 0x14);
        if (std::isfinite(t)) {
            // The walk is a loop, and its time has to stay inside it. For a
            // soldier it wraps; for the body it never did (measured: 186
            // frames into a walk of 41, at `+0x1C`). The walk looked right
            // while it played, but when the body stopped the engine kept the
            // walk for the fade out with that time, sampled it past its end,
            // and the partner fell on its back and lay there until the
            // stand's own clip (127 frames) was over - after any walk longer
            // than one loop.
            const float length = G<float>(clip + 0x1C);
            if (walking_ && length > 1.0f && t >= length) {
                G<float>(clip + 0x14) = std::fmod(t, length);
                G<float>(clip + 0x18) = G<float>(clip + 0x14);
            }
            // The shot's clip (SH_AR_S_103, 30 frames) held by a partner who
            // keeps the trigger down starts over before its end: it is a
            // shot, not a loop, and held it would stand at its last frame.
            if (!walking_ && std::strcmp(when, "before") == 0 &&
                R32(actor_ + kActorRecord + kRecordState) == kStateShot && length > 8.0f && t >= length - 4.0f) {
                G<float>(clip + 0x14) = 0.0f;
                G<float>(clip + 0x18) = 0.0f;
            }
            if (!walking_ && std::strcmp(when, "before") == 0 &&
                R32(actor_ + kActorRecord + kRecordState) == kStateGrenade && length > 1.0f && t >= length - 1.0f) {
                G<float>(clip + 0x14) = length - 1.0f;
                G<float>(clip + 0x18) = G<float>(clip + 0x14);
            }
            return;
        }
        G<float>(clip + 0x14) = 0.0f;
        // What the NaN time left behind is cleared too, or every later tick
        // starts from it: the previous time and the root's motion (a
        // vector, a rotation 0,0,0,1, a vector, as the clip starts them).
        G<float>(clip + 0x18) = 0.0f;
        for (uint32_t o = 0x30; o < 0x4C; o += 4) G<float>(clip + o) = o == 0x3C ? 1.0f : 0.0f;
        static uint32_t told = 0;
        if (told++ < 8 || told % 500 == 0)
            LOGI("%s", FormatLog("body", {{"what", "clip_time_nan"}, {"when", when}, {"clip", game::coop_anim::ClipOf(actor_)},
                                          {"times", std::to_string(told)}})
                           .c_str());
    };
    clip_time_sane("before");
    // With the pose layer the aim's clip is held on its first frame. The clip
    // the aim picks (`S_160`, the rifle aimed on the move, see the walking
    // flag) sways the torso with the stride - measured in the log: the
    // shoulders' line swung 47, 35, 48, 46, 38 degrees through the clip,
    // seen in play as a lateral sway after each shot. The legs are the
    // clips', so the torso only has to hold the aim; the shot's kick is the
    // layer's recoil. The first frame lines the chest up with the stand (47
    // against 48 degrees), so the change in and out of the aim does not turn
    // the torso.
    // Only while the aim lasts: frozen after it, while it is still the
    // clip, it never reached the point the change to the stand waits for,
    // and the body stayed in the aim (measured). The sway on the way out is
    // smoothed by the pose layer (the torso's turn followed, coop_pose.cpp).
    // (`anim+0x58` is the upper layer's clip, `anim+0x94` its resource -
    // the tick, sub_001801B0 - not a clip fading out.)
    if (torso_aim) {
        if (const uint32_t clip = R32(anim_ + kAnimClip)) {
            G<float>(clip + 0x14) = 0.0f;
            G<float>(clip + 0x18) = 0.0f;
        }
    }
    // What the tick may turn into NaN, as it was: the clip's state, the
    // controller's matrices and the pose's bones (Animate, after the tick).
    const uint32_t clip_before = R32(anim_ + kAnimClip);
    const uint32_t pose_before = clip_before ? R32(clip_before + 0x54) : 0;
    const float time_before = clip_before ? G<float>(clip_before + 0x14) : 0.0f;
    // Both buffers of the pose (two of `clip+0x5E` bones, sub_000925F0): a
    // fixed 80 bones read and wrote 0x780 bytes past the soldier's 25.
    const int pose_bones = clip_before ? G<int16_t>(clip_before + 0x5E) : 0;
    const size_t pose_size = pose_bones > 0 && pose_bones <= 128 ? static_cast<size_t>(pose_bones) * 2 * 0x40 : 0;
    static std::vector<uint8_t> saved_clip(0xA00), saved_anim(0x300), saved_pose(128 * 2 * 0x40);
    if (clip_before) std::memcpy(saved_clip.data(), HostPtr(clip_before), saved_clip.size());
    std::memcpy(saved_anim.data(), HostPtr(anim_), saved_anim.size());
    if (pose_before && pose_size) std::memcpy(saved_pose.data(), HostPtr(pose_before), pose_size);
    // the animation tick: the clip advances and the bones are written
    float dt = FrameTime();
    if (!std::isfinite(dt) || dt < 0.0f) dt = 0.0f;
    // The pace of the walk. The walk clips are made for the soldiers' pace
    // (measured: about 1.7 units a second in `S_MOV`); the player runs at 4
    // to 5.5, and the clip does not speed up by itself, so the legs walked
    // slowly while the body went fast. While it walks, the clip advances in
    // proportion to the partner's speed.
    // The speed from the network jumps between samples (4.4, 0.2, 2.2...),
    // and a pace that followed it lurched: the rate follows the speed
    // smoothly (about a third of a second) and stays under 2x.
    if (walking_) {
        constexpr float kClipPace = 1.7f;
        float target = std::clamp(speed_ / kClipPace, 0.7f, 2.0f);
        if (!std::isfinite(target)) target = 1.0f;
        const float follow = std::clamp(dt * 3.0f, 0.0f, 1.0f);
        pace_rate_ += (target - pace_rate_) * follow;
        dt *= pace_rate_;
    } else {
        pace_rate_ = 1.0f;
    }
    uint32_t bits = 0;
    std::memcpy(&bits, &dt, 4);
    ctx.eax = anim_;
    // The bone update and the gather of the bones open with the same test:
    // the owner of the controller has to be in the state 1, or they do
    // nothing at all (`generated/game/x86_recomp.39.cpp:27030-27041` and
    // `:24235-24250`). The body is alive, and alive is the state 0, so the
    // bones of the body were never written: the controller kept the zeros
    // of the memset, the skeleton was a point, and the character came out
    // collapsed, with the feet in the floor and fighting with it for the
    // depth.
    //
    // The state is put back right after: the readers of the word are the
    // draw and the release, and neither is here.
    const uint32_t saved_state = R32(actor_ + kActorState);
    W32(actor_ + kActorState, 1);
    animating_ = true;
    pose_layer::BeginNativeTick(pose_context_, anim_);
    CallGuest(ctx, kAnimTick, {bits, 0});
    pose_layer::EndNativeTick(pose_context_, anim_);
    animating_ = false;
    W32(actor_ + kActorState, saved_state);
    // The tick turned the clip into NaN (measured with the shot's clip,
    // SH_AR_S_103, standing: its time, its root at +0x9D0 and the
    // controller's matrices from +0xD0, at frames 12 to 27 of 30, and every
    // tick after it started from them). The pose came out of it and the
    // partner who fired was not drawn. The frame goes back to what it was
    // before the tick, and the clip starts over.
    if (clip_before && clip_before == R32(anim_ + kAnimClip)) {
        bool broken = !std::isfinite(G<float>(clip_before + 0x14));
        for (uint32_t o = 0x9D0; !broken && o < 0xA00; o += 4) broken = !std::isfinite(G<float>(clip_before + o));
        for (uint32_t o = 0xD0; !broken && o < 0x180; o += 4) broken = !std::isfinite(G<float>(anim_ + o));
        if (broken) {
            std::memcpy(HostPtr(clip_before), saved_clip.data(), saved_clip.size());
            std::memcpy(HostPtr(anim_), saved_anim.data(), saved_anim.size());
            if (pose_before && pose_size) std::memcpy(HostPtr(pose_before), saved_pose.data(), pose_size);
            pose_layer::PoseRestored(pose_context_);
            G<float>(clip_before + 0x14) = 0.0f;
            G<float>(clip_before + 0x18) = 0.0f;
            static uint32_t told = 0;
            if (told++ < 8 || told % 500 == 0)
                LOGI("%s", FormatLog("body", {{"what", "clip_nan_undone"}, {"clip", game::coop_anim::ClipOf(actor_)},
                                              {"at", LogNumber(time_before)}, {"times", std::to_string(told)}})
                               .c_str());
        }
    }
    clip_time_sane("after");
    // The pose the tick just wrote is final here: our own bones go over it
    // before the gun, the head and the draw read it (coop_pose.h).
    {
        pose_layer::BodyMotion motion;
        motion.gait_flags = pvp::Enabled() ? partner_state_.flags : 0;
        motion.speed = speed_;
        motion.move[0] = move_dir_[0];
        motion.move[1] = move_dir_[2];
        motion.has_move = have_move_dir_;
        motion.pitch = partner_state_.pitch;
        motion.crouch = (partner_state_.flags & kFlagCrouching) != 0;
        motion.shots = shot_pulses_;
        motion.reload = (partner_state_.flags & kFlagReloading) != 0;
        const float cur_throw = throw_left_.load(std::memory_order_relaxed);
        const bool throwing = cur_throw > 0.0f;
        if (throwing) {
            throw_left_.store(std::max(0.0f, cur_throw - FrameTime()), std::memory_order_relaxed);
        }
        motion.throw_grenade = throwing;
        motion.dead = pvp_dead_;
        const uint8_t remote = RemoteId();
        motion.generation = pvp::Enabled() ? pvp::Generation(remote) : 0;
        if (!native_body_) pose_layer::AfterBodyTick(pose_context_, actor_, anim_, motion);
    }
    {   // the walk's clip has to advance (BLACK_COOP_PROBE_WALK=1)
        static const bool probe = [] { const char* v = std::getenv("BLACK_COOP_PROBE_WALK"); return v && v[0] == '1'; }();
        static uint32_t n = 0;
        const uint32_t c = R32(anim_ + kAnimClip);
        if (probe && walking_ && c && n++ % 10 == 0)
            LOGI("coop: probe what=walk clip=%s t=%.3f len=%.2f speed=%.2f dt=%.4f quarter=%d", game::coop_anim::ClipOf(actor_).c_str(),
                 G<float>(c + 0x14), G<float>(c + 0x1C), speed_, dt, move_quarter_);
    }

    ReturnSlot(lent);

    // the controller goes away again: the tick of the engine must not
    // touch the body. The pawn keeps its permanent one (A1): its native tick
    // is run with the controller taken away (sub_001F08D0, coop_world.cpp).
    W32(actor_ + kActorController, pawn_ai_ ? controller_ : 0);

    // the clip that plays now
    const std::string clip = game::coop_anim::ClipOf(actor_);
    if (clip != clip_) {
        clip_ = clip;
        clip_changes_++;
        LOGI("%s", FormatLog("body", {{"what", "clip"},
                                      {"actor", std::to_string(actor_)},
                                      {"clip", clip.empty() ? "none" : clip},
                                      {"state", std::to_string(R32(actor_ + kActorRecord + kRecordState))},
                                      {"speed", LogNumber(speed_)},
                                      {"pose", pose_source_}})
                       .c_str());
    }

    // a line every second, so the log says what the body was doing while
    // it was doing nothing: the clip that did not change is the proof that
    // the body stands still when the partner stands still. The count of the
    // living actors is in the line too: the body is one of them on each peer.
    if (++heartbeat_ >= 60) {
        heartbeat_ = 0;
        // The position of the body is in the line, so a capture can compare
        // it with the pose the host published: the body of the guest has to
        // be where the host said the host's player is.
        const std::string position = LogNumber(partner_state_.position[0]) + "," +
                                     LogNumber(partner_state_.position[1]) + "," +
                                     LogNumber(partner_state_.position[2]);
        // The position of the actor itself, beside the position of the pose:
        // when the physics of the engine moves the body, the two differ.
        const std::string own = LogNumber(G<float>(actor_ + 0xA0)) + "," + LogNumber(G<float>(actor_ + 0xA4)) +
                                "," + LogNumber(G<float>(actor_ + 0xA8));
        LOGI("%s", FormatLog("body", {{"what", "alive"},
                                      {"actor", std::to_string(actor_)},
                                      {"clip", clip_.empty() ? "none" : clip_},
                                      {"state", std::to_string(R32(actor_ + kActorRecord + kRecordState))},
                                      {"speed", LogNumber(speed_)},
                                      {"pose", pose_source_},
                                      {"blocked", blocked_ ? "1" : "0"},
                                      {"pos", position},
                                      {"actor_pos", own},
                                      {"frame", std::to_string(R32(layout::coop::kFrameCount))},
                                      {"live", std::to_string(LiveCount(manager_))}})
                       .c_str());
    }
}

// The host: the shot of the local player's weapon.
//
// The magazine goes down when the weapon fires, and that is the only place
// the shot is exact: the flag of the shooting of the state comes from the
// timer of the muzzle flash and is sampled at 30 Hz, so the guest can miss a
// shot with it.
// The test harness: the trigger does not fire in a run with nobody at the
// keyboard - the weapon stays idle and the magazine never goes down - so
// the harness publishes the shot the way the magazine would have published
// it. The whole chain (the event, the session, the guest, the state 7 and
// the clip) is then the one that runs in a real match, and the gate of the
// two instances can prove it.
//
// The harness is ON by default, because a run of the gate without it has no
// shot at all and the body of the partner never changes its clip.
// It is off unless the environment asks for it: a real session does not want
// a shot that nobody made. `BLACK_COOP_TEST_SHOT=1` gives one shot per
// round, `BLACK_COOP_TEST_SHOT=2` keeps the shot coming
// every two seconds, which is what a soak run wants (and what the harness
// was written for); the default is one shot per round, so a run of the gate
// does not fill the event queue of the session.
void Body::TestFire() {
    static const int mode = [] {
        const char* value = dev::Env("BLACK_COOP_TEST_SHOT");
        if (value == nullptr) return 0;  // off: a real session has no shot that nobody made
        if (value[0] == '0') return 0;
        if (value[0] == '2') return 2;  // a shot every two seconds
        return 1;                       // one shot per round
    }();
    if (mode == 0) return;
    if (epoch_ == 0) return;
    const uint32_t player = R32(layout::kWorld) + layout::kWorldPlayer;
    if (!player) return;
    const uint32_t weapon = R32(player + kActorWeapon);
    if (!weapon) return;
    if (mode == 1) {
        // one shot per round: the chain is exercised once, and the session
        // does not carry a shot every two seconds
        if (test_fire_epoch_ == epoch_) return;
    } else {
        // once every couple of seconds, and only while the round is running
        if (++test_fire_frame_ < 120) return;
        test_fire_frame_ = 0;
    }
    // The trigger does not fire in a run with nobody at the keyboard: the
    // weapon stays idle and the magazine never goes down. The test harness
    // publishes the shot the way the magazine would have published it, so
    // the whole chain - the event, the session, the guest, the state 7 and
    // the clip - is the one that runs in a real match.
    PublishShot();
    if (mode == 1) test_fire_epoch_ = epoch_;
}

void Body::PublishLocalShot() {
    const uint32_t player = R32(layout::kWorld) + layout::kWorldPlayer;
    if (!player) return;
    const uint32_t weapon = R32(player + kActorWeapon);
    if (!weapon) {
        have_ammo_ = false;
        return;
    }
    const uint32_t inventory = R32(weapon + 0xF4);
    const uint16_t ammo = inventory ? G<uint16_t>(inventory + 0x18) : 0;
    // Another weapon in the hands has a magazine of its own: a switch to one
    // with fewer rounds is not a shot (the partner's body played the shot on
    // every change of weapon).
    if (!have_ammo_ || weapon != last_ammo_weapon_ || inventory != last_ammo_inventory_) {
        last_ammo_ = ammo;
        last_ammo_weapon_ = weapon;
        last_ammo_inventory_ = inventory;
        have_ammo_ = true;
        return;
    }
    if (ammo >= last_ammo_) {
        last_ammo_ = ammo;
        return;
    }
    last_ammo_ = ammo;
    PublishShot();
}

// The event of the shot: the origin, the direction and how long the shot is
// held.
void Body::PublishShot() {
    const uint32_t player = R32(layout::kWorld) + layout::kWorldPlayer;
    if (!player) return;
    const uint32_t weapon = R32(player + kActorWeapon);
    net::coop::Event event;
    event.state.start_epoch = epoch_;
    event.state.event_type = static_cast<uint8_t>(net::coop::EventType::Shot);
    event.state.value = kShotSeconds;
    event.state.extra = ++shot_serial_;
    event.state.pos[0] = G<float>(player + 0x100);
    event.state.pos[1] = G<float>(player + 0x104);
    event.state.pos[2] = G<float>(player + 0x108);
    event.state.dir[0] = G<float>(player + 0xF0);
    event.state.dir[1] = G<float>(player + 0xF4);
    event.state.dir[2] = G<float>(player + 0xF8);
    // A line per shot: only in the verbose log, as the guest's line of the
    // same shot (the gate pairs the two).
    if (net::coop::Verbose())
    LOGI("%s", FormatLog("body", {{"what", "publish"},
                                  {"event", "shot"},
                                  {"epoch", std::to_string(epoch_)},
                                  {"seconds", LogNumber(kShotSeconds)},
                                  {"weapon", std::to_string(weapon)}})
                   .c_str());
    if (publisher_) publisher_(event);
}

void Body::LogSummary() {
    LOGI("%s", FormatLog("body", {{"what", "summary"},
                                  {"actor", std::to_string(actor_)},
                                  {"created", std::to_string(created_)},
                                  {"shots", std::to_string(shots_)},
                                  {"clip_changes", std::to_string(clip_changes_)},
                                  {"clip", clip_.empty() ? "none" : clip_},
                                  {"failed", std::to_string(failed_)}})
                   .c_str());
}

namespace {
std::array<std::unique_ptr<Body>, net::kMaxPlayers> g_remote_bodies;
}

void BodyManager::FrameAll() {
    if (Adapter::Get().IsEnabled() &&
        (Adapter::Get().IsReloading() || !Adapter::Get().LevelLoaded())) {
        return;
    }
    if (pvp::Enabled() && net::NetworkManager::Get().IsConnected()) {
        // The primary body follows the other of the first two players: when
        // that player is gone its model leaves the world with it.
        const uint8_t primary = net::NetworkManager::Get().GetLocalPlayerId() == 0 ? 1 : 0;
        if (net::NetworkManager::Get().GetPresentMask() & (1u << primary)) Body::Get().Frame();
        else Body::Get().ReleaseActor();
    } else {
        Body::Get().Frame();
    }

    if (!pvp::Enabled() || !net::NetworkManager::Get().IsConnected()) return;

    const uint8_t local_id = net::NetworkManager::Get().GetLocalPlayerId();
    // The primary partner (the other of the two players) is driven by the
    // singleton above (Body::Get().Frame()). It must not be driven again as a
    // remote proxy, or two bodies write into the same actor/clip and the
    // torso contorts (the enemy's pose overwrites the ally's native torso,
    // hands end up at the floor, etc.).
    const uint8_t primary_partner = (local_id == 0) ? 1 : 0;
    const uint8_t mask = net::NetworkManager::Get().GetPresentMask();

    for (uint8_t id = 0; id < net::kMaxPlayers; ++id) {
        if (id == local_id || id == primary_partner) continue;
        if (mask & (1u << id)) {
            if (!g_remote_bodies[id]) {
                g_remote_bodies[id] = Body::MakeRemote(id);
            }
            if (g_remote_bodies[id]) {
                // Remote bodies beyond the primary partner: frame, gun, audio
                // and effects are pulled from the remote state (remote_id) via
                // Update()/Partner(). The primary partner is driven by the
                // singleton (Body::Get().Frame()) above and must not be
                // repeated here, or two bodies write into the same actor/clip.
                g_remote_bodies[id]->FrameRemote();
            }
        } else if (g_remote_bodies[id]) {
            // the player left: its actor goes back to the pool, not left frozen
            g_remote_bodies[id]->ReleaseActor();
            g_remote_bodies[id].reset();
        }
    }

    // Pairwise physical collision relaxation between active remote puppets
    for (uint8_t i = 0; i < net::kMaxPlayers; ++i) {
        if (i == local_id || !(mask & (1u << i))) continue;
        if (game::mp::match::ProtectionRemaining(i) > 0 || game::mp::match::Health(i) <= 0) continue;
        Body* b1 = GetBodyForPlayer(i);
        if (!b1 || !b1->Actor()) continue;
        float pos1[3]{};
        float spd1 = 0.0f; uint32_t flg1 = 0;
        if (!b1->PartnerPlace(pos1, &spd1, &flg1)) continue;

        for (uint8_t j = i + 1; j < net::kMaxPlayers; ++j) {
            if (j == local_id || !(mask & (1u << j))) continue;
            if (game::mp::match::ProtectionRemaining(j) > 0 || game::mp::match::Health(j) <= 0) continue;
            Body* b2 = GetBodyForPlayer(j);
            if (!b2 || !b2->Actor()) continue;
            float pos2[3]{};
            float spd2 = 0.0f; uint32_t flg2 = 0;
            if (!b2->PartnerPlace(pos2, &spd2, &flg2)) continue;

            const float dx = pos1[0] - pos2[0];
            const float dy = std::abs(pos1[1] - pos2[1]);
            const float dz = pos1[2] - pos2[2];
            if (dy > 1.80f) continue;
            const float dist_sq = dx * dx + dz * dz;
            constexpr float kMinDist = 0.80f;
            if (dist_sq < kMinDist * kMinDist && dist_sq > 0.0001f) {
                const float dist = std::sqrt(dist_sq);
                const float pen = (kMinDist - dist) * 0.5f;
                const float nx = dx / dist;
                const float nz = dz / dist;

                pos1[0] += nx * pen; pos1[2] += nz * pen;
                pos2[0] -= nx * pen; pos2[2] -= nz * pen;

                kernel::G<float>(b1->Actor() + layout::coop::kActorPosition) = pos1[0];
                kernel::G<float>(b1->Actor() + layout::coop::kActorPosition + 8) = pos1[2];
                kernel::G<float>(b2->Actor() + layout::coop::kActorPosition) = pos2[0];
                kernel::G<float>(b2->Actor() + layout::coop::kActorPosition + 8) = pos2[2];
            }
        }
    }
}

void BodyManager::OnLevelTeardown(uint32_t manager) {
    Body::Get().OnLevelTeardown(manager);
    for (auto& body : g_remote_bodies) {
        if (body) {
            body->OnLevelTeardown(manager);
            body.reset();
        }
    }
}

bool BodyManager::ForeignAnimTick(uint32_t anim) {
    if (Body::Get().ForeignAnimTick(anim)) return true;
    for (const auto& body : g_remote_bodies) {
        if (body && body->ForeignAnimTick(anim)) return true;
    }
    return false;
}

bool BodyManager::OwnsActor(uint32_t actor) {
    if (!actor) return false;
    if (actor == Body::Get().Actor()) return true;
    for (const auto& body : g_remote_bodies) {
        if (body && body->Actor() == actor) return true;
    }
    return false;
}

uint8_t BodyManager::GetPlayerForActor(uint32_t actor) {
    if (!actor) return 0xFF;
    if (actor == Body::Get().Actor()) return Body::Get().RemoteId();
    for (uint8_t i = 0; i < net::kMaxPlayers; ++i) {
        if (g_remote_bodies[i] && g_remote_bodies[i]->Actor() == actor) {
            return i;
        }
    }
    const uint32_t world = kernel::R32(layout::kWorld);
    if (world && actor == (world + layout::kWorldPlayer)) {
        return net::NetworkManager::Get().GetLocalPlayerId();
    }
    return 0xFF;
}

Body* BodyManager::GetBodyForPlayer(uint8_t player_id) {
    const uint8_t local_id = net::NetworkManager::Get().GetLocalPlayerId();
    const uint8_t primary = (local_id == 0) ? 1 : 0;
    if (player_id == primary) return &Body::Get();
    if (player_id < net::kMaxPlayers) return g_remote_bodies[player_id].get();
    return nullptr;
}

bool BodyManager::HitBones(uint8_t player_id, float out[25][3]) {
    Body* b = GetBodyForPlayer(player_id);
    return b ? b->HitBones(out) : false;
}

bool BodyManager::PartnerPlace(uint8_t player_id, float position[3], float* speed, uint32_t* flags) {
    Body* b = GetBodyForPlayer(player_id);
    return b ? b->PartnerPlace(position, speed, flags) : false;
}

bool BodyManager::PartnerHead(uint8_t player_id, float position[3]) {
    Body* b = GetBodyForPlayer(player_id);
    return b ? b->PartnerHead(position) : false;
}

}  // namespace coop
}  // namespace game

// 0x001F0860, the part of the tick of the actor that belongs to the player.
//
// The tick of an actor is 0x001F08D0, and it is dispatched by the vtable of
// the actor (`+0x44`); 0x001F0860 is the part of it that the player path
// calls (`x86_recomp.52.cpp:18730`). The body is driven from here, on the
// engine's thread: the body has no AI controller of its own, so the engine
// does not tick it - the tick of the actor returns before the animation when
// `actor+0x324` is null - and the body does the three calls of the tail of
// the tick itself.
//
// The body acts once a frame, no matter how many actors the engine ticks.
//
// Preserve the complete guest context: Body sets register arguments before
// CallGuest, and CallGuest preserves those assigned values, not the caller's
// original values. XMM registers and flags also belong to the native caller.
X86_EXTERN_FUNC(__imp__sub_001F0860);
X86_FUNC(sub_001F0860) {
    // The tick of the engine comes first: it leaves the registers of the
    // guest the way the engine had them, and the anim set's methods read
    // them.
    __imp__sub_001F0860(ctx, base);
    const X86Context saved = ctx;
    game::coop::BodyManager::FrameAll();
    ctx = saved;
}

// Which rays reach the body of the partner (docs/COOP-PLANO.md, D2).
//
// The body is an actor of the manager with a collider of its own, so the
// raycast of the world finds it. Only the soldiers of the campaign may hit
// it: their shots at the pawn are what the AI of the host does to the
// guest. Every other ray passes through it - the protagonist's own shots
// (no shot between the two players) and, above all, the ray with which
// the host validates the shot of the guest, which starts inside the pawn.
//
// sub_001CDDE0 is the callback of the broadphase, cdecl with a plain
// `ret`: [esp+4] is the collider, whose owner is at +0x34, and [esp+0xC] is
// the ray, whose shooter is at +0x24 (the engine itself skips the shooter,
// `001CDDFD`). AL=1 means keep visiting the candidates (001CDF13 /
// 001CDF19). The caller clears the arguments, so the early return pops the
// return address and nothing else - the convention of every early return
// of the project (`esp += 4` plus what the callee would pop).
X86_EXTERN_FUNC(__imp__sub_001CDDE0);
X86_FUNC(sub_001CDDE0) {
    const uint32_t collider = R32(ctx.esp + 4);
    const uint32_t owner = collider ? R32(collider + 0x34) : 0;
    if (owner && game::coop::BodyManager::OwnsActor(owner)) {
        const uint32_t ray = R32(ctx.esp + 0xC);
        const uint32_t shooter = ray ? R32(ray + 0x24) : 0;
        const uint32_t type = shooter ? R32(shooter + game::coop::kActorType) : 0;
        // A sight ray of the AI looks through the pawn (stage 3, A9): the
        // pawn is what the soldier wants to see, not what hides it.
        const bool soldier = shooter && shooter != owner && type == game::coop::kTypeSoldier &&
                             !game::coop::combat::SightRay();
        // The first few of each kind, so a run says which rays reach the
        // pawn: the evidence that the shots of the AI go through here is
        // what F3 needs.
        static std::atomic<uint32_t> logged[2]{};
        if (logged[soldier ? 1 : 0].fetch_add(1, std::memory_order_relaxed) < 6) {
            LOGI("coop: body_ray shooter=0x%08X type=%u hit=%d", shooter, type, soldier ? 1 : 0);
        }
        if (!soldier) {
            ctx.eax = (ctx.eax & 0xFFFFFF00u) | 1u;
            ctx.esp += 4;
            return;
        }
    }
    __imp__sub_001CDDE0(ctx, base);
}

// The AI decision is left entirely native. This hook records only direct
// references inside its controller to the local protagonist or the partner
// body.
X86_EXTERN_FUNC(__imp__sub_001E5EF0);
X86_FUNC(sub_001E5EF0) {
    const uint32_t controller = ctx.eax;
    __imp__sub_001E5EF0(ctx, base);
    game::coop::Body::Get().ProbeAIDecision(controller);
}

// The release of every living actor at the end of a level: ESI is the
// manager. The body lets go of its place in the table of the AI first.
X86_EXTERN_FUNC(__imp__sub_001DA3A0);
X86_FUNC(sub_001DA3A0) {
    game::tdm::native_session::BeforeLevelTeardown(ctx.esi);
    game::coop::BodyManager::OnLevelTeardown(ctx.esi);
    __imp__sub_001DA3A0(ctx, base);
}

// The selector of a blend tree (`sub_0009AA80`) picks one of its children
// with a float parameter of the animation, truncated, and does not check
// that the child exists: [esp+8] is the node (the count of the children is
// the byte at +1, the children at +0x10, the index of the parameter is the
// first word of `*(node+8)`), [esp+0xC] the parameters (`sub_0009B3B0`:
// the values at +index*4, how many there are at +0x118).
//
// The body of the partner animates through the slot of a soldier's type,
// and its controller does not carry every parameter that type's trees
// read: the guest died the moment the body started to walk, an index past
// the children. A value out of range is put back in range before the
// selector reads it. A value in range is not touched, so nothing that works
// today changes - only what would have crashed (docs/COOP-PLANO.md, F4).
X86_EXTERN_FUNC(__imp__sub_0009AA80);
X86_FUNC(sub_0009AA80) {
    const uint32_t node = R32(ctx.esp + 8);
    const uint32_t params = R32(ctx.esp + 0xC);
    const int count = node ? static_cast<int8_t>(G<uint8_t>(node + 1)) : 0;
    const uint32_t which = (node && count > 0) ? R32(node + 8) : 0;
    if (which && params) {
        const uint32_t index = R32(which);
        if (index < 0x46 && index < R32(params + 0x118)) {
            float& value = G<float>(params + index * 4);
            const float top = static_cast<float>(count - 1);
            if (!(value >= 0.0f)) {
                value = 0.0f;
            } else if (value >= static_cast<float>(count)) {
                value = top;
            }
        }
    }
    __imp__sub_0009AA80(ctx, base);
}

// The memory of the clip of the body (docs/COOP-PLANO.md, F4).
//
// The builder of a clip (`sub_000925F0`, from the attach) takes all of the
// clip's working memory from `sub_00093F50(size)` - cdecl, the size at
// [esp+4], the block in EAX - which asks the allocator at `[0x002CE6B4]`.
// When the body is made, that allocator hands out memory that a SOLDIER of
// the level is still using (measured: the poses at `clip+0x54`, the tracks
// from `clip+0x8C` and the parameters of the blend trees at `clip+0x98C`
// were all inside one soldier's memory). The two of them animated through
// the same memory: the partner flickered between its pose and the
// soldier's, and when it walked it took the soldier's parameters and fell
// over. During the body's attach the block comes from the system memory,
// zeroed, and belongs to the body alone.
X86_EXTERN_FUNC(__imp__sub_00093F50);
X86_FUNC(sub_00093F50) {
    if (game::coop::g_body_attaching) {
        const uint32_t size = R32(ctx.esp + 4);
        const uint32_t block = size ? mem::AllocSystem(size, 16) : 0;
        if (block) {
            std::memset(HostPtr(block), 0, size);
            ctx.eax = block;
            ctx.esp += 4;
            return;
        }
    }
    __imp__sub_00093F50(ctx, base);
}

// The draw of one attachment of a character (EAX = the attachment; the
// level of detail and the light on the stack, `ret 8`). The model goes where
// the bone of its locator is: the matrix at `[attachment+8] + 0x40`. The gun
// the partner holds is an attachment of the hand (`Body::Frame`), and the
// body's bones are its own: for a moment the frame of the locator can be
// unset, and the matrix became the address 0x40 (the host fell in the draw
// list, `sub_0016F690`). An attachment with no frame is not drawn that
// frame; the next one has it again.
X86_EXTERN_FUNC(__imp__sub_001C3CE0);
X86_FUNC(sub_001C3CE0) {
    if (ctx.eax && !R32(ctx.eax + 8)) {
        ctx.esp += 12;  // the return and the two arguments: `ret 8`
        return;
    }
    __imp__sub_001C3CE0(ctx, base);
}

// The events of a clip (`sub_001E8830(lo, hi, anim)`, cdecl, from the advance
// of a clip `sub_001805B0`): the reload's "magazine in" (0xE6600000/
// 0xB12FC567) fills the magazine, others draw or put away the weapon, throw
// the grenade... all on the actor's weapon (`actor+0x29C`). The partner's
// body has no weapon of its own, and a clip of the upper layer that carries
// such an event (SH_AR_U_113, measured) crashed both peers on the null
// weapon. The body only shows the pose: what the events do belongs to the
// player on the other side, so they are not run for the body.
X86_EXTERN_FUNC(__imp__sub_001E8830);
X86_FUNC(sub_001E8830) {
    const uint32_t anim = R32(ctx.esp + 0x0C);
    const uint32_t actor = anim ? R32(anim) : 0;
    if (actor && (game::coop::BodyManager::OwnsActor(actor) || game::tdm::native_session::OwnsActor(actor))) {
        static uint32_t told = 0;
        if (told++ < 8)
            LOGI("coop: body what=clip_event_skipped event=%08X/%08X", R32(ctx.esp + 4), R32(ctx.esp + 8));
        ctx.esp += 4;  // `ret`
        return;
    }
    __imp__sub_001E8830(ctx, base);
}
