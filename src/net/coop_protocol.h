#pragma once

// The co-op wire format.
//
// The host owns the world. Most state messages travel host -> guest, while
// readiness, player input, and event acknowledgements travel guest -> host.
// The design is in .agents/teamwork/coop/PROTOCOL.md.
//
// Nothing here touches the game. The encoding is a set of free functions over
// plain bytes, so the whole protocol can be exercised by a standalone test
// without the game's assets.

#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "net/network.h"

namespace net {
namespace coop {

// One datagram of the snapshot carries at most this many actors. 24 actors
// of 40 bytes plus the headers stay inside the 1200 byte path that survives
// a NAT, and the level uses fewer than ten.
constexpr size_t kMaxActorsPerSnapshot = 24;
// The whole snapshot: the live list of the manager is read up to 64 slots
// (World::EnumerateActors), so a world of more than one datagram goes out in
// parts (SnapshotHeader::part_index / part_count) and the guest puts them
// back together before it applies them.
constexpr size_t kMaxSnapshotActors = 64;
constexpr size_t kMaxSnapshotParts = (kMaxSnapshotActors + kMaxActorsPerSnapshot - 1) / kMaxActorsPerSnapshot;
// The layout of the snapshot header, in SnapshotHeader::version. A guest of
// another layout reads a different header, so it refuses the datagram.
constexpr uint16_t kSnapshotVersion = 2;

constexpr size_t kPacketHeaderSize = 12;
constexpr size_t kActorStateSize = 40;
constexpr size_t kSnapshotHeaderSize = 28;
constexpr size_t kMaxSnapshotBytes = kPacketHeaderSize + kSnapshotHeaderSize + kMaxActorsPerSnapshot * kActorStateSize;

// The one switch of the co-op's chatty lines: a line per snapshot, per event,
// per resend, per damage. They are off unless BLACK_COOP_VERBOSE=1.
// Read once: it is asked in hot paths.
inline bool Verbose() {
    static const bool enabled = [] {
        const char* value = std::getenv("BLACK_COOP_VERBOSE");
        return value && value[0] == '1';
    }();
    return enabled;
}

// Player intent axes map -32767..32767 linearly to -1..1. -32768 is
// reserved and rejected. Look axes carry the sender's game-scaled mouse delta
// in fixed point (64 wire units per count); sensitivity/inversion are already
// applied by the sender, so a receiver must not apply them a second time.
constexpr int16_t kInputAxisMin = -32767;
constexpr int16_t kInputAxisMax = 32767;
constexpr uint16_t kInputFire = 1u << 0;
constexpr uint16_t kInputAim = 1u << 1;
constexpr uint16_t kInputCrouch = 1u << 2;
constexpr uint16_t kInputUse = 1u << 3;
constexpr uint16_t kInputJump = 1u << 4;
constexpr uint16_t kInputKnownButtons = kInputFire | kInputAim | kInputCrouch | kInputUse | kInputJump;

// The state of the session. The host is the only one that changes it.
enum class Phase : uint8_t {
    Idle = 0,       // nothing happened yet
    Lobby = 1,      // the peers are in the room, nobody has loaded
    Loading = 2,    // the host named the mission, the processes are loading it
    InMission = 3,  // the mission started on both sides
    Ended = 4,      // the mission is over
};

// A host can enter InMission before a guest's first loaded acknowledgement
// arrives (solo start / lost UDP packet). Retry until that guest's own bit
// is acknowledged, rather than treating the host's phase as confirmation.
constexpr bool NeedsLoadedAcknowledgement(Phase phase, uint8_t player, uint8_t loaded_mask) {
    return phase != Phase::Idle && phase != Phase::Ended && player < kMaxPlayers &&
           !(loaded_mask & (1u << player));
}

// RoomState::reserved carries the session mode without changing packet size.
// ReadyState::reserved keeps the failure choice in its low byte; the high
// byte acknowledges the mode, so older coop guests cannot start a PvP round.
enum class GameMode : uint8_t { Coop = 0, PvpArena = 1, Tdm = 2 };
constexpr uint16_t kReadyModeShift = 8;
// PvP revision 13: one-based shot weapon IDs, jump input and kill-feed metadata.
constexpr uint16_t ReadyModeTag(GameMode mode) {
    return mode == GameMode::PvpArena ? 0x8C : mode == GameMode::Tdm ? 0x8D : 0;
}
constexpr bool ReadyModeMatches(GameMode mode,uint16_t reserved){
    return (reserved>>kReadyModeShift)==ReadyModeTag(mode);
}

// What the host tells the guest about the world.
enum class EventType : uint8_t {
    ActorDamaged = 0,
    ActorDied = 1,
    ObjectInteracted = 2,  // unused: it was a bullet's impact (docs/COOP-RE.md, 4)
    ItemPicked = 3,
    ObjectiveChanged = 4,
    MissionEnded = 5,
    NamedEvent = 6,  // one of the level script's own named events
    // The host damaged an object of the level, through its own routine; the
    // guest makes the same call, and the same thresholds of the life give the
    // same breaks. The fields are those of ObjectHitIntent, and radius is
    // the life of the object (or of the part) before the damage. generation
    // is the host's engine frame: damage from distinct frames must leave a
    // native object tick between them, even when received in one batch.
    // activation.arg7 is the stage before the call (arg8 == 1 marks it).
    // Native part indices can move when another piece is removed.
    Destruction = 7,
    // The host activated an actor. The two copies of the level do not
    // activate the same objects at the same time - the level script reacts
    // to where the player is, and the two players are in different places -
    // so the guest has to be told, or the two worlds are not the same world.
    ActorActivated = 8,
    // The host fired a shot. The shooting flag of the player's state is a
    // level trigger: it comes from the timer of the muzzle flash and it is
    // sampled at 30 Hz, so the guest can miss a shot. The host knows when
    // the shot happened - the magazine went down - so the host publishes the
    // shot as an event and the guest puts the partner's body in the state 7
    // (the shot of the animation record) for the length of the shot.
    // The number is appended: the numbers are part of the wire.
    Shot = 9,
    HitIntent = 10,       // guest request; never an authoritative damage event
    CommandAccepted = 11, // reliable receipt; extra is the guest command sequence
    MissionProgress = 12, // per-player native objective/exit state
    // The co-op is lost: one of the two participants died.
    MissionFailed = 13,
    // The host's level script asked for soldiers. Only the host's script
    // decides who is born: the guest's own requests are held back, and the
    // guest makes the same request on the same object of the level when the
    // host's word comes. The payload is a ScriptSpawnState in `text`.
    ScriptSpawn = 14,
    // The guest's own bullet damaged an object of the level (a door, a
    // window, a crate): a request, like HitIntent. The host applies it
    // through its own native routine and the result comes back as a
    // Destruction. native_a/b = the key of the object, extra = its address
    // (the same in both processes), object_type = 3 (one life) or 4 (parts),
    // event_id = the part, value = the damage, hit_state = the flag.
    ObjectHitIntent = 15,
    // The host's level script sent a signal (sub_001B48A0): the emitter's
    // targets run their vtable+8. The script of a level is a graph of these,
    // and the guest's copy follows the host's. extra = the emitter (the same
    // address in both processes), native_a/b = its key, event_id = its class,
    // object_type = the activator (0 none, 1 a player, 2 an actor) and
    // activation.arg6/arg7 = the key of an actor activator.
    ScriptSignal = 16,
    // The guest's own area trigger fired (a request, like HitIntent): the
    // host fires the same trigger. extra = the trigger, native_a/b = its key.
    TriggerIntent = 17,
    // The host's mould of a body: what the guest needs to make the partner's
    // body without a soldier of its own (docs/COOP-CLIENTE.md, fase 2). The
    // level's data loads at the same addresses in the two processes, so the
    // addresses travel, with the words the guest checks before it uses them:
    // extra = the anim set, native_a = the unit, event_id = the slot of the
    // anim controllers, activation.arg6/arg7 = the mask of the meshes,
    // hit_state = the clip table of the anim set (animset+0x0C), native_b =
    // the resource of the unit (the unit's first word).
    BodyTemplate = 18,
    // Retired by the world v2 (S4: the ObjectRec); the number stays, and the
    // guest takes it and does nothing.
    // An object of the level moved on the host (a door the shot threw open,
    // a crate an explosion pushed): its matrix, while it moves, about ten
    // times a second (docs/COOP-CLIENTE.md). extra = the object (the same
    // address in the two processes), native_a/b = its key, event_id = its
    // class (vtable), object_type = its type, activation.transform[0..2] =
    // the position (+0xA0), pos = the up row (+0x80), dir = the front row
    // (+0x90), hit_state = 1 when the host's object has a body of physics.
    ObjectMotion = 19,
    // An item of the level was taken (`sub_001BED90`: obj+0x154 goes to 1).
    // PickupTaken was the host's word that the item is gone; retired by the
    // world v2 (S6: the taken bit of the PickupRec), the number stays.
    // PickupIntent is the guest's request: its player took it, and the host
    // says whether it was there. extra = the item (the same address in the
    // two processes), native_a/b = its key, event_id = its class (vtable),
    // object_type = its type, pos = where it is.
    PickupTaken = 20,
    PickupIntent = 21,
    // The host's answer to a PickupIntent (docs/COOP-REPLICACAO-V2.md, 5):
    // granted - the host took the item and the guest's own pickup gives it -
    // or refused, with the reason in event_id (1 no such item, 2 already
    // taken, 3 too far). generation = the item's NetId, extra = the address
    // the guest named, hit_state = the host's item.
    PickupGranted = 22,
    PickupRefused = 23,
    // The host's soldiers hurt the guest (docs/COOP-ETAPA3-IA-DANO-GATILHOS.md,
    // B): a bullet, a radial record or a generic damage reached the pawn on
    // the host, and the guest applies it to its own protagonist with the
    // protagonist's own methods. damage_type = the kind (1 bullet, 2 radial,
    // 3 generic), value = the damage, pos = the hit point or the origin, dir
    // = the direction, radius, flags, hit_state = the part | the weapon << 8,
    // event_id = the damage event's type, native_a/b/generation = the
    // shooter's key, object_type = its type, activation.transform[0..2] =
    // its feet, extra = the host's frame (game/coop_combat_pure.h).
    PartnerHurt = 24,
    // The guest's player pushed a dynamic object of the level (a table): a
    // request, like ObjectHitIntent (game/coop_combat_pure.h, PushOf). The
    // host pushes its own object with the engine's impulse and the pose comes
    // back in the world v2. generation = the object's NetId, extra = its
    // address, native_a/b = its key, pos = where the push lands, dir = the
    // direction (level), value = how hard.
    PushIntent = 25,
    PvpShot = 26,  // event_id=shot sequence, native_b=match id; command: generation=shooter life, native_a=target life, extra=weapon; pos eye, dir normalized
    PvpMatch = 28, // host: versioned match state in text
    PvpRematch = 29, // command: event_id=finished match id, ready for rematch
    PvpPlayer = 27, // native_a=match id; host event: event_id=player, generation=life, value=HP, hit_state=kills, extra=deaths; flags&1 spawn at pos

    PvpLoadoutCommand = 30, // flags0 choose/1 equipped ack/2 open/3 moved/4 close; native_b match, generation life, native_a request, extra weapon wire id
    PvpLoadoutState = 31, // host: event_id player, flags0 granted/1 confirmed/2 refused/3 opened/5 closed; radius remaining armory ms; same identity fields

    GrenadeThrow = 32, // pos=start pos, dir=velocity, generation=thrower actor/id, native_b=match_id
    PvpSpawnAck = 33,  // client->host fast spawn confirmation: event_id=player, generation=spawn generation, native_b=match_id
    PvpTeamSwitch = 34, // client->host balanced team switch request: event_id=player, native_b=match_id, flags=desired team (0 or 1)
};

enum ActorFlags : uint16_t {
    kActorDead = 1 << 0,
    kActorCrouching = 1 << 1,
    kActorFiring = 1 << 2,
    kActorAiming = 1 << 3,
};

#pragma pack(push, 1)

// What the guest needs to reproduce an activation of the host.
//
// The activation is the engine's own 0x001DA4F0(actor, descriptor, third,
// ...): the actor is the one the engine gives, the descriptor is the unit of
// the level the actor comes from, and the third is the value the routine
// takes in a register.
//
// The descriptor is not an address that travels: the two processes run the
// same level and the manager's table of units is in the same place in the
// two, so what travels is the place in that table. The transform is not an
// address either - it lives in the stack of the caller - so what travels is
// its content: the position of the spawn and the angle of it.
//
// The identity (the pair and the generation) and the type are already in the
// event, and the activation writes them itself, so they do not travel twice.
struct ActivationState {
    int32_t descriptor_offset;  // the descriptor's place in the manager's table of units
    uint32_t third;              // the value the activation takes in the register
    uint32_t arg6;               // the sixth argument of the activation
    uint32_t arg7;
    uint32_t arg8;
    uint32_t arg9;
    float transform[4];          // the spawn: x, y, z and the angle
};

// One actor of the world, as the host sees it.
//
// The identity is the native pair the engine gives an actor, plus its
// generation. The pair at actor+8 / actor+0xC is the engine's own object key
// — the engine matches objects with it — and the generation at actor+0x374
// comes from the manager's activation counter at manager+0x8524, which the
// engine bumps once per activation. Two processes that run the same level
// script activate the same objects in the same order, so both the pair and
// the generation agree on their own.
//
// The generation is not a local counter and it is not optional: the death
// clears the pair, and the same script object can be activated again later.
struct ActorState {
    uint32_t native_a;  // actor+8
    uint32_t native_b;  // actor+C
    uint32_t generation;  // actor+0x374
    uint16_t type;  // actor+0xC4
    uint16_t flags;  // ActorFlags
    float pos[3];
    float yaw;
    float pitch;
    float health;  // actor+0x2F0
};

// The first twelve bytes keep the places they had in the first layout; what
// came after them is appended.
struct SnapshotHeader {
    uint32_t start_epoch;  // the round; a packet from an older round is dropped
    uint32_t actor_count;  // the actors in this datagram (in an assembled snapshot: all of them)
    uint8_t part_index;
    uint8_t part_count;
    uint16_t version;      // kSnapshotVersion
    // Nonzero and monotonic inside the round, one number for all the parts
    // of a snapshot. The guest drops a snapshot that is not newer than the
    // last one it applied: UDP reorders, and an old world must not replace
    // a newer one.
    uint32_t sequence;
    uint32_t host_frame;    // the host's engine frame the actors were read in
    uint32_t host_time_ms;  // the host's clock when the snapshot went out
    uint16_t total_actors;  // the actors in all the parts
    uint16_t reserved;
};

struct RoomState {
    uint32_t session_id;
    uint32_t revision;  // monotonic; the guest drops an older room
    uint32_t start_epoch;
    uint8_t mission_id;  // 0 is Veblensk
    uint8_t stage_id;
    uint8_t phase;  // Phase
    uint8_t present_mask;
    uint8_t ready_mask;
    uint8_t loaded_mask;
    uint8_t reserved;
};

// One event of the world, as the host tells it to the guest.
//
// The same struct carries the two kinds of event the level needs:
// - the damage of an actor, with the exact arguments the engine's own damage
//   call takes, so the guest replays the call and not a number;
// - one of the level script's own named events, with its id and its two
//   strings, so the guest fires it locally and its objective matcher advances
//   exactly like the host's.
//
// The objective table itself never crosses the wire: both processes load the
// same LevelDat.bin, so only the events have to be the same.
struct EventState {
    uint32_t start_epoch;
    uint32_t event_seq;  // monotonic inside the round; a repeated one is dropped
    uint8_t event_type;  // EventType
    uint8_t damage_type; // 1, 2 or 3, the type the engine used
    uint16_t object_type;
    uint32_t native_a;
    uint32_t native_b;
    uint32_t generation;  // the generation of the actor the event is about
    float value;          // the damage
    float radius;         // the radius of the damage call
    float pos[3];         // the impact point in world space
    float dir[3];         // the direction the damage came from
    uint16_t flags;       // the engine's seventh argument
    uint16_t reserved;
    // The controller's hit state: the mode in the low byte and the body
    // part in the next. The damage routine skips the damage when the body
    // part is one of 29, 30 and 31, so the guest has to have the same
    // state the host had, or the replay would not do what the host did.
    uint32_t hit_state;
    uint32_t extra;       // who caused it, or a counter
    uint32_t event_id;    // the named event's id
    char text[2][96];     // the named event's two strings
    // What an activation needs, when the event is one. It is at the end so
    // the places of the fields above do not move.
    ActivationState activation;
};

// What a ScriptSpawn carries, in EventState::text, so the places of the
// fields of the event do not move.
//
// The objects of the level script are at the same address in both processes
// (the same level, loaded the same way: measured, every spawn point and
// group of Veblensk had the same address and the same contents on both
// sides). The address is still checked against what the host read from it.
enum class ScriptSpawnKind : uint8_t {
    kPoint = 1,     // sub_001B3030(ESI = spawn point)
    kGroup = 2,     // sub_001B3130(group)
    kTemplate = 3,  // sub_001EB150(list, template)
};

struct ScriptSpawnActor {
    uint32_t native_a;
    uint32_t native_b;
    uint32_t generation;
    uint32_t slot;  // the place of the group the actor took, or 0
};

struct ScriptSpawnState {
    uint8_t kind;   // ScriptSpawnKind
    uint8_t count;  // the actors that came out, up to four
    uint16_t reserved;
    uint32_t object;          // the spawn point, the group or the list
    uint32_t arg;             // the template, for a kTemplate
    uint32_t fingerprint[2];  // what the host read from the object
    ScriptSpawnActor actors[4];
    // The host's NetId of each actor (the world v2, docs/COOP-REPLICACAO-V2.md):
    // the guest binds the actor it makes to it at once. 0 is none.
    uint16_t netid[4];
};
static_assert(sizeof(ScriptSpawnState) <= 192, "the spawn stays within 192 bytes");
static_assert(sizeof(ScriptSpawnState) <= sizeof(EventState::text), "the spawn rides in the text of the event");

struct ReadyState {
    uint32_t start_epoch;
    uint8_t ready;
    uint8_t loaded;
    uint16_t reserved;
};

struct AckState {
    uint32_t start_epoch;
    uint32_t event_seq;  // the last event the guest applied
};

// Guest-to-host intent only. Identity comes from the transport peer mapping;
// authoritative position, health and damage never come from this payload.
struct PlayerInputState {
    uint32_t session_id;  // binds the command to the room that assigned this peer
    uint32_t start_epoch;
    uint32_t input_seq;   // nonzero, monotonic for this player in this epoch
    uint32_t client_tick; // zero is valid until the client's simulation clock starts
    int16_t move_x;
    int16_t move_y;
    int16_t look_x;
    int16_t look_y;
    uint16_t held_buttons;
    uint16_t pressed_buttons;
};

// The pose of a player, as the host confirms it.
//
// The host owns the poses: the guest does not say where it is, it says what
// it wants to do, and the host says where that became. The host publishes
// the pose of itself and the pose of the guest, and the body of the partner
// follows the one that is about the partner.
//
// The version of the format is the number of the message: a new field needs
// a new number, so the two sides can tell which one they speak.
struct PlayerPoseState {
    uint32_t session_id;  // binds the pose to the room that assigned this peer
    uint32_t start_epoch;
    uint32_t pose_seq;    // nonzero, monotonic for this round
    uint32_t host_frame;  // the frame of the engine that computed the pose
    uint32_t player_id;   // whose pose this is: 0 is the host, 1 is the guest
    float position[3];    // the feet of the player, in the world of the host
    float yaw;
    float pitch;
    float speed;          // units a second, for the clip of the walk
    uint32_t flags;       // bit 0: firing, bit 1: aiming, bit 2: crouching, bit 3: reloading, bit 4: moving; PvP bits 5..31: packed gait
    uint32_t reserved;
};

#pragma pack(pop)

// The sizes the wire depends on. The structs are packed, so a field that is
// added or moved shows up here before it shows up on the other side.
static_assert(sizeof(PacketHeader) == kPacketHeaderSize, "the packet header is 12 bytes");
static_assert(sizeof(ActorState) == kActorStateSize, "an actor of the snapshot is 40 bytes");
static_assert(sizeof(SnapshotHeader) == kSnapshotHeaderSize, "the snapshot header is 28 bytes");
static_assert(sizeof(ActivationState) == 40, "the activation of an event is 40 bytes");
static_assert(sizeof(EventState) == 304, "an event is 304 bytes");
static_assert(sizeof(RoomState) == 19, "the room is 19 bytes");
static_assert(sizeof(ReadyState) == 8, "the ready is 8 bytes");
static_assert(sizeof(AckState) == 8, "the acknowledgement is 8 bytes");
static_assert(sizeof(PlayerInputState) == 28, "the input is 28 bytes");
static_assert(sizeof(PlayerPoseState) == 52, "the pose is 52 bytes");
static_assert(sizeof(ScriptSpawnState) == 92, "the spawn is 92 bytes");
static_assert(kMaxSnapshotBytes <= 1200, "a part of the snapshot fits the path that survives a NAT");
static_assert(kMaxSnapshotParts * kMaxActorsPerSnapshot >= kMaxSnapshotActors, "the parts hold the whole world");

// A snapshot of the world, with the actors in it. On the wire it is one
// part: at most kMaxActorsPerSnapshot actors (EncodeSnapshot refuses more).
// The world layer builds, and the guest's session assembles, the whole
// world: up to kMaxSnapshotActors.
struct Snapshot {
    SnapshotHeader header{};
    ActorState actors[kMaxSnapshotActors]{};
};

// The guest's answer to the room: is it ready, has it loaded the mission.
struct Ready {
    ReadyState state{};
};

// The host's event about the world.
struct Event {
    EventState state{};
};

// The room as the host publishes it.
struct Room {
    RoomState state{};
};

struct PlayerInput {
    PlayerInputState state{};
};

// The host drained and staged this input in its co-op tick. This acknowledgement
// does not claim that a pawn moved or that an action affected the world.
struct InputAcceptedState {
    uint32_t session_id;
    uint32_t start_epoch;
    uint32_t accepted_input_seq;
    uint32_t host_frame;
};

struct InputAccepted {
    InputAcceptedState state{};
};

// The pose the host confirmed for the partner.
struct PlayerPose {
    PlayerPoseState state{};
};

// The encoding. Each returns the number of bytes written, or 0 when the
// buffer is too small or the data does not fit. The decoding returns false
// when the data is too short, when the actor count does not match the bytes
// that are there, or when it carries more actors than a snapshot can hold.
size_t EncodeRoom(const Room& room, uint8_t* out, size_t capacity);
bool DecodeRoom(const uint8_t* data, size_t size, Room* out);

size_t EncodeReady(const Ready& ready, uint8_t* out, size_t capacity);
bool DecodeReady(const uint8_t* data, size_t size, Ready* out);

size_t EncodeSnapshot(const Snapshot& snapshot, uint8_t* out, size_t capacity);
bool DecodeSnapshot(const uint8_t* data, size_t size, Snapshot* out);

size_t EncodeEvent(const Event& event, uint8_t* out, size_t capacity);
bool DecodeEvent(const uint8_t* data, size_t size, Event* out);

size_t EncodeAck(const AckState& ack, uint8_t* out, size_t capacity);
bool DecodeAck(const uint8_t* data, size_t size, AckState* out);

// PlayerInput uses an exact-size payload and rejects zero epoch/sequence,
// reserved axis values and unknown button bits on both encode and decode.
size_t EncodePlayerInput(const PlayerInput& input, uint8_t* out, size_t capacity);
bool DecodePlayerInput(const uint8_t* data, size_t size, PlayerInput* out);

size_t EncodeInputAccepted(const InputAccepted& accepted, uint8_t* out, size_t capacity);
bool DecodeInputAccepted(const uint8_t* data, size_t size, InputAccepted* out);

size_t EncodePlayerPose(const PlayerPose& pose, uint8_t* out, size_t capacity);
bool DecodePlayerPose(const uint8_t* data, size_t size, PlayerPose* out);

// The actor of a snapshot that carries the given native identity, or null.
const ActorState* FindActor(const Snapshot& snapshot, uint32_t native_a, uint32_t native_b, uint32_t generation);

// The actor of a snapshot that carries the given native identity, or null.
// The type has to match too, so a different actor that happens to share the
// pair is not mistaken for it.
const ActorState* FindActor(const Snapshot& snapshot, uint32_t native_a, uint32_t native_b, uint32_t generation,
                            uint16_t type);

// The key of an actor, as the snapshot carries it. The pair alone is the
// engine's object key; the generation tells two activations of the same
// script object apart.
inline uint64_t ActorKey(uint32_t native_a, uint32_t native_b) {
    return (static_cast<uint64_t>(native_a) << 32) | native_b;
}

}  // namespace coop
}  // namespace net
