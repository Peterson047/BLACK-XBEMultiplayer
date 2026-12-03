#include "net/coop_replication_wire.h"

#include <cmath>
#include <cstring>

namespace net {
namespace coop {
namespace repl {
namespace {

bool Finite(const float* values, size_t count) {
    for (size_t i = 0; i < count; ++i)
        if (!std::isfinite(values[i])) return false;
    return true;
}

template <typename T>
T Read(const uint8_t* data) {
    T value;
    std::memcpy(&value, data, sizeof(T));
    return value;
}

}  // namespace

size_t RecordSize(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    size_t need = 0;
    switch (data[0]) {
    case kActor: need = sizeof(ActorRec); break;
    case kObject: need = sizeof(ObjectRec); break;
    case kObjectMatrix: need = sizeof(ObjectMatrixRec); break;
    case kDestruct: {
        if (size < sizeof(DestructHead)) return 0;
        const auto head = Read<DestructHead>(data);
        if (head.part_count > kMaxDestructParts) return 0;
        need = sizeof(DestructHead) + size_t(head.part_count) * sizeof(DestructPart);
        break;
    }
    case kPickup: need = sizeof(PickupRec); break;
    case kDef: need = sizeof(DefRec); break;
    case kTomb: need = sizeof(TombRec); break;
    case kLiveSet: need = sizeof(LiveSetRec); break;
    default: return 0;
    }
    return size < need ? 0 : need;
}

bool ValidWorldHeader(const WorldHeader& header) {
    if (header.version != kWireVersion) return false;
    if (header.part_count == 0 || header.part_count > kMaxParts) return false;
    if (header.part_index >= header.part_count) return false;
    return true;
}

bool DecodeWorldPart(const uint8_t* data, size_t size, DecodedPart* out) {
    if (!data || !out || size < sizeof(WorldHeader)) return false;
    if (size > sizeof(WorldHeader) + kPartRecordBytes) return false;
    *out = DecodedPart();
    std::memcpy(&out->header, data, sizeof(WorldHeader));
    if (!ValidWorldHeader(out->header)) return false;
    size_t at = sizeof(WorldHeader);
    while (at < size) {
        const uint8_t* record = data + at;
        const size_t length = RecordSize(record, size - at);
        if (!length) return false;
        switch (record[0]) {
        case kActor: {
            const auto r = Read<ActorRec>(record);
            if (!Finite(r.pos, 3) || !r.netid) return false;
            out->actors.push_back(r);
            break;
        }
        case kObject: {
            const auto r = Read<ObjectRec>(record);
            if (!Finite(r.pos, 3) || !r.netid) return false;
            out->objects.push_back(r);
            break;
        }
        case kObjectMatrix: {
            const auto r = Read<ObjectMatrixRec>(record);
            if (!Finite(r.rows, 12) || !r.netid) return false;
            out->matrices.push_back(r);
            break;
        }
        case kDestruct: {
            DecodedDestruct d;
            d.head = Read<DestructHead>(record);
            if (!d.head.netid) return false;
            for (uint32_t i = 0; i < d.head.part_count; ++i) {
                const auto part = Read<DestructPart>(record + sizeof(DestructHead) + i * sizeof(DestructPart));
                if (!std::isfinite(part.life)) return false;
                d.parts.push_back(part);
            }
            out->destructs.push_back(std::move(d));
            break;
        }
        case kPickup: {
            const auto r = Read<PickupRec>(record);
            if (!r.netid) return false;
            out->pickups.push_back(r);
            break;
        }
        case kDef: {
            const auto r = Read<DefRec>(record);
            if (!Finite(r.pos, 3) || !r.netid) return false;
            out->defs.push_back(r);
            break;
        }
        case kTomb: {
            const auto r = Read<TombRec>(record);
            if (!r.netid) return false;
            out->tombs.push_back(r);
            break;
        }
        case kLiveSet: {
            const auto r = Read<LiveSetRec>(record);
            if (r.bit_count > kLiveSetBits) return false;
            out->livesets.push_back(r);
            break;
        }
        default: return false;
        }
        ++out->records;
        at += length;
    }
    return true;
}

size_t EncodeWorldPart(const WorldHeader& header, const uint8_t* records, size_t records_size, uint8_t* out,
                       size_t capacity) {
    if (!ValidWorldHeader(header) || records_size > kPartRecordBytes) return 0;
    const size_t total = sizeof(WorldHeader) + records_size;
    if (!out || capacity < total) return 0;
    std::memcpy(out, &header, sizeof(WorldHeader));
    if (records_size) std::memcpy(out + sizeof(WorldHeader), records, records_size);
    return total;
}

bool PartPacker::Fits(size_t size, size_t parts) const {
    if (size == 0 || size > kPartRecordBytes) return false;
    if (!parts_.empty() && parts_.back().size() + size <= kPartRecordBytes) return parts_.size() <= parts;
    return parts_.size() < parts && parts_.size() < max_parts_;
}

bool PartPacker::Add(const void* record, size_t size) {
    if (!Fits(size, max_parts_)) return false;
    if (parts_.empty() || parts_.back().size() + size > kPartRecordBytes) {
        parts_.emplace_back();
        parts_.back().reserve(kPartRecordBytes);
        live_.push_back(false);
    }
    const auto* bytes = static_cast<const uint8_t*>(record);
    parts_.back().insert(parts_.back().end(), bytes, bytes + size);
    if (bytes[0] == kLiveSet) live_.back() = true;
    return true;
}

size_t PartPacker::Bytes() const {
    size_t total = 0;
    for (const auto& part : parts_) total += part.size();
    return total;
}

std::vector<std::vector<uint8_t>> PartPacker::Encode(WorldHeader header) const {
    std::vector<std::vector<uint8_t>> out;
    const size_t count = parts_.empty() ? 1 : parts_.size();
    header.version = kWireVersion;
    header.part_count = uint8_t(count);
    for (size_t i = 0; i < count; ++i) {
        header.part_index = uint8_t(i);
        header.flags = uint8_t((header.flags & ~kWorldHasLiveSet) |
                               (i < live_.size() && live_[i] ? kWorldHasLiveSet : 0));
        const uint8_t* records = parts_.empty() ? nullptr : parts_[i].data();
        const size_t size = parts_.empty() ? 0 : parts_[i].size();
        std::vector<uint8_t> bytes(sizeof(WorldHeader) + size);
        if (!EncodeWorldPart(header, records, size, bytes.data(), bytes.size())) return {};
        out.push_back(std::move(bytes));
    }
    return out;
}

}  // namespace repl
}  // namespace coop
}  // namespace net
