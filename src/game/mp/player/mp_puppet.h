#pragma once
// The partner's body: the actor that stands in for the partner in the
// local world, on both the host and the guest.
//
// The co-op runs two copies of the level: the host owns the world and the
// guest mirrors it. Each world has its own local player and the level's
// actors; this layer supplies the visual actor of the remote player.
//
// The body is an actor of the engine, made the way the engine makes one
// (`0x001DF340`): it comes from the pool of the actor manager and goes into
// the list of the living actors, and being in that list is what makes the
// engine tick it, and the tick is what runs the animation.
//
// The animation is driven by the state that comes over the network:
//
//  - the record at `actor+0x32C` says what the body is doing: standing (1),
//    aiming (13) and the shot (7). The table of the states and the clips
//    they produce is in `.agents/teamwork/coop/anim/STATE_TABLE.md`;
//  - the speed at `actor+0x2D8` says how fast the body is going, and the
//    anim set of the character type picks the walk clip by itself when the
//    body moves (the record does not carry the speed);
//  - the position and the direction go in with the engine's own calls
//    (`0x001CE660` and `0x001CE600`).
//
// The body is not an object of the level: the pair of the identity stays at
// 0/0, so the level script never gets a handle on it and the matcher of the
// objectives never matches it (LAYOUT.md §2 and §8).
//
// The engine's memory is only touched on the engine's thread: `CurrentContext()`
// dereferences a thread local that is null on the thread that draws.
//
// The offsets and their proofs are in `.agents/teamwork/coop/LAYOUT.md`.

#include <atomic>
#include <cstdint>
#include <functional>
#include <array>
#include <memory>
#include <string>

#include "net/coop_protocol.h"
#include "net/network.h"
#include "mp_puppet_presentation.h"
#include "mp_puppet_pose.h"

namespace game {
namespace coop {

// The body of the partner.
//
// Each peer owns one. The host also publishes the shots of its own weapon,
// because the guest's body has to play the shot clip when the partner fires.
class Body {
public:
    static Body& Get();

    // Restricted bootstrap experiment: explicit pose, optional procedural animation.
    // These objects are cosmetic proxies, never network participants or AI.
    struct NativePose {
        float position[3]{};
        float yaw = 0;
        bool procedural = false;
        pose_layer::BodyMotion motion;
    };
    struct NativeSnapshot {
        uint32_t actor = 0, animation = 0, clip = 0, pose = 0;
        float position[3]{};
        std::array<float, 25 * 16> bones{};
        pose_layer::Report procedural;
    };
    static std::unique_ptr<Body> MakeNativeBody();
    bool TickNativeBody(const NativePose& pose);
    bool SnapshotNativeBody(NativeSnapshot* out) const;
    bool DetachedNativeBody() const;
    void RetireNativeBody(); // engine thread; release pooled actor, retain reusable animation buffers
    // engine thread: the player left - give the actor back to the pool so its
    // model does not stay in the world, frozen (a later Frame makes a new one)
    void ReleaseActor();
    bool NativeBodyInManager(uint32_t manager) const { return native_body_ && actor_ && manager_==manager; }

    // A body for one more remote player (TDM with more than two players).
    // The singleton shows the primary partner; every other remote player gets one
    // of these. It follows the player's replicated state (NetworkManager::GetPlayerState),
    // is never the pawn and plays no audio of its own. Engine thread only.
    static std::unique_ptr<Body> MakeRemote(uint8_t player_id);
    void FrameRemote();
    bool IsRemoteProxy() const { return remote_id_ != 0xFF; }
    // The player this body shows: its own id for a proxy, else the partner.
    uint8_t RemoteId() const;

    // The round. The epoch travels with every event, and an event of an
    // older round is dropped by the session, so the body has to know which
    // round it is in to publish an event the guest will apply.
    void SetEpoch(uint32_t epoch) {
        epoch_ = epoch;
        local_gait_flags_.store(0, std::memory_order_relaxed);
        presentation_.Reset();
        aim_hold_ = 0.0f;
        damaged_ = false;
        pending_shot_events_.store(0, std::memory_order_relaxed);
        flash_left_.store(0.0f, std::memory_order_relaxed);
        shot_left_.store(0.0f, std::memory_order_relaxed);
        throw_left_.store(0.0f, std::memory_order_relaxed);
    }
    uint32_t GetEpoch() const { return epoch_; }
    uint32_t LocalGaitFlags() const { return local_gait_flags_.load(std::memory_order_relaxed); }

    void TriggerGrenadeThrow() { throw_left_.store(0.85f, std::memory_order_relaxed); }

    // The host publishes the events of the world through the session. The
    // adapter gives the body the same publisher the world layer has.
    using EventPublisher = std::function<void(const net::coop::Event&)>;
    void SetEventPublisher(EventPublisher publisher) { publisher_ = std::move(publisher); }

    // (A) The adapter's event handler hands the events of the world to the
    // body as well: the shot of the partner is the state 7 of the record.
    bool ApplyEvent(const net::coop::Event& event);

    // Optional instrumentation at the native AI decision boundary. It scans
    // the controller for direct references to the protagonist or the partner
    // body, without changing the AI's decision or its cleanup path.
    void ProbeAIDecision(uint32_t controller);

    // Optional instrumentation of the soldiers of the level: what the
    // engine gives an actor of the campaign that the body does not have.
    void ProbeLevelSoldiers();

    // The frame of the engine, on the engine's thread. The body follows
    // the partner and animates once a frame. The body drives its own
    // animation, so it does not need the engine to tick it.
    void Frame();

    // The level goes away: the body lets go of the actor before the engine
    // releases it (sub_001DA3A0, ESI = the manager).
    void OnLevelTeardown(uint32_t manager);

    // The native draw submits a muzzle effect only during a short shot pulse.
    bool MuzzleFlashActive() const { return flash_left_.load(std::memory_order_relaxed) > 0.0f; }
    uint32_t MuzzleFlashActor() const { return flash_actor_; }

    // Whether a tick of this animation controller is the body's and not
    // one of its own calls: the engine's render path must not animate it.
    bool ForeignAnimTick(uint32_t anim) const { return anim == anim_ && actor_ && !animating_; }
    // Inside the body's own animation tick (the pose layer's counter).
    bool InOwnTick() const { return animating_; }
    pose_layer::Context& PoseContext() { return pose_context_; }

    // The camera of the diagnostic looks at the partner.
    //
    // A first person camera does not turn to the partner by itself: to see
    // the partner, the player has to look for it. With
    // BLACK_COOP_LOOK_AT_PARTNER=1 the camera turns to the body of the
    // partner, so a run without a person at the keyboard can show what the
    // partner looks like.
    //
    // The controller is the one the mouse writes: the yaw at `+0x18` and the
    // pitch at `+0x1C`, in degrees, the yaw to the left and the pitch down.
    // It returns true when it took the camera over.
    bool LookAtPartner(uint32_t controller);
    uint32_t NearestEnemy(uint32_t player) const;

    // Whether this copy of the body is the pawn: the one that lives in the
    // world of the host and that the AI of the campaign can shoot.
    bool IsPawn() const;
    // The damage the pawn took. The life goes down, and the mission is lost
    // when it is gone.
    void ApplyDamage(float amount);

    // The place of the partner, as the body sees it: the feet, the speed
    // and the flags. The tag of the partner is drawn with it, so the tag
    // is exactly where the body is.
    bool PartnerPlace(float position[3], float* speed, uint32_t* flags) const;
    // Engine thread only. Actual rendered bones, or a third-person stance
    // proxy for the local first-person protagonist (whose mesh is arms only).
    bool HitBones(float out[25][3]) const;
    bool PartnerHitBones(float out[25][3]) const;
    bool LocalHitBones(uint32_t player, float out[25][3]) const;
    void TraceHitRig(uint32_t player) const;
    // The head of the drawn body (any thread; the engine's thread writes it
    // once a frame). False when the body has no pose to take it from.
    bool PartnerHead(float position[3]) const {
        if (!head_valid_.load(std::memory_order_acquire)) return false;
        for (int i = 0; i < 3; ++i) position[i] = head_[i].load(std::memory_order_relaxed);
        return true;
    }

    // The stage 3 (docs/COOP-ETAPA3-IA-DANO-GATILHOS.md, A1): on the host the
    // pawn carries a controller of its own for good - the body's controller,
    // with a vtable of native `ret` gadgets - so the AI of the campaign can
    // take it as a target without reading a null. AiPawn is the pawn when
    // that controller is in place, else 0 (the engine's thread).
    uint32_t AiPawn() const;
    uint32_t PawnController() const { return pawn_ai_ ? controller_ : 0; }
    // The pawn's feet a frame ago and now, for the area triggers of the host
    // (D). False before the pawn has two frames.
    bool PawnPath(float from[3], float to[3]) const;

    // What the gate reads.
    uint32_t Actor() const { return actor_; }
    uint32_t CreatedCount() const { return created_; }
    uint32_t ShotEvents() const { return shots_; }
    uint32_t ClipChanges() const { return clip_changes_; }
    const std::string& Clip() const { return clip_; }

    // The end of the session: one line, so a test can read the round.
    void LogSummary();

    // The death of the local protagonist loses the co-op on both sides. The
    // game's frame watches it (Adapter::EngineFrame): the body's own tick
    // stops when the body dies, and a death must not wait for it.
    void WatchProtagonist();

private:
    Body() = default;
    bool native_body_ = false;
    // The remote player of a proxy (MakeRemote); 0xFF for the singleton.
    uint8_t remote_id_ = 0xFF;
    float remote_prev_[3] = {0.0f, 0.0f, 0.0f};
    float remote_elapsed_ = 0.0f;
    float remote_speed_ = 0.0f;
    bool remote_have_prev_ = false;
    // The pawn is the singleton's alone: a proxy never is one.
    bool PawnHere() const;
    // Binds the model of the remote player's gun to the hand (PvP/TDM).
    void BindRemoteGun(uint32_t partner_weapon, uint32_t desired_entry);

    uint32_t hits_taken_ = 0;  // the shots of the host's soldiers that reached the pawn
    pose_layer::Context pose_context_;
    bool animating_ = false;   // inside the body's own animation calls
    uint32_t watched_epoch_ = 0;
    bool protagonist_dead_ = false;
    bool protagonist_alive_ = false;  // this round's protagonist had a life
    // The parameters of the blend trees: a walking soldier's when the body
    // walks; standing, the three the engine fills for the body itself.
    static constexpr uint32_t kMaxBlendParameters = 0x46;
    static constexpr uint32_t kOwnBlendParameters = 3;
    struct BlendParameters {
        uint32_t count = 0;
        float values[kMaxBlendParameters] = {};
    };
    void BorrowBlendParameters();
    BlendParameters walking_params_;
    // The body's own vector before its first step, and where it was: the
    // body stands with it again once the walk is over.
    BlendParameters own_params_;
    uint32_t own_params_at_ = 0;
    uint32_t frames_since_step_ = 0xFFFF;
    bool walking_ = false;      // the body walks (with a hysteresis on the speed)
    uint32_t slow_frames_ = 0;  // frames in a row under the speed of leaving the walk
    float walk_speed_ = 0.0f;   // the last speed of the walk
    // The light of the body, from the level under its feet.
    void LightBody(uint32_t actor);
    uint32_t light_frame_ = 0;
    // The warp of the test: BLACK_COOP_WARP=x,y,z.
    void TestWarp(uint32_t frame, bool guest);
    // The body of the remote partner, made and driven on either peer.
    bool Create();
    void Update();
    // The slot of the soldier's character type in the table of the anim
    // controllers is lent to the body for the length of its own calls: the
    // anim set finds the controller it works on through the slot.
    void LendSlot(uint32_t saved[3]);
    void ReturnSlot(const uint32_t saved[3]);
    // The position and the direction of the body, with the engine's own
    // calls. It goes in again after the tick of the engine, because the
    // tick may have moved the actor.
    void WriteTransform();
    void WriteTransform(const float* position, const float* direction);
    // The host: the shot of the local player's weapon, when the magazine
    // goes down.
    void PublishLocalShot();
    // The event of the shot, the way the magazine publishes it.
    void PublishShot();
    // The test harness: the host's own player fires, through the engine's
    // trigger, so the shot crosses and the guest's body plays the clip.
    void TestFire();
    // The partner's state, as the network has it. Null when there is no
    // partner yet.
    // The partner, as the body sees it. The body follows the pose the
    // host confirmed, and the angles are converted here from the degrees
    // of the engine to the radians the body works with.
    mutable std::atomic<uint32_t> local_gait_flags_{0};
    struct PartnerState {
        float position[3] = {0.0f, 0.0f, 0.0f};
        float yaw = 0.0f;    // radians, the right positive
        float pitch = 0.0f;  // radians, the up positive
        float speed = 0.0f;  // units a second
        uint32_t flags = 0;
        bool valid = false;
        const char* source = "none";  // "host" or "net", for the log
    };
    PartnerState explicit_probe_pose_;
    PartnerState Partner() const;
    // A matched unit, anim set and visible mesh: a host template, resident
    // arena resources, or a live soldier in ordinary co-op. The native
    // attach requires a valid unit; unavailable resources cause a retry.
    bool FindBodyResources(uint32_t* animset, uint32_t* unit, int* slot, uint32_t mesh_mask[2]) const;
    // The mould of a body (EventType::BodyTemplate). The host publishes the
    // one of its own soldiers once a round; the guest, which simulates no
    // soldier (docs/COOP-CLIENTE.md), makes the partner's body out of it.
    struct Template {
        uint32_t animset = 0;
        uint32_t unit = 0;
        uint32_t slot = 0;
        uint32_t mesh_mask[2] = {0, 0};
        uint32_t clip_table = 0;  // animset+0x0C, as the host read it
        uint32_t resource = 0;    // the unit's first word, as the host read it
        bool valid = false;
    };
    void PublishTemplate();
    bool HostTemplate(uint32_t* animset, uint32_t* unit, int* slot, uint32_t mesh_mask[2]) const;
    Template host_template_;
    uint32_t template_epoch_ = 0;     // the round whose mould went out
    bool template_published_ = false;
    // The animation of the body: the state switch, the anim set's own
    // choice and the animation tick.
    void Animate();
    // The body is still the one this layer made.
    bool Alive() const;

    uint32_t epoch_ = 0;
    EventPublisher publisher_;

    // The body itself.
    uint32_t actor_ = 0;      // the actor of the body
    uint32_t manager_ = 0;    // the manager it came from
    uint32_t controller_ = 0;  // its AI controller
    // The pawn's permanent controller (A1): the vtable of gadgets, in the
    // guest's memory, and whether the pawn carries the controller.
    uint32_t stub_vtable_ = 0;
    bool pawn_ai_ = false;
    void InstallPawnController(uint32_t actor);
    // The radial record an explosion queued for the pawn (+0x1E0): the host
    // hands it to the guest as a PartnerHurt (B) instead of a native tick.
    void DeliverPawnRadial();
    float path_from_[3] = {0.0f, 0.0f, 0.0f};
    float path_to_[3] = {0.0f, 0.0f, 0.0f};
    uint32_t path_frames_ = 0;
    bool gun_given_ = false;  // the model of the gun is on the hand
    // The node of the hand in the frame of a soldier that holds its gun: the
    // three rows and the position (PlaceGun).
    uint32_t gun_node_ = 0;  // the node of the hand the gun hangs from
    // The direction the partner moves in, for the walk by direction.
    float move_last_[3] = {0.0f, 0.0f, 0.0f};
    float move_dir_[3] = {0.0f, 0.0f, 0.0f};
    bool have_move_last_ = false;
    bool have_move_dir_ = false;
    float pace_rate_ = 1.0f;  // how fast the walk's clip plays, smoothed
    int move_quarter_ = 0;  // -1 left, 0 forward, 1 right, 2 back
    uint32_t gun_entry_ = 0;  // the gun's entry in the catalogue of weapons
    uint32_t requested_gun_ = 0;
    uint32_t flash_actor_ = 0; // persistent draw-only effect record; never registered as an actor
    std::atomic<float> flash_left_{0.0f};
    std::atomic<float> head_[3] = {};        // the head of the drawn body
    std::atomic<bool> head_valid_{false};
    void PlaceHead();
    std::atomic<float> hit_bones_[25][3]{};
    std::atomic<uint32_t> hit_sequence_{0};
    std::atomic<bool> hit_valid_{false};
    uint32_t seen_shot_sequence_ = 0;
    std::atomic<uint32_t> pending_shot_events_{0};
    bool fresh_remote_shot_ = false;
    bool MuzzleMatrix(float m[4][4]) const;
    void PlayMuzzleEffects();
    void TickRemoteAudio(bool fire);
    uint32_t audio_manager_ = 0, audio_pool_ = 0;
    uint32_t audio_context_ = 0, audio_entry_ = 0;
    // The context resolved at least one of its samples. One with none (seen
    // on a server: "samples=0 expected=2") crashed the native cue on the next
    // shot, reading through an empty sample slot; it is kept, so it is not
    // rebuilt every shot, but never played nor registered.
    bool audio_ready_ = false;
    uint32_t PlayableAudio() const { return audio_ready_ ? audio_context_ : 0; }
    // The life the context was made in. A context left behind by a death, a
    // rematch or a released body kept a native weapon loop running with
    // nothing to finish it: a reload-like noise that never stopped.
    uint32_t audio_life_ = 0;
    // native: hand the record back to the live manager (not while the world is torn down)
    void ReleaseAudio(bool native);
    void PlayShotEffects();
    bool effects_pending_ = false;
    uint32_t shot_pulses_ = 0;  // the partner's shots the body showed (the pose layer's recoil)
    float aim_hold_ = 0.0f;     // shot hold; PvP refreshes while moving/reloading
    float remote_origin_[3] = {};
    float remote_direction_[3] = {};
    bool have_shot_geometry_ = false;
    int gun_bone_ = -1;      // the bone of the pose the hand is fixed to
    bool gun_placed_ = false;  // PlaceGun wrote the hand's matrix this frame
    float gun_offset_[4][4] = {};  // the locator in the frame of that bone
    void PlaceGun();
    uint32_t anim_ = 0;       // its animation controller
    uint32_t animset_ = 0;    // the anim set of its character type
    uint32_t clip_resource_ = 0;  // persistent system allocation used by anim_
    int slot_ = -1;               // the slot the body borrows in the table of the anim controllers
    // The blocks of the bone matrices of the controller. The engine's
    // constructor of the controller gives it five of them, and the attach
    // of the engine sets them with the identity basis. A controller
    // without them has no skeleton, and the character comes out collapsed.
    uint32_t bones_[5] = {0, 0, 0, 0, 0};

    // The state of the partner the body is showing.

    uint32_t last_frame_ = 0;  // deduplicates Frame()
    bool have_frame_ = false;
    float speed_ = 0.0f;
    // The time the shot state is still held. The event of the shot comes
    // from the network thread and the state is read by the engine's thread,
    // so it is atomic.
    // The state of the partner, as the last frame saw it. The animation
    // runs in its own call and the log of the body is written there, so
    // the state is kept between the two.
    PartnerState partner_state_{};
    presentation::Smoother presentation_;
    // Where the partner has to be: the position of the pose, with the
    // collision of the level resolved. The transform uses it, so the body
    // never walks through a wall.
    bool pvp_dead_ = false;
    uint32_t pvp_life_ = 0;
    float death_yaw_ = 0;
    // A remote player's death is the soldiers' own (sub_001DF830): their
    // dying clips and ragdoll instead of the body.bca "death" pose. The
    // corpse stays where it fell until the player's next life.
    uint32_t corpse_ = 0, corpse_manager_ = 0, corpse_life_ = 0;
    bool NativeDeath(uint32_t life);
    void ReleaseCorpse();
    float target_position_[3] = {0.0f, 0.0f, 0.0f};
    // Whether the synthetic hit already happened.
    bool damaged_ = false;
    // Whether the wall of the level stopped the partner in the last frame.
    bool blocked_ = false;
    // Where the state of the partner came from: "host" when the host owns
    // the pose of the guest, "net" when the pose the host published came
    // over the network. It is in the log, so a capture says which of the
    // two the body is following.
    const char* pose_source_ = "none";
    std::atomic<float> shot_left_{0.0f};
    std::atomic<float> throw_left_{0.0f};
    uint32_t shots_ = 0;      // the shots the body played
    uint32_t shot_serial_ = 0;

    // What the log says.
    std::string clip_;
    uint32_t clip_changes_ = 0;
    uint32_t created_ = 0;
    uint32_t heartbeat_ = 0;
    uint32_t failed_ = 0;
    uint32_t test_fire_frame_ = 0;  // the test harness's trigger
    uint32_t test_fire_epoch_ = 0;  // the round the harness already shot in

    // The host: the magazine of the local player's weapon.
    uint16_t last_ammo_ = 0;
    uint32_t last_ammo_weapon_ = 0, last_ammo_inventory_ = 0;  // the magazine last_ammo_ is of
    bool have_ammo_ = false;
};

// Manages all remote player bodies (primary partner + remote proxies up to 8 players).
class BodyManager {
public:
    static void FrameAll();
    static void OnLevelTeardown(uint32_t manager);
    static bool ForeignAnimTick(uint32_t anim);
    static bool OwnsActor(uint32_t actor);
    static uint8_t GetPlayerForActor(uint32_t actor);
    static Body* GetBodyForPlayer(uint8_t player_id);
    static bool HitBones(uint8_t player_id, float out[25][3]);
    static bool PartnerPlace(uint8_t player_id, float position[3], float* speed, uint32_t* flags);
    static bool PartnerHead(uint8_t player_id, float position[3]);
};

}  // namespace coop
}  // namespace game
