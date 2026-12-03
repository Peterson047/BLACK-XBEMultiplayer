#pragma once
// The co-op world layer: who exists, where it is, and how it dies.
//
// The design is "synchronized copies, not a merged world": each process runs
// the whole retail level, the host is the authority of the world the level
// script reads, and the guest is a replica that reacts and never decides.
//
// This layer is the one that reads the engine's memory and writes it back:
//  - the state of the world (the actors, the objects, the destructibles, the
//    items) goes by the world replication v2 (coop_replication), which uses
//    the engine's calls of this layer (WriteActorPose, ReconcileDeath,
//    ReconcileObject);
//  - the host turns the engine's own damage calls into events, and the guest
//    replays those events through the engine's own damage routine.
//
// The engine offsets are in game/layout.h and their proofs in
// .agents/teamwork/coop/LAYOUT.md; the wire contract is in
// .agents/teamwork/coop/PROTOCOL.md.
//
// How the session layer drives it:
//
//   world.SetRole(Role::kHost) or Role::kGuest
//   world.SetEventPublisher([&session](const net::coop::Event& e) {
//       session.PublishEvent(e);
//   });
//   session.SetEventHandler([](const net::coop::Event& e) { world.ApplyEvent(e); });
//   // a new round
//   world.ResetRound(session.GetStartEpoch());
//   // the end of the session
//   world.LogSummary();

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <mutex>
#include <utility>
#include <vector>

#include "mp_world_pure.h"
#include "net/coop_protocol.h"

namespace game {
namespace coop {

// Which side of the co-op this process is. Offline is the state before the session starts.
enum class Role : uint8_t {
    kOffline = 0,
    kHost = 1,
    kGuest = 2,
};

// What the replay of a damage did.
enum class ReplayResult {
    kApplied,   // the damage went into the actor
    kSkipped,   // the actor was not there to be damaged, and it will not be
    kNoActor,   // the actor is not there yet: it may come
};

// The host's logical participant record. This is separate from the engine's
// embedded local-player block and native actor list: accepted intent is known,
// but a collision-correct remote pose is not yet available.
struct RemotePlayerRecord {
    bool has_recent_input = false;
    uint8_t player_id = 0;
    uint32_t epoch = 0;
    uint32_t host_frame = 0;
    net::coop::PlayerInput last_input{};
};

// The damage the engine's own routine was given, as the hook caught it.
struct DamageCall {
    uint32_t actor = 0;         // the actor the routine was called on
    // The identity, taken before the call: the death clears the pair at
    // actor+0x08 and actor+0x0C, so reading it afterwards finds nothing.
    uint32_t native_a = 0;
    uint32_t native_b = 0;
    uint32_t generation = 0;
    uint32_t actor_type = 0;
    float origin[3] = {0, 0, 0};    // where the hit landed, in world space
    float direction[3] = {0, 0, 0}; // where the hit came from
    float health_before = 0.0f;
    float health_after = 0.0f;
    float damage = 0.0f;
    float radius = 0.0f;
    uint32_t type = 0;  // 1, 2 or 3
    uint32_t flag = 0;
    // The controller's hit state: the mode in the low byte and the body
    // part in the next. The damage routine reads them and skips the damage
    // for some body parts, so the guest has to have the same.
    uint32_t weapon_id = 0;
    uint32_t body_part = 0;
    uint32_t hit_state = 0;
};

// The activation of an actor, as the engine's own routine was given it.
//
// The activation is 0x001DA4F0(actor, descriptor, third, ...). The actor is
// the one the engine gives, the descriptor is the unit of the level the actor
// comes from, and the third is the value the routine takes in a register.
// The rest of the arguments are the identity of the object, the transform of
// the spawn and four values of the level script.
struct ActivationCall {
    uint32_t actor = 0;
    uint32_t descriptor = 0;
    uint32_t third = 0;
    uint32_t key_a = 0;
    uint32_t key_b = 0;
    uint32_t arg6 = 0;
    uint32_t arg7 = 0;
    uint32_t arg8 = 0;
    uint32_t arg9 = 0;
    float transform[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

class World {
public:
    static World& Get();

    // The session layer tells the world layer which side it is. The host
    // publishes, the guest reacts, and the offline process does neither.
    void SetRole(Role role);
    Role GetRole() const { return role_.load(std::memory_order_acquire); }
    bool IsHost() const { return GetRole() == Role::kHost; }
    bool IsGuest() const { return GetRole() == Role::kGuest; }

    // The round. Everything that crosses the network carries it, and a
    // packet of an older round is dropped.
    void SetEpoch(uint32_t epoch);
    // A new round: the counters start again.
    void ResetRound(uint32_t epoch);

    // A damage of the host on the client's copy of its actor, through the
    // engine's own routine: the reaction and the death are the engine's.
    bool PlayHostDamage(const net::coop::Event& event);

    // The guest: the host's damage, replayed through the engine's own damage
    // routine, so the engine runs the whole death chain in its own order.
    //
    // The routine is not safe to run twice for the same hit: a second death
    // takes a second corpse and removes the actor from the manager again. The
    // world layer therefore checks the order of the events and the state of
    // the actor before it applies anything, and counts what it skips.
    bool ApplyEvent(const net::coop::Event& event);

    // The host: the events the world layer produced. The session layer takes
    // them, gives them their sequence number and sends them.
    //
    // The publisher is called from the thread that runs the engine and it is
    // set from the thread that draws, so it is under the lock. The call
    // itself is made with a copy and with the lock let go: the publisher
    // goes to the session and to the network, and the lock of the world
    // layer is never held while another lock is taken.
    using EventPublisher = std::function<void(const net::coop::Event&)>;
    void SetEventPublisher(EventPublisher publisher);
    std::vector<net::coop::Event> TakePendingEvents();

    // The host: the engine activated an actor.
    //
    // The two copies of the level do not activate the same objects at the
    // same time - the level script reacts to where the player is, and the
    // two players are in different places - so the host tells the guest
    // which actor of the level it activated. The guest is never a source:
    // it activates only what the host named.
    void PublishActivation(const ActivationCall& call);

    // The guest: the host's activation, applied on the engine's thread.
    //
    // It runs in the actor's tick, like the damage: the engine's memory is
    // not to be touched from any other thread.
    bool ApplyActivation(const net::coop::Event& event);

    // Who is born is the host's to say (docs/COOP-PLANO.md, D7).
    //
    // The host: its level script asked for soldiers - the spawn point, the
    // group or the template the hooks in coop_world.cpp caught - and the
    // guest is told the request and what came out of it.
    void PublishScriptSpawn(net::coop::ScriptSpawnState spawn);
    // The guest: whether a request of the guest's own level script is held
    // back. The script asks again on its own ticks; the soldier is born when
    // the host's word comes, through the same request on the same object.
    bool HoldGuestSpawn(const char* fn, uint32_t object);
    // The guest: the requests of the host, made again, on the engine's thread,
    // at the top of the update of the world (`sub_001F1080`), where the
    // engine's own spawners run and no list of the world is being walked.
    void ProcessPendingSpawns();
    // A soldier the guest made again this frame has not had its first tick:
    // its shape of collision is not up yet, and a query on it (its death, a
    // body made next to it) read a count of planes of nothing and wrote past
    // the stack (measured, twice: `sub_00069930` from `sub_0006A6F0`). The
    // rest of the queue, and the partner's body, wait a frame.
    bool BornThisFrame() const { return born_frame_ == R32Frame(); }
    // A soldier was born in this frame by another path (the client's
    // spawns, coop_actors.cpp): the same guard holds for it.
    void MarkBornThisFrame() { born_frame_ = R32Frame(); }

    // The objects of the level that break (docs/COOP-PLANO.md, D8): the host
    // owns their life. The host publishes each damage its native routine
    // applied; the guest holds back its own, asks the host for the ones of
    // its own bullets, and makes the host's calls again.
    void PublishObjectDamage(uint8_t kind, uint32_t object, uint32_t part, float damage, uint32_t flag, float before,
                             int32_t stage_before);
    // The guest: whether the guest's own call is held back. A call of the
    // guest's own bullet becomes a request to the host.
    // The guest's own bullet hit an object of one life whose life is already
    // gone: the impact still lets it go and pushes it on the host (the door the
    // second shot throws open). A request marked "impact only".
    void AskObjectImpact(uint32_t object, float damage);
    bool HoldGuestObjectDamage(uint8_t kind, uint32_t object, uint32_t part, float damage, uint32_t flag,
                               bool local_bullet);
    void ShatterBreakable(uint32_t object, const float point[3], const float dir[3], float damage);
    // The test harness (BLACK_COOP_TEST_BREAK=host|guest): breaks the parts
    // of the objects the bullets met, through that side's own path.
    void NoteHitObject(uint32_t object);
    void TestBreak();
    // The host: the guest's requests on objects, at the top of the update of
    // the world. A break lets go of pieces, and applied from inside the tick
    // of an actor it hung the engine's thread of the host.
    void ProcessGuestObjectHits();
    // The lost co-op (docs/COOP-PLANO.md, D10): the local protagonist dies
    // through the engine's own damage routine, so the engine takes this side
    // to the screen of the failure the way it does in the game of one
    // player. The damage is not published: it is this side's own.
    bool KillLocalProtagonist();
    // The guest: one of the local protagonist's own methods (its vtable
    // offset), on the engine's thread, the way KillLocalProtagonist calls
    // its generic damage (stage 3, B). Returns EAX.
    uint32_t CallProtagonist(uint32_t vtable_offset, std::initializer_list<uint32_t> args);
    // The guest: the living actor with this key (the shooter of a PartnerHurt).
    uint32_t FindActor(uint32_t key_a, uint32_t key_b) const { return FindLiveActor(key_a, key_b); }

    // The graph of the level script (docs/COOP-PLANO.md, D9): the host's
    // signals are the guest's. The hook of sub_001B48A0 asks these.
    // The host: a signal of an object of the script, at the top level.
    void PublishScriptSignal(uint32_t emitter, uint32_t activator);
    // The guest: whether its own signal is held back (and, for an area
    // trigger, asked of the host).
    bool HoldGuestSignal(uint32_t emitter, uint32_t activator);
    bool InSignalReplay() const { return signal_replay_ > 0; }

    // The guest: the engine's own level script activated an actor.
    //
    // The guest's script runs the whole level, so it activates the objects
    // of the level on its own. When it activates one the host has already
    // activated, the guest's actor takes the host's generation, so the two
    // sides agree on which actor is which.
    void AfterGuestActivation(uint32_t actor, uint32_t key_a, uint32_t key_b);

    // What the host published about one object of the level.
    //
    // The host activates the same object more than once - the level script
    // brings it back - so the generations of the host are a queue, in the
    // order the host made them. The guest's own level script activates the
    // object too, and each of its actors takes the generation of the host
    // that goes with it.
    struct HostActivation {
        uint32_t key_a = 0;
        uint32_t key_b = 0;
        ActivationLedger ledger;  // the generations of the host, in order
    };

    // What the world layer counted during the round.
    uint32_t UnpairedCount() const { return counters_.unpaired.load(std::memory_order_acquire); }
    uint32_t DivergentCount() const { return counters_.divergent.load(std::memory_order_acquire); }

    // The end of the session: one summary line, so a test can read the
    // round without reading the whole log.
    void LogSummary();

    // The host: the engine's own damage routine fired. The hook in
    // coop_world.cpp hands the call over here.
    void PublishDamage(const DamageCall& call);
    // An event of the world that the mission publishes: the loss of the
    // co-op. It goes out through the world so that the two sides count it
    // the same way - the count of the events is what the gate compares.
    void PublishWorldEvent(const net::coop::Event& event);
    // The guest's own shot, tested when it is fired against the soldiers it
    // sees and asked of the host. It is the one source of the guest's hits:
    // the native ray of the guest does not meet the soldiers where they are
    // drawn, and a shot it put in nothing never reached the impact at all.
    // True when it asked the host for a soldier.
    bool GuestRayHit(uint32_t player, uint32_t definition);
    // A native impact of the guest's own bullet. It is asked of the host
    // only when the test of the shot did not already ask for that soldier.
    void SubmitLocalHit(const DamageCall& call, const float origin[3]);
    bool QueueGuestHit(const net::coop::Event& event);
    void ProcessGuestHits();
    void TestGuestBullet();

    // The test harness: the host kills the nearest living actor, so the
    // replication of the death can be checked without a player at the
    // keyboard. The kill goes through the engine's own damage routine, so
    // it is published and replayed like any other damage.
    // It returns false when there is no living actor to kill yet.
    bool ArmTestKill();

    // The guest: the actor's own tick ran. The host's transform goes in
    // now, and the events that arrived are applied.
    void AfterActorTick(uint32_t actor);

    // The host: transfer the newest guest intent from the network mailbox to
    // engine-thread state. The actor hook calls this before the native actor
    // tick and the frame guard prevents draining once per actor. This stages
    // intent only; it must not be applied to the local player singleton.
    void BeforeActorTick(uint32_t actor);
    // A render/UI reader may copy this logical record safely. It is not a pose
    // and is not wired into the native player or actor systems.
    RemotePlayerRecord RemotePlayer() const {
        std::lock_guard<std::mutex> lock(remote_player_mutex_);
        return remote_player_;
    }
    // The host: the pose of the partner, as the host owns it. A reader may
    // copy it safely; it is the pose the host publishes to the guest.
    // Whether the straight line from one place to another is free of the
    // static geometry of the level, and where a body would stop if it is
    // not. The body of the partner uses it so that it does not walk through
    // the walls of the level.
    //
    // The query is the engine's own: the same raycast the validation of a
    // shot uses, against the static geometry and the solid objects of the
    // world.
    bool ResolveMove(const float* from, const float* to, float* resolved) const;

    // The actors the manager holds (the partner's body and the recycled
    // ones left out). The engine's thread only.
    uint32_t EnumerateActors(std::vector<uint32_t>* actors) const;
    // One actor's state for the snapshot. The engine's thread only.
    void ReadActorState(uint32_t actor, net::coop::ActorState* state) const;

    // The world v2 (docs/COOP-REPLICACAO-V2.md, 4). The guest: the host's
    // pose on an actor, through the engine's own "set the direction" and
    // "set the position", with no chase: the replication already
    // interpolated it.
    void WriteActorPose(uint32_t actor, const float pos[3], float yaw, float pitch);
    // The guest: the host's actor is dead and the guest's is not, and no
    // damage of the host is on its way: the death, through the engine's own
    // damage routine (the line has reason=reconcile and no seq).
    bool ReconcileDeath(uint32_t actor);
    uint32_t ReconciledDeaths() const { return reconciled_deaths_.load(std::memory_order_acquire); }
    // The guest: the pair line, from the replication's bindings (S3). The
    // legacy pairing of the snapshot stops saying it.
    void ReportPairing(uint32_t paired, uint32_t unpaired, uint32_t missing);
    // The guest, the world v2 (S5): a Destruction of the host for this
    // object still waits in the queue (the event makes it good, not the state).
    bool DestructionPending(uint32_t object);
    // The guest, the world v2 (S5): a destructible behind the host's stable
    // state, made good through the replay of an object's damage that the
    // replication built (reason=reconcile; a refusal is not a divergence).
    // kNoActor when the native tick of the last replay has not run yet.
    ReplayResult ReconcileObject(const net::coop::Event& event);
    // The engine's thread, at the top of the update of the world: the part
    // of a new round that is the engine's (the partner).
    void EngineFrame();

    PartnerPose Partner() const {
        std::lock_guard<std::mutex> lock(partner_mutex_);
        return partner_;
    }

private:
    World() = default;
    std::vector<net::coop::Event> guest_hits_;
    // The guest: the request itself, from the test of the shot or from a
    // native impact.
    void SendHitIntent(const DamageCall& call, const float origin[3], const char* source);
    // The guest: the soldier the test of the last shot asked for, and when.
    // A native impact of the same bullet on the same soldier comes in the
    // same call or a little later (the impact far away waits for the flight
    // of the bullet), and it is not asked a second time. The engine's
    // thread is the only one that touches these.
    uint32_t claim_key_a_ = 0;
    uint32_t claim_key_b_ = 0;
    uint32_t claim_generation_ = 0;
    std::chrono::steady_clock::time_point claim_time_{};
    uint32_t guest_shots_ = 0;
    uint32_t guest_shot_misses_ = 0;
    // The guest's shots in the round's summary (always written): the hits
    // the guest asked for and, on the host, asked / applied / refused.
    std::atomic<uint32_t> hits_sent_{0};
    std::atomic<uint32_t> hits_asked_{0};
    std::atomic<uint32_t> hits_applied_{0};
    std::atomic<uint32_t> hits_refused_{0};

    // One actor of the copy: the pointer of the actor and its state.
    //
    // The copy is taken by the engine's own thread, so the thread that draws
    // never reads the engine's memory.
    struct ActorCopy {
        uint32_t actor = 0;            // the pointer of the actor
        net::coop::ActorState state{};  // its identity and its state
    };

    // The engine's thread: the copy of the live actors.
    //
    // The thread that draws must not read the engine's memory: the engine
    // changes it while it runs, and the list of the actors can lose a slot
    // between the read of the pointer and the read of the actor, which is a
    // wild read in the address space of the host. So the engine's own thread
    // takes a copy of what the other thread needs, and the other thread
    // works on the copy.
    void TakeActorCopy();
    // The copy the engine's thread left, read under the lock.
    // The copy, and the engine frame it was taken in.
    std::vector<ActorCopy> CopyActors(uint32_t* frame = nullptr);
    // The guest: the host's state onto one actor, through the engine's own
    // calls.
    // The guest: one damage, through the engine's own damage routine.
    ReplayResult ReplayDamage(const net::coop::Event& event, uint32_t waits, bool reconcile = false);
    // The guest: one request of soldiers of the host, made again.
    ReplayResult ReplaySpawn(const net::coop::Event& event, uint32_t waits);
    // The guest is inside the replay of a request of the host: the hooks of
    // the spawn let it through.
    bool spawn_replay_ = false;
    uint32_t held_spawns_ = 0;
    // The guest: one damage of an object of the host, made again.
    ReplayResult ReplayObjectDamage(const net::coop::Event& event, bool reconcile = false);
    // The guest: objects whose state the replication made good this round;
    // a late event of theirs that finds no part of its stage is already done.
    std::vector<uint32_t> reconciled_objects_;  // the engine's thread only
    // The host: a request of the guest's bullet on an object.
    void ApplyGuestObjectHit(const net::coop::Event& event);
    bool object_replay_ = false;
    ObjectReplayFrames object_replay_frames_;
    uint32_t held_object_damage_ = 0;
    uint32_t shattered_ = 0;  // the guest's replays of a whole shattering impact
    uint32_t already_reconciled_ = 0;
    std::vector<uint32_t> hit_objects_;  // the engine's thread only
    std::vector<net::coop::Event> guest_object_hits_;  // the engine's thread only
    // The guest: one signal of the host, sent again.
    ReplayResult ReplaySignal(const net::coop::Event& event);
    // The host: the guest's area trigger, fired here.
    void ApplyGuestTrigger(const net::coop::Event& event);
    std::vector<net::coop::Event> guest_triggers_;  // the engine's thread only
    int signal_replay_ = 0;
    uint32_t born_frame_ = 0xFFFFFFFFu;  // the engine's frame of the last birth made again
    static uint32_t R32Frame();
    // The host: when each emitter last sent a signal of its own, so a
    // request of the guest for the same one, at the same moment, is not a
    // second signal. The engine's thread only.
    std::vector<std::pair<uint32_t, std::chrono::steady_clock::time_point>> recent_signals_;
    uint32_t held_signals_ = 0;
    // The guest: the events that arrived outside the engine's thread, in the
    // order of the sequence. An event that waits for its actor holds the
    // ones behind it: the order of the events is the order of the protocol.
    void ProcessPendingEvents();
    // The guest: the event goes into the queue, in the order of the
    // sequence.
    void QueueEvent(const net::coop::Event& event);
    // The guest: the position of the host's actor with this identity, from
    // the world v2's newest record of it. It is the position of the actor, and not the
    // point of the impact, so it tells two actors of the same object of the
    // level apart.
    bool HostActorPosition(const net::coop::EventState& state, float* position);
    // The guest: the living actor with this identity, or zero.
    uint32_t FindLiveActor(uint32_t key_a, uint32_t key_b) const;
    // The guest: what the host published about this object of the level.
    // The pointer is only good while the lock is held: the caller keeps it.
    HostActivation* FindHostActivation(uint32_t key_a, uint32_t key_b);
    // The same, with the lock already held.
    HostActivation* FindHostActivationLocked(uint32_t key_a, uint32_t key_b);

    // The host: the pose of the partner.
    //
    // The partner is a kinematic participant: it is not an actor of the
    // engine, it does not collide, the manager of the actors does not know
    // it and the script of the level does not see it. The host integrates
    // the intent of the guest into this pose and publishes it; the body of
    // the guest follows that pose and nothing else.
    //
    // The look of the guest is a delta and is applied once, when the input
    // arrives. The stick is a state and is applied every frame, while the
    // guest holds it.
    void ApplyPartnerLook(const net::coop::PlayerInput& input);
    void UpdatePartnerPose(uint32_t frame, float dt);
    // The pose of the host itself, as the guest sees it.
    void UpdateHostPose(uint32_t frame, float dt);
    // The partner is gone: the round changed or the input stopped coming.
    void ResetPartner();
    // The partner is placed where the host's own player is, and the heading
    // of the world is taken from that player.
    void PlacePartner();
    // The pose goes to the guest.
    void PublishPartnerPose(uint32_t frame, const PartnerPose& pose);
    // The pose of the host itself, and the sample of its speed.
    PartnerPose host_pose_{};
    float host_last_position_[3] = {0.0f, 0.0f, 0.0f};
    bool host_have_speed_ = false;
    // The pose of the host that was published the last time, for the change
    // and the keep alive.
    PartnerPose published_host_{};
    bool have_published_host_ = false;
    uint32_t last_host_pose_frame_ = 0xFFFFFFFFu;

    // The role and the round are written by the thread that draws and read
    // by the thread that runs the engine: they are atomic.
    std::atomic<Role> role_{Role::kOffline};
    std::atomic<uint32_t> last_remote_input_frame_{0xFFFFFFFFu};
    std::atomic<uint32_t> remote_input_last_seen_frame_{0};
    std::atomic<bool> have_remote_input_sample_{false};
    mutable std::mutex remote_player_mutex_;
    RemotePlayerRecord remote_player_{};
    // The pose of the partner that the host owns, and the reference of the
    // heading of the world. The mutex is the one of the shared state: the
    // engine's thread writes the pose and the thread that draws may read
    // it.
    mutable std::mutex partner_mutex_;
    PartnerPose partner_{};
    Heading partner_heading_{};
    bool partner_placed_ = false;
    // The pose that was published the last time, to know whether it
    // changed, and the frame of that publication, for the keep alive.
    PartnerPose published_partner_{};
    bool have_published_partner_ = false;
    uint32_t last_pose_frame_ = 0xFFFFFFFFu;
    std::atomic<uint32_t> epoch_{0};
    std::atomic<bool> partner_reset_pending_{false};
    std::atomic<uint32_t> reconciled_deaths_{0};
    WorldCounters counters_;
    EventOrder order_;

    // The lock of the state that the thread that runs the engine and the
    // thread that draws both touch. It is never held while the code calls
    // out - into the guest, into the session or into the network - because
    // those take locks of their own and the orders would cross.
    std::mutex mutex_;
    uint32_t last_unpaired_ = 0;  // what the last pairing said, to log the change
    uint32_t last_missing_ = 0;
    // The last pair line, so it is said when the pairing changed.
    // The kill of the test harness: the thread that draws arms it and the
    // thread that runs the engine fires it.
    uint32_t test_kill_actor_ = 0;   // the actor the test harness is going to kill
    uint32_t test_kill_key_a_ = 0;
    uint32_t test_kill_key_b_ = 0;
    uint32_t test_kill_generation_ = 0;
    // The events that arrived outside the engine's thread, and how many
    // times each of them waited for the actor it is about.
    //
    // The queue is in the order of the sequence: an event that waits for
    // its actor stays at the head of the queue, and the events behind it
    // wait for it. The engine's death chain is not safe out of order.
    struct PendingEvent {
        net::coop::Event event{};
        uint32_t waits = 0;
    };
    std::vector<PendingEvent> pending_events_;
    // The frame the events were last taken in. The tick of the actor runs
    // once per actor, and the events are applied once per frame.
    uint32_t last_event_frame_ = 0;
    // The copy of the live actors, taken by the engine's own thread. The
    // thread that draws works on this and never on the engine's memory.
    std::vector<ActorCopy> actor_copy_;
    bool actor_copy_valid_ = false;
    uint32_t actor_copy_frame_ = 0;
    uint32_t last_copy_frame_ = 0;
    std::vector<net::coop::Event> outgoing_events_;
    // The activations the host published and the guest has not seen the
    // actor of yet. The guest's own script activates the objects of the
    // level on the engine's thread and the host's word arrives on the
    // thread that draws, so the list is under the lock.
    std::vector<HostActivation> host_activations_;
    EventPublisher publisher_;
};

// The time of the engine's frame, in seconds (coop_world.cpp).
float FrameSeconds();

}  // namespace coop
}  // namespace game
