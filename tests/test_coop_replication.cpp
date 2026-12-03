// Standalone test of the world replication v2 (docs/COOP-REPLICACAO-V2.md):
// the wire, the part packer and the pure decisions. No game, no network.
// Build: clang++ -std=c++20 -Isrc -Isdk/runtime tests/test_coop_replication.cpp \
//        src/net/coop_replication_wire.cpp -o /tmp/test_coop_replication && /tmp/test_coop_replication
#include "coop_replication_pure.h"
#include "net/coop_replication_wire.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace net::coop::repl;
namespace pure = game::coop::repl;

namespace {

[[noreturn]] void Fail(const char* message, int line) {
    throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + message);
}

#define CHECK(expr) do { if (!(expr)) Fail(#expr, __LINE__); } while (false)

WorldHeader MakeHeader(uint32_t snap = 7) {
    WorldHeader h{};
    h.version = kWireVersion;
    h.part_index = 0;
    h.part_count = 1;
    h.session_id = 0x1234;
    h.start_epoch = 3;
    h.snap_seq = snap;
    h.host_frame = 900;
    h.host_time_ms = 30000;
    return h;
}

ActorRec MakeActor(uint16_t netid, float x) {
    ActorRec r{};
    r.type = kActor;
    r.flags = kActorRecDying;
    r.netid = netid;
    r.pos[0] = x;
    r.pos[1] = -3.5f;
    r.pos[2] = 61.0f;
    r.vel[0] = pure::QuantVelocity(1.5f);
    r.yaw = pure::QuantYaw(1.0f);
    r.pitch = pure::QuantPitch(-0.25f);
    r.health = pure::QuantHealth(42.5f);
    r.state = 4;
    r.anim = 2;
    return r;
}

std::vector<uint8_t> Part(const WorldHeader& h, const std::vector<uint8_t>& records) {
    std::vector<uint8_t> out(sizeof(WorldHeader) + records.size());
    CHECK(EncodeWorldPart(h, records.data(), records.size(), out.data(), out.size()) == out.size());
    return out;
}

template <typename T>
void Append(std::vector<uint8_t>& out, const T& value) {
    const auto* b = reinterpret_cast<const uint8_t*>(&value);
    out.insert(out.end(), b, b + sizeof(T));
}

void TestSizes() {
    CHECK(sizeof(WorldHeader) == 24);
    CHECK(sizeof(ActorRec) == 32);
    CHECK(sizeof(ObjectRec) == 24);
    CHECK(sizeof(ObjectMatrixRec) == 52);
    CHECK(sizeof(DestructHead) == 8 && sizeof(DestructPart) == 8);
    CHECK(sizeof(PickupRec) == 4);
    CHECK(sizeof(DefRec) == 40);
    CHECK(sizeof(TombRec) == 4);
    CHECK(sizeof(LiveSetRec) == 132);
    CHECK(kPartRecordBytes == 1164);
    CHECK(kPacketHeader + sizeof(WorldHeader) + kPartRecordBytes == kDatagram);
}

void TestRoundTrip() {
    std::vector<uint8_t> records;
    Append(records, MakeActor(5, 1.0f));
    ObjectRec object{};
    object.type = kObject;
    object.netid = 9;
    object.pos[1] = 2.0f;
    object.quat[3] = 32767;
    Append(records, object);
    ObjectMatrixRec matrix{};
    matrix.type = kObjectMatrix;
    matrix.netid = 10;
    matrix.rows[0] = -1.0f;
    Append(records, matrix);
    DestructHead head{};
    head.type = kDestruct;
    head.netid = 11;
    head.kind = 4;
    head.part_count = 2;
    Append(records, head);
    DestructPart part{};
    part.life = 3.5f;
    part.stage = 2;
    Append(records, part);
    part.life = 0.0f;
    part.taken = 1;
    Append(records, part);
    PickupRec pickup{kPickup, 1, 12};
    Append(records, pickup);
    DefRec def{};
    def.type = kDef;
    def.kind = kDefObject;
    def.netid = 13;
    def.host_address = 0x81234560;
    def.key_a = 0x669C4800;
    def.key_b = 0x90CD810C;
    def.class_or_gen = 0x0028EA60;
    def.obj_type = 3;
    def.pos[2] = 61.71f;
    Append(records, def);
    TombRec tomb{kTomb, kTombRecycled, 14};
    Append(records, tomb);
    LiveSetRec live{};
    live.type = kLiveSet;
    pure::LiveSetSet(&live, 5);
    pure::LiveSetSet(&live, 1023);
    Append(records, live);

    const auto bytes = Part(MakeHeader(), records);
    DecodedPart decoded;
    CHECK(DecodeWorldPart(bytes.data(), bytes.size(), &decoded));
    CHECK(decoded.records == 8);
    CHECK(decoded.header.snap_seq == 7 && decoded.header.host_time_ms == 30000);
    CHECK(decoded.actors.size() == 1 && decoded.actors[0].netid == 5 && decoded.actors[0].state == 4);
    CHECK(std::fabs(pure::Health(decoded.actors[0].health) - 42.5f) < 0.2f);
    CHECK(decoded.objects.size() == 1 && decoded.objects[0].netid == 9);
    CHECK(decoded.matrices.size() == 1 && decoded.matrices[0].rows[0] == -1.0f);
    CHECK(decoded.destructs.size() == 1 && decoded.destructs[0].parts.size() == 2);
    CHECK(decoded.destructs[0].parts[1].taken == 1);
    CHECK(decoded.pickups.size() == 1 && decoded.pickups[0].flags == 1);
    CHECK(decoded.defs.size() == 1 && decoded.defs[0].key_b == 0x90CD810C);
    CHECK(decoded.tombs.size() == 1 && decoded.tombs[0].reason == kTombRecycled);
    CHECK(decoded.livesets.size() == 1);
    CHECK(pure::LiveSetHas(decoded.livesets[0], 5) && pure::LiveSetHas(decoded.livesets[0], 1023));
    CHECK(!pure::LiveSetHas(decoded.livesets[0], 6));
}

void TestRefusals() {
    DecodedPart decoded;
    std::vector<uint8_t> records;
    Append(records, MakeActor(5, 1.0f));
    // A header that is not valid.
    WorldHeader h = MakeHeader();
    h.part_index = 1;
    h.part_count = 1;
    std::vector<uint8_t> bytes(sizeof(WorldHeader) + records.size());
    std::memcpy(bytes.data(), &h, sizeof h);
    std::memcpy(bytes.data() + sizeof h, records.data(), records.size());
    CHECK(!DecodeWorldPart(bytes.data(), bytes.size(), &decoded));
    h = MakeHeader();
    h.part_count = kMaxParts + 1;
    std::memcpy(bytes.data(), &h, sizeof h);
    CHECK(!DecodeWorldPart(bytes.data(), bytes.size(), &decoded));
    h = MakeHeader();
    h.version = kWireVersion + 1;
    std::memcpy(bytes.data(), &h, sizeof h);
    CHECK(!DecodeWorldPart(bytes.data(), bytes.size(), &decoded));
    // A short record.
    auto good = Part(MakeHeader(), records);
    CHECK(DecodeWorldPart(good.data(), good.size(), &decoded));
    CHECK(!DecodeWorldPart(good.data(), good.size() - 1, &decoded));
    // An unknown type.
    auto unknown = good;
    unknown[sizeof(WorldHeader)] = 99;
    CHECK(!DecodeWorldPart(unknown.data(), unknown.size(), &decoded));
    // A NaN and an infinity.
    ActorRec bad = MakeActor(5, std::numeric_limits<float>::quiet_NaN());
    std::vector<uint8_t> nan;
    Append(nan, bad);
    auto nan_part = Part(MakeHeader(), nan);
    CHECK(!DecodeWorldPart(nan_part.data(), nan_part.size(), &decoded));
    bad = MakeActor(5, std::numeric_limits<float>::infinity());
    nan.clear();
    Append(nan, bad);
    nan_part = Part(MakeHeader(), nan);
    CHECK(!DecodeWorldPart(nan_part.data(), nan_part.size(), &decoded));
    // A NetId of zero.
    bad = MakeActor(0, 1.0f);
    nan.clear();
    Append(nan, bad);
    nan_part = Part(MakeHeader(), nan);
    CHECK(!DecodeWorldPart(nan_part.data(), nan_part.size(), &decoded));
    // One bad record refuses the whole part.
    std::vector<uint8_t> mixed;
    Append(mixed, MakeActor(5, 1.0f));
    Append(mixed, MakeActor(6, std::numeric_limits<float>::quiet_NaN()));
    auto mixed_part = Part(MakeHeader(), mixed);
    CHECK(!DecodeWorldPart(mixed_part.data(), mixed_part.size(), &decoded));
    // Too many records for a part.
    std::vector<uint8_t> big(kPartRecordBytes + 1);
    CHECK(EncodeWorldPart(MakeHeader(), big.data(), big.size(), big.data(), big.size()) == 0);
}

void TestPacker() {
    PartPacker packer;
    DefRec def{};
    def.type = kDef;
    uint32_t added = 0;
    for (uint16_t i = 1; i <= 200; ++i) {
        def.netid = i;
        if (!packer.Add(&def, sizeof def)) break;
        ++added;
    }
    // 29 definitions fit in a part (29 x 40 = 1160), four parts at most.
    CHECK(added == 29 * kMaxParts);
    CHECK(packer.PartCount() == kMaxParts);
    for (size_t i = 0; i < packer.PartCount(); ++i) {
        CHECK(packer.Part(i).size() <= kPartRecordBytes);
        CHECK(packer.Part(i).size() % sizeof(DefRec) == 0);  // never split
    }
    WorldHeader h = MakeHeader();
    const auto parts = packer.Encode(h);
    CHECK(parts.size() == kMaxParts);
    std::set<uint16_t> seen;
    for (size_t i = 0; i < parts.size(); ++i) {
        CHECK(parts[i].size() <= sizeof(WorldHeader) + kPartRecordBytes);
        DecodedPart decoded;
        CHECK(DecodeWorldPart(parts[i].data(), parts[i].size(), &decoded));  // each part alone
        CHECK(decoded.header.part_index == i && decoded.header.part_count == kMaxParts);
        for (const auto& d : decoded.defs) seen.insert(d.netid);
    }
    CHECK(seen.size() == added);

    // The LiveSet flag is on the part that has it.
    PartPacker live;
    LiveSetRec set{};
    set.type = kLiveSet;
    for (int i = 0; i < 9; ++i) CHECK(live.Add(&set, sizeof set));
    CHECK(live.PartCount() == 2);
    const auto live_parts = live.Encode(h);
    WorldHeader first, second;
    std::memcpy(&first, live_parts[0].data(), sizeof first);
    std::memcpy(&second, live_parts[1].data(), sizeof second);
    CHECK((first.flags & kWorldHasLiveSet) && (second.flags & kWorldHasLiveSet));

    // The writer: optional records only in the normal budget.
    pure::PartWriter writer;
    ActorRec actor = MakeActor(1, 0.0f);
    for (int i = 0; i < 64; ++i) CHECK(writer.AddAlways(&actor, sizeof actor));  // 2048 B: two parts
    uint32_t optional = 0;
    while (writer.AddOptional(&def, sizeof def)) ++optional;
    CHECK(writer.PartCount() == pure::kNormalParts);
    CHECK(optional == (2 * kPartRecordBytes - 64 * sizeof(ActorRec)) / sizeof(DefRec) ||
          optional + 1 == (2 * kPartRecordBytes - 64 * sizeof(ActorRec)) / sizeof(DefRec));
    CHECK(writer.AddAlways(&def, sizeof def));  // the always records may open a third
}

void TestQuantisation() {
    for (float v : {0.0f, 1.0f, -3.7f, 100.0f, -127.9f}) CHECK(std::fabs(pure::Velocity(pure::QuantVelocity(v)) - v) <= 1.0f / 512.0f + 1e-6f);
    CHECK(pure::QuantVelocity(1e9f) == 32767 && pure::QuantVelocity(-1e9f) == -32767);
    CHECK(pure::QuantVelocity(std::numeric_limits<float>::quiet_NaN()) == 0);
    for (float yaw : {0.0f, 1.0f, -1.0f, 3.1f, -3.1f, 6.0f}) {
        float back = pure::Yaw(pure::QuantYaw(yaw));
        float d = back - yaw;
        while (d > pure::kPi) d -= pure::kTwoPi;
        while (d < -pure::kPi) d += pure::kTwoPi;
        CHECK(std::fabs(d) < 2e-4f);
    }
    CHECK(std::fabs(pure::Pitch(pure::QuantPitch(-0.7f)) + 0.7f) < 2e-4f);
    CHECK(pure::QuantHealth(-5.0f) == 0 && pure::QuantHealth(1e9f) == 65535);
    CHECK(std::fabs(pure::Health(pure::QuantHealth(99.9f)) - 99.9f) <= 1.0f / 16.0f);
    // The fire of a soldier: the count wraps at 16, the aim keeps a tenth.
    CHECK(pure::FireShots(pure::PackFire(17, 0.0f)) == 1);
    CHECK(std::fabs(pure::FireAim(pure::PackFire(3, -155.64f)) + 155.6f) < 0.051f);
    CHECK(std::fabs(pure::FireAim(pure::PackFire(3, 162.3f)) - 162.3f) < 0.051f);
    CHECK(pure::FireAim(pure::PackFire(0, 1e9f)) == 204.7f && pure::FireShots(pure::PackFire(0, 1e9f)) == 0);
    CHECK(pure::NewShots(14, 2) == 4 && pure::NewShots(5, 5) == 0);
}

void Rotation(float yaw, float pitch, float rows[9]) {
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    // R = Ry(yaw) * Rx(pitch), rows as the images of the axes.
    const float r[9] = {cy, 0, -sy, sy * sp, cp, cy * sp, sy * cp, -sp, cy * cp};
    std::memcpy(rows, r, sizeof r);
}

void TestQuaternion() {
    for (float yaw : {0.0f, 0.5f, 2.0f, -2.9f, 3.14f})
        for (float pitch : {0.0f, 0.3f, -1.2f, 1.5f}) {
            float rows[9], back[9];
            Rotation(yaw, pitch, rows);
            int16_t q[4];
            CHECK(pure::RowsToQuat(rows, q));
            pure::QuatToRows(q, back);
            for (int i = 0; i < 9; ++i) CHECK(std::fabs(back[i] - rows[i]) < 1e-3f);
        }
    float mirror[9];
    Rotation(0.4f, 0.2f, mirror);
    for (int i = 0; i < 3; ++i) mirror[i] = -mirror[i];  // det < 0
    int16_t q[4];
    CHECK(!pure::RowsToQuat(mirror, q));
    float scaled[9];
    Rotation(0.4f, 0.2f, scaled);
    for (float& v : scaled) v *= 1.01f;
    CHECK(!pure::RowsToQuat(scaled, q));
}

void TestAllocator() {
    pure::NetIdAllocator ids;
    const uint16_t a = ids.Allocate(0);
    CHECK(a && pure::NetIdIndex(a) == 1 && pure::NetIdGeneration(a) == 0);
    const uint16_t b = ids.Allocate(0);
    CHECK(pure::NetIdIndex(b) == 2);
    CHECK(ids.Retire(a, 1000));
    CHECK(!ids.Retire(a, 1000));  // already retired
    CHECK(!ids.InUse(a));
    // Every other index first; the retired one only after its quarantine.
    for (uint16_t i = 3; i <= pure::kNetIdMaxIndex; ++i) CHECK(ids.Allocate(1000 + i));
    CHECK(ids.Allocate(5999) == 0);  // index 1 is in quarantine
    const uint16_t again = ids.Allocate(6000);
    CHECK(pure::NetIdIndex(again) == 1 && pure::NetIdGeneration(again) == 1);
    CHECK(again != a && ids.InUse(again) && !ids.InUse(a));
    // FIFO: two retired, they come back in their order.
    pure::NetIdAllocator fifo;
    std::vector<uint16_t> all;
    for (uint16_t i = 1; i <= pure::kNetIdMaxIndex; ++i) all.push_back(fifo.Allocate(0));
    CHECK(fifo.Retire(all[9], 0));
    CHECK(fifo.Retire(all[4], 10));
    CHECK(pure::NetIdIndex(fifo.Allocate(pure::kQuarantineMs + 10)) == 10);
    CHECK(pure::NetIdIndex(fifo.Allocate(pure::kQuarantineMs + 10)) == 5);
    // The generation wraps in 6 bits.
    pure::NetIdAllocator wrap;
    uint16_t id = wrap.Allocate(0);
    uint32_t now = 0;
    for (int i = 0; i < 64; ++i) {
        CHECK(wrap.Retire(id, now));
        now += pure::kQuarantineMs;
        for (uint16_t k = 2; k <= pure::kNetIdMaxIndex && i == 0; ++k) wrap.Allocate(now);  // keep the others busy
        id = wrap.Allocate(now);
        CHECK(pure::NetIdIndex(id) == 1);
    }
    CHECK(pure::NetIdGeneration(id) == 0);
}

void TestBindings() {
    pure::BindingTable table;
    table.Bind(5, 0x1000, 1);
    table.Bind(6, 0x2000, 2);
    CHECK(table.Local(5) == 0x1000 && table.NetIdOf(0x2000) == 6);
    table.Bind(7, 0x1000);  // the local object moves to the new NetId
    CHECK(table.Local(5) == 0 && table.NetIdOf(0x1000) == 7 && table.Size() == 2);
    table.Bind(6, 0x3000);  // the NetId moves to the new object
    CHECK(table.NetIdOf(0x2000) == 0 && table.Local(6) == 0x3000);
    table.UnbindLocal(0x3000);
    CHECK(table.Local(6) == 0 && table.Size() == 1);
}

void TestScheduler() {
    // Three times more due than the budget: nothing starves.
    pure::PriorityScheduler scheduler;
    const uint32_t period = 1000;
    for (uint32_t k = 1; k <= 30; ++k) scheduler.Upsert(k, k <= 3 ? 8.0f : 1.0f, period, k <= 3 ? 4.0f : 1.0f);
    std::vector<uint32_t> last_sent(31, 0);
    uint32_t worst = 0;
    for (uint32_t now = 0; now < 20000; now += 50) {
        auto order = scheduler.Order(now);
        // A budget of 1 a snapshot (20 a period for 30 items, ~1.5x over)...
        // and a busier world: the heavy ones are always dirty.
        for (uint32_t k = 1; k <= 3; ++k) scheduler.MarkDirty(k);
        size_t taken = 0;
        for (uint32_t key : order) {
            if (taken == 1) break;
            scheduler.MarkSent(key, now);
            if (key > 3 && last_sent[key]) worst = std::max(worst, now - last_sent[key]);
            last_sent[key] = now;
            ++taken;
        }
    }
    for (uint32_t k = 4; k <= 30; ++k) CHECK(last_sent[k] > 0);  // every one went
    CHECK(worst <= 3 * period);
    CHECK(scheduler.WorstAge(20000) < 4.0f);
    // An item over twice its period goes first, whatever its score.
    pure::PriorityScheduler order;
    order.Upsert(1, 100.0f, 1000, 4.0f);
    order.Upsert(2, 1.0f, 1000, 1.0f);
    order.MarkSent(1, 2900);
    order.MarkSent(2, 0);
    order.MarkDirty(1);
    const auto first = order.Order(3000);
    CHECK(!first.empty() && first[0] == 2);
}

pure::Sample S(uint32_t snap, uint32_t ms, float x, float vx = 0.0f, float yaw = 0.0f, bool teleport = false) {
    pure::Sample s;
    s.snap = snap;
    s.host_ms = ms;
    s.pos[0] = x;
    s.vel[0] = vx;
    s.yaw = yaw;
    s.teleport = teleport;
    return s;
}

void TestInterpolation() {
    pure::SampleRing ring;
    ring.Push(S(2, 1050, 1.0f, 20.0f, 3.0f));
    ring.Push(S(1, 1000, 0.0f, 20.0f, -3.0f));  // out of order: sorted by time
    CHECK(ring.Count() == 2 && ring.At(0).host_ms == 1000);
    auto r = pure::Interpolate(ring, 1025.0);
    CHECK(r.ok && std::fabs(r.pos[0] - 0.5f) < 1e-4f && r.extrapolated_ms == 0.0f);
    // The yaw takes the short arc through pi.
    CHECK(std::fabs(std::fabs(r.yaw) - pure::kPi) < 0.01f);
    // Extrapolation with the velocity, up to the cap, then held.
    r = pure::Interpolate(ring, 1150.0);
    CHECK(std::fabs(r.pos[0] - 3.0f) < 1e-3f && !r.held);
    r = pure::Interpolate(ring, 1500.0);
    CHECK(std::fabs(r.pos[0] - (1.0f + 20.0f * 0.150f)) < 1e-3f && r.held);
    r = pure::Interpolate(ring, 1500.0, pure::kObjectLimits);
    CHECK(std::fabs(r.pos[0] - (1.0f + 20.0f * 0.100f)) < 1e-3f);
    // Before the oldest: the oldest.
    r = pure::Interpolate(ring, 900.0);
    CHECK(r.pos[0] == 0.0f);
    // A teleport between two samples is a step, not a slide.
    pure::SampleRing jump;
    jump.Push(S(1, 0, 0.0f));
    jump.Push(S(2, 50, 10.0f));
    r = pure::Interpolate(jump, 25.0);
    CHECK(r.stepped && r.pos[0] == 0.0f);
    pure::SampleRing flagged;
    flagged.Push(S(1, 0, 0.0f));
    flagged.Push(S(2, 50, 1.0f, 0.0f, 0.0f, true));
    CHECK(pure::Interpolate(flagged, 25.0).stepped);
    // A full ring drops the oldest; an older sample than all is dropped.
    pure::SampleRing full;
    for (uint32_t i = 0; i < 10; ++i) full.Push(S(i + 1, 100 * i, float(i)));
    CHECK(full.Count() == pure::SampleRing::kSize && full.At(0).host_ms == 200);
    full.Push(S(50, 100, 99.0f));
    CHECK(full.At(0).host_ms == 200);
    // The same host time again: the newer snap wins.
    full.Push(S(60, 900, 42.0f));
    CHECK(full.Newest().pos[0] == 42.0f);
    full.Push(S(55, 900, 7.0f));
    CHECK(full.Newest().pos[0] == 42.0f);
}

void TestClock() {
    pure::HostClock clock;
    clock.Sample(10000, 1000);  // offset 9000
    CHECK(clock.Valid() && clock.Offset() == 9000.0);
    clock.Sample(10100, 1080);  // came faster: 9020, taken at once
    CHECK(clock.Offset() == 9020.0);
    clock.Sample(10150, 1200);  // 8950, slower: the faster one holds while in the window
    CHECK(clock.Offset() == 9020.0);
    clock.Sample(10601, 1701);  // 8900: the window moved past the 9020 and the 8950
    CHECK(clock.Offset() == 8900.0);
    // A host clock slower than the guest's (the drift): the offset follows.
    double previous = clock.Offset();
    for (uint32_t i = 1; i <= 40; ++i) clock.Sample(10601 + i * 45, 1701 + i * 50);
    CHECK(clock.Offset() < previous - 120.0 && clock.Offset() > previous - 210.0);
    // A host that restarted its clock: three samples far below take it.
    for (int i = 0; i < 3; ++i) clock.Sample(100 + i, 5000 + i);
    CHECK(std::fabs(clock.Offset() - (100.0 - 5000.0)) < 3.0);

    pure::RenderClock render;
    double now = render.Advance(0.033, 1000, 9000.0);
    CHECK(now == 1000 + 9000 - pure::RenderClock::kDelayMs);
    // A steady stream: the render clock follows dt exactly.
    now = render.Advance(0.033, 1033, 9000.0);
    CHECK(std::fabs(now - (1033 + 9000 - 100)) < 1e-6);
    // A small error is closed by 10% of it, at most 10% of dt.
    now = render.Advance(0.033, 1066, 9050.0);
    CHECK(std::fabs(now - (1066 + 9000 - 100 + 3.3)) < 1e-6);
    // A big one snaps.
    now = render.Advance(0.033, 1099, 10000.0);
    CHECK(now == 1099 + 10000 - 100 && render.Snaps() == 1);
}

void TestLiveSet() {
    LiveSetRec a{};
    a.type = kLiveSet;
    pure::LiveSetSet(&a, pure::MakeNetId(3, 5));  // the generation does not matter in the set
    pure::LiveSetSet(&a, 4);
    CHECK(pure::LiveSetHas(a, 3) && pure::LiveSetHas(a, pure::MakeNetId(4, 1)));
    pure::AbsenceTracker absence;
    const std::vector<uint16_t> known = {3, 4, 9};
    CHECK(absence.Observe(a, 20, known).empty());  // 9 missing once
    CHECK(absence.Misses(9) == 1);
    CHECK(absence.Observe(a, 20, known).empty());  // the same snap again: ignored
    CHECK(absence.Observe(a, 19, known).empty());  // an older one: ignored
    LiveSetRec b = a;
    pure::LiveSetSet(&b, 9);
    CHECK(absence.Observe(b, 40, known).empty());  // back: the count starts over
    CHECK(absence.Misses(9) == 0);
    CHECK(absence.Observe(a, 60, known).empty());
    const auto gone = absence.Observe(a, 80, known);
    CHECK(gone.size() == 1 && gone[0] == 9);
}

void TestDeathAndDestruct() {
    pure::DeathWatch watch;
    watch.Observe(true, 10, 1000);
    CHECK(!pure::ShouldReconcileDeath(watch, 2000, 0, false));  // one snapshot only
    watch.Observe(true, 10, 1050);                             // the same snapshot again
    CHECK(watch.dead_snaps == 1);
    watch.Observe(true, 11, 1100);
    CHECK(!pure::ShouldReconcileDeath(watch, 1200, 0, false));  // 200 ms since the first
    CHECK(pure::ShouldReconcileDeath(watch, 1250, 0, false));
    CHECK(!pure::ShouldReconcileDeath(watch, 1250, 2, false));  // the guest's is not alive
    CHECK(!pure::ShouldReconcileDeath(watch, 1250, 0, true));   // a damage is still coming
    watch.Observe(false, 12, 1300);                            // alive again
    CHECK(!pure::ShouldReconcileDeath(watch, 5000, 0, false));

    using pure::DestructAction;
    CHECK(pure::DestructDecision(0.0f, 2, 10.0f, 0, 600, 0) == DestructAction::kReplay);
    CHECK(pure::DestructDecision(0.0f, 2, 10.0f, 0, 100, 0) == DestructAction::kNone);
    CHECK(pure::DestructDecision(0.0f, 2, 10.0f, 0, 600, 4) == DestructAction::kStuck);
    CHECK(pure::DestructDecision(5.0f, 1, 5.0f, 1, 600, 0) == DestructAction::kNone);
    CHECK(pure::DestructDecision(5.0f, 1, 0.0f, 2, 600, 0) == DestructAction::kAlreadyReconciled);
}

void TestDestructStages() {
    using pure::DestructAction;
    // -1 is the last stage broken: the most broken of all.
    CHECK(pure::DestructBehind(0.0f, -1, 3.0f, 2));
    CHECK(!pure::DestructBehind(3.0f, 2, 0.0f, -1));
    // A later stage that begins with more life is not behind.
    CHECK(!pure::DestructBehind(1.0f, 1, 9.0f, 2));
    CHECK(pure::DestructBehind(1.0f, 2, 9.0f, 1));
    CHECK(pure::DestructDecision(0.0f, -1, 3.0f, 2, 600, 0) == DestructAction::kReplay);
    CHECK(pure::DestructDecision(3.0f, 2, 0.0f, -1, 600, 0) == DestructAction::kAlreadyReconciled);
    // The damage that takes the guest's life to the host's.
    CHECK(std::fabs(pure::DestructDamage(10.0f, 4.0f) - 6.0f) < 1e-6f);
    CHECK(pure::DestructDamage(10.0f, 0.0f) > 10.0f);
    // The hash moves with the life and the stage, not with the pending flag.
    DestructHead head{kDestruct, 0, 9, 4, 2, 0};
    std::vector<DestructPart> parts = {{5.0f, 0, 0, 0}, {2.0f, 1, 0, 0}};
    const uint32_t h = pure::DestructHash(head, parts);
    parts[1].taken = 1;
    CHECK(pure::DestructHash(head, parts) == h);
    parts[1].stage = 2;
    CHECK(pure::DestructHash(head, parts) != h);
}

void TestObjectMotion() {
    pure::ObjectMotionWatch w;
    float m[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 5, 0, 5};
    CHECK(!w.Dirty());  // nothing seen yet
    w.Frame(m);
    CHECK(w.Dirty());  // never sent
    w.Sent(m);
    CHECK(!w.Dirty());
    // Still from the start: no rest sends, only the refresh.
    for (int i = 0; i < 20; ++i) w.Frame(m);
    CHECK(w.AtRest() && !w.Dirty());
    // It moves: dirty every snapshot while it moves.
    int dirty = 0;
    for (int i = 0; i < 10; ++i) {
        m[9] += 0.05f;
        w.Frame(m);
        CHECK(!w.AtRest());
        if (w.Dirty()) {
            ++dirty;
            w.Sent(m);
        }
    }
    CHECK(dirty == 10);
    // It stops: after kRestFrames still frames, three sends with the rest
    // bit, then nothing.
    for (uint32_t i = 0; i < pure::ObjectMotionWatch::kRestFrames - 1; ++i) {
        w.Frame(m);
        CHECK(!w.AtRest());
        CHECK(!w.Dirty());  // the last pose went already
    }
    w.Frame(m);
    CHECK(w.AtRest());
    int rest = 0;
    for (int i = 0; i < 10; ++i) {
        w.Frame(m);
        if (w.Dirty()) {
            ++rest;
            w.Sent(m);
        }
    }
    CHECK(rest == int(pure::ObjectMotionWatch::kRestSends));
    // A tiny drift under the still step adds up: it goes once past kMoved.
    for (int i = 0; i < 6; ++i) {
        m[11] += 0.0004f;
        w.Frame(m);
    }
    CHECK(w.AtRest() && w.Dirty());
}

void TestObjectInterpolation() {
    pure::ObjectRing ring;
    ObjectRec a{kObject, 0, 3, {0, 0, 0}, {0, 0, 0, 32767}};
    ObjectRec b = a;
    b.pos[0] = 1.0f;
    // A quarter turn about y: (0, sin 45, 0, cos 45).
    b.quat[1] = int16_t(std::lround(std::sin(0.785398f) * 32767.0f));
    b.quat[3] = int16_t(std::lround(std::cos(0.785398f) * 32767.0f));
    ring.Push(pure::SampleOf(a, 1, 1000));
    ring.Push(pure::SampleOf(b, 2, 1100));
    auto mid = pure::InterpolateObject(ring, 1050.0);
    CHECK(mid.ok && mid.moving && !mid.held);
    CHECK(std::fabs(mid.pos[0] - 0.5f) < 1e-4f);
    // Half of a quarter turn: the right row at 45 degrees.
    CHECK(std::fabs(mid.rows[0] - std::cos(0.785398f)) < 2e-3f);
    // Past the newest: extrapolated with the last speed up to the cap, then held.
    auto ahead = pure::InterpolateObject(ring, 1150.0);
    CHECK(ahead.moving && std::fabs(ahead.pos[0] - 1.5f) < 1e-3f);
    auto held = pure::InterpolateObject(ring, 1300.0);
    CHECK(held.held && !held.moving && std::fabs(held.pos[0] - 2.0f) < 1e-3f);
    // A sample at rest is not extrapolated.
    ObjectRec c = b;
    c.flags = kObjectRest;
    ring.Push(pure::SampleOf(c, 3, 1200));
    auto still = pure::InterpolateObject(ring, 1260.0);
    CHECK(!still.moving && std::fabs(still.pos[0] - 1.0f) < 1e-4f);
    // A teleport is not drawn between.
    pure::ObjectRing jump;
    ObjectRec far = a;
    far.pos[0] = 10.0f;
    jump.Push(pure::SampleOf(a, 1, 1000));
    jump.Push(pure::SampleOf(far, 2, 1100));
    auto stepped = pure::InterpolateObject(jump, 1050.0);
    CHECK(stepped.stepped && stepped.pos[0] == 0.0f);
    // A matrix that is not a rotation steps from one to the other.
    pure::ObjectRing mirror;
    ObjectMatrixRec x{kObjectMatrix, 0, 4, {-1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}};
    ObjectMatrixRec y = x;
    y.rows[9] = 1.0f;
    mirror.Push(pure::SampleOf(x, 1, 1000));
    mirror.Push(pure::SampleOf(y, 2, 1100));
    auto mm = pure::InterpolateObject(mirror, 1080.0);
    CHECK(mm.rows[0] == -1.0f && std::fabs(mm.pos[0] - 0.8f) < 1e-4f);
    // The write: while it moves, or when it differs from the last written.
    float target[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    float last[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    CHECK(!pure::ShouldWriteObject(target, last, false));
    CHECK(pure::ShouldWriteObject(target, last, true));
    last[10] = 0.001f;
    CHECK(pure::ShouldWriteObject(target, last, false));
    last[10] = 0.00005f;
    CHECK(!pure::ShouldWriteObject(target, last, false));
}

void TestDrops() {
    // Both sides number a soldier's links by dropper and routine.
    pure::DropOrdinals host, guest;
    CHECK(host.Next(7, 1) == 0 && host.Next(7, 1) == 1 && host.Next(7, 2) == 0 && host.Next(8, 1) == 0);
    CHECK(guest.Next(7, 2) == 0 && guest.Next(7, 1) == 0 && guest.Next(7, 1) == 1);
    pure::DropBook book;
    book.Note({7, 1, 0}, 0x1000, 0);
    book.Note({7, 1, 1}, 0x2000, 0);
    CHECK(book.Match({7, 1, 0}) == 0x1000);
    CHECK(book.Match({7, 1, 1}) == 0x2000);
    CHECK(book.Match({7, 2, 0}) == 0);
    CHECK(book.Match({8, 1, 0}) == 0);
    // Two of the same number: never a guess.
    book.Note({9, 1, 0}, 0x3000, 0);
    book.Note({9, 1, 0}, 0x4000, 0);
    CHECK(book.Match({9, 1, 0}) == 0);
    // A local object noted again takes its new number.
    book.Note({7, 2, 5}, 0x1000, 0);
    CHECK(book.Match({7, 1, 0}) == 0 && book.Match({7, 2, 5}) == 0x1000);
    book.Forget(0x1000);
    CHECK(book.Match({7, 2, 5}) == 0);
    book.Prune(pure::DropBook::kKeepMs + 1);
    CHECK(book.Size() == 0);
    // A drop noted after the caller's time is not old (no wrap of the age).
    book.Note({1, 1, 0}, 0x5000, 1000);
    CHECK(book.TakeExpired(900, 4000).empty() && book.Size() == 1);
    CHECK(book.TakeExpired(5000, 4000).size() == 1 && book.Size() == 0);
}

void TestPickupAsks() {
    using A = pure::PickupAsks;
    A asks;
    CHECK(asks.CanAsk(0x100, 0));
    asks.Asked(0x100, 0);
    // One in flight: no second request until the answer or the timeout.
    CHECK(!asks.CanAsk(0x100, 100) && asks.InFlight(0x100, 100));
    CHECK(asks.BlocksTaken(0x100, 100));
    CHECK(asks.CanAsk(0x200, 100));  // another item is its own
    CHECK(asks.CanAsk(0x100, A::kTimeoutMs));
    // The taken bit waits longer than the request does.
    CHECK(asks.BlocksTaken(0x100, A::kTimeoutMs + 1) && !asks.BlocksTaken(0x100, A::kBlockMs));
    // A refusal: a second of wait, then it may ask again; the taken bit applies.
    asks.Asked(0x100, 5000);
    asks.Refused(0x100, 5100);
    CHECK(!asks.InFlight(0x100, 5100) && !asks.BlocksTaken(0x100, 5100));
    CHECK(!asks.CanAsk(0x100, 5100 + A::kCooldownMs - 1));
    CHECK(asks.CanAsk(0x100, 5100 + A::kCooldownMs));
    // A grant: the request is done.
    asks.Asked(0x300, 0);
    asks.Granted(0x300);
    CHECK(asks.CanAsk(0x300, 1) && !asks.BlocksTaken(0x300, 1));
    asks.Asked(0x400, 0);
    asks.Prune(A::kBlockMs);
    CHECK(asks.CanAsk(0x400, A::kBlockMs) && asks.Size() == 0);  // the old ones go
}

void TestLatestWins() {
    pure::LatestWins latest;
    CHECK(latest.Accept(5, kActor, 10));
    CHECK(!latest.Accept(5, kActor, 9));   // reordered: older
    CHECK(!latest.Accept(5, kActor, 10));  // the same
    CHECK(latest.Accept(5, kDef, 9));      // another component has its own order
    CHECK(latest.Accept(6, kActor, 1));    // another entity too
    CHECK(latest.Accept(5, kActor, 11));
    // The sequence wraps.
    CHECK(latest.Accept(7, kActor, 0xFFFFFFF0u));
    CHECK(latest.Accept(7, kActor, 3));
    CHECK(!latest.Accept(7, kActor, 0xFFFFFFF5u));
    latest.Forget(5);
    CHECK(latest.Accept(5, kActor, 1));
}

}  // namespace

int main() {
    try {
        TestSizes();
        TestRoundTrip();
        TestRefusals();
        TestPacker();
        TestQuantisation();
        TestQuaternion();
        TestAllocator();
        TestBindings();
        TestScheduler();
        TestInterpolation();
        TestClock();
        TestLiveSet();
        TestDeathAndDestruct();
        TestDestructStages();
        TestObjectMotion();
        TestObjectInterpolation();
        TestDrops();
        TestPickupAsks();
        TestLatestWins();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "coop replication test FAILED: %s\n", e.what());
        return 1;
    }
    puts("coop replication test passed");
    return 0;
}
