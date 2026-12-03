#pragma once

// The wire of the world replication v2 (docs/COOP-REPLICACAO-V2.md, 2).
//
// One message, MsgType::CoopWorld: a WorldHeader and records. A snapshot of
// the world goes out in up to kMaxParts datagrams with the same snap_seq; a
// record is never split between two parts and each part stands alone (the
// guest applies a part without the others: there is no reassembly). The
// records are absolute and the newest wins, per entity and per component.
//
// Nothing here touches the game: the standalone test reaches all of it.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace net {
namespace coop {
namespace repl {

constexpr uint8_t kWireVersion = 1;
constexpr size_t kDatagram = 1200, kPacketHeader = 12;
constexpr size_t kPartRecordBytes = kDatagram - kPacketHeader - 24;  // 1164
constexpr uint8_t kMaxParts = 4;
// A LiveSet holds a bit per index of a NetId (1..1023).
constexpr uint16_t kLiveSetBits = 1024;
// The parts of an object of parts one DestructHead may carry.
constexpr uint8_t kMaxDestructParts = 64;

#pragma pack(push, 1)
struct WorldHeader {
    uint8_t version, part_index, part_count, flags;  // flags bit0: the part has the LiveSet
    uint32_t session_id, start_epoch, snap_seq, host_frame, host_time_ms;
};
static_assert(sizeof(WorldHeader) == 24, "the header of the world is 24 bytes");
constexpr uint8_t kWorldHasLiveSet = 1;

enum RecType : uint8_t {
    kActor = 1,
    kObject = 2,
    kObjectMatrix = 3,
    kDestruct = 4,
    kPickup = 5,
    kDef = 6,
    kTomb = 7,
    kLiveSet = 8,
};

enum ActorRecFlags : uint8_t {
    kActorRecDead = 1,
    kActorRecFiring = 2,
    kActorRecAiming = 4,
    kActorRecCrouch = 8,
    kActorRecTeleport = 16,
    kActorRecDying = 32,
};

struct ActorRec {
    uint8_t type, flags;  // ActorRecFlags
    uint16_t netid;
    float pos[3];
    int16_t vel[3];  // 1/256 u/s
    uint16_t yaw;    // the full turn in 65536
    int16_t pitch;   // a half turn in 32767
    uint16_t health; // x8
    uint8_t state;   // actor+0x384
    uint8_t anim;    // actor+0x32C
    uint16_t fire;   // the shots (4 bits, wrapping) and the aim of the record (pure::PackFire)
};
static_assert(sizeof(ActorRec) == 32, "an actor record is 32 bytes");

enum ObjectRecFlags : uint8_t { kObjectRest = 1, kObjectBody = 2, kObjectTeleport = 4, kObjectHidden = 8 };

struct ObjectRec {
    uint8_t type, flags;  // ObjectRecFlags
    uint16_t netid;
    float pos[3];
    int16_t quat[4];  // x, y, z, w in 1/32767
};
static_assert(sizeof(ObjectRec) == 24, "an object record is 24 bytes");

struct ObjectMatrixRec {
    uint8_t type, flags;
    uint16_t netid;
    float rows[12];  // +0x70, +0x80, +0x90 and the position, three floats each
};
static_assert(sizeof(ObjectMatrixRec) == 52, "a matrix record is 52 bytes");

struct DestructHead {
    uint8_t type, flags;  // done1 released2
    uint16_t netid;
    uint8_t kind, part_count;
    uint16_t reserved;
};
struct DestructPart {
    float life;
    int8_t stage;
    uint8_t taken;  // +0x1A8
    uint16_t reserved;
};
static_assert(sizeof(DestructHead) == 8 && sizeof(DestructPart) == 8, "a destructible is 8 bytes and 8 a part");

struct PickupRec {
    uint8_t type, flags;  // taken1 linked2 hidereq4
    uint16_t netid;
};
static_assert(sizeof(PickupRec) == 4, "a pickup record is 4 bytes");

enum DefKind : uint8_t { kDefActor = 1, kDefObject = 2, kDefPickup = 3, kDefDrop = 4 };

struct DefRec {
    uint8_t type, kind;  // DefKind
    uint16_t netid;
    uint32_t host_address, key_a, key_b, class_or_gen;  // an object's class (vtable), an actor's generation
    uint16_t obj_type, aux;  // a drop: the netid of the dropper
    uint8_t routine, ordinal;
    uint16_t reserved;
    float pos[3];
};
static_assert(sizeof(DefRec) == 40, "a definition is 40 bytes");

enum TombReason : uint8_t { kTombLeft = 1, kTombRecycled = 2 };

struct TombRec {
    uint8_t type, reason;  // TombReason
    uint16_t netid;
};
struct LiveSetRec {
    uint8_t type, reserved;
    uint16_t bit_count;
    uint8_t bits[128];
};
static_assert(sizeof(TombRec) == 4 && sizeof(LiveSetRec) == 132, "a tomb is 4 bytes and a live set 132");
#pragma pack(pop)

// The size of the record at the front of `data`, or 0 when the type is not
// known or the bytes are too few for it.
size_t RecordSize(const uint8_t* data, size_t size);

bool ValidWorldHeader(const WorldHeader& header);

// One part, decoded. Each record was checked: its type, its size, no NaN nor
// infinity in a float of it.
struct DecodedDestruct {
    DestructHead head{};
    std::vector<DestructPart> parts;
};
struct DecodedPart {
    WorldHeader header{};
    std::vector<ActorRec> actors;
    std::vector<ObjectRec> objects;
    std::vector<ObjectMatrixRec> matrices;
    std::vector<DecodedDestruct> destructs;
    std::vector<PickupRec> pickups;
    std::vector<DefRec> defs;
    std::vector<TombRec> tombs;
    std::vector<LiveSetRec> livesets;
    size_t records = 0;
};

// The payload after the packet header. The whole part is refused when one
// record of it is bad: a part is all or nothing.
bool DecodeWorldPart(const uint8_t* data, size_t size, DecodedPart* out);
// The header and the records, as they go on the wire. 0 when the header is
// not valid, the records are more than kPartRecordBytes or the buffer is
// too small.
size_t EncodeWorldPart(const WorldHeader& header, const uint8_t* records, size_t records_size, uint8_t* out,
                       size_t capacity);

// Records into parts of at most kPartRecordBytes each, never split between
// two. A record goes into the last part when it fits there, or opens a new
// one while there are parts left.
class PartPacker {
public:
    explicit PartPacker(size_t max_parts = kMaxParts) : max_parts_(max_parts) {}
    // False when the record does not fit in the parts this packer may open.
    bool Add(const void* record, size_t size);
    // Would a record of this size fit, with at most `parts` parts open?
    bool Fits(size_t size, size_t parts) const;
    size_t PartCount() const { return parts_.size(); }
    size_t Bytes() const;
    const std::vector<uint8_t>& Part(size_t index) const { return parts_[index]; }
    // Every part with the header in front: part_index and part_count are
    // filled, and the LiveSet flag of each part says whether it has one.
    std::vector<std::vector<uint8_t>> Encode(WorldHeader header) const;
    void Clear() { parts_.clear(); live_.clear(); }

private:
    size_t max_parts_;
    std::vector<std::vector<uint8_t>> parts_;
    std::vector<bool> live_;  // the part has a LiveSet
};

}  // namespace repl
}  // namespace coop
}  // namespace net
