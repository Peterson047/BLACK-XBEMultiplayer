#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace net::tdm {

inline constexpr size_t kClientCapacity = 8;
inline constexpr uint8_t kInvalidSlot = 255;

// Opaque identities supplied by the authenticated transport, never by a
// display name or an unverified packet. This module performs no cryptography.
struct PrincipalId {
    std::array<uint8_t, 32> bytes{};
    bool Valid() const {
        return std::any_of(bytes.begin(), bytes.end(), [](uint8_t b) { return b != 0; });
    }
    bool operator==(const PrincipalId&) const = default;
};

struct ServerRunId {
    std::array<uint8_t, 16> bytes{};
    bool Valid() const {
        return std::any_of(bytes.begin(), bytes.end(), [](uint8_t b) { return b != 0; });
    }
    bool operator==(const ServerRunId&) const = default;
};

struct ParticipantRef {
    ServerRunId run{};
    uint64_t connection = 0;
    uint8_t slot = kInvalidSlot;
    bool Valid() const {
        return run.Valid() && connection != 0 && slot < kClientCapacity;
    }
    bool operator==(const ParticipantRef&) const = default;
};

struct Participant {
    PrincipalId principal{};
    ParticipantRef ref{};
    bool operator==(const Participant&) const = default;
};

enum class AdmissionStatus { Accepted, InvalidIdentity, AlreadyConnected, Full, Exhausted };
struct Admission {
    AdmissionStatus status = AdmissionStatus::InvalidIdentity;
    std::optional<ParticipantRef> ref;
};

// Owned by the authority thread. Callers serialize access; returned values are
// copies. Construct once per server run with a fresh nonzero run identity.
// A map/match/life reset must NOT reconstruct this registry or reset its counter.
// Server identity has no participant entry and consumes no slot.
class Participants {
public:
    explicit Participants(ServerRunId run) : run_(run) {}
    Participants(const Participants&) = delete;
    Participants& operator=(const Participants&) = delete;
    Participants(Participants&&) = delete;
    Participants& operator=(Participants&&) = delete;

    Admission AdmitVerified(const PrincipalId& principal) {
        if (!run_.Valid() || !principal.Valid()) return {AdmissionStatus::InvalidIdentity, {}};
        for (const auto& entry : slots_) {
            if (entry && entry->principal == principal) return {AdmissionStatus::AlreadyConnected, {}};
        }
        const auto free = std::find(slots_.begin(), slots_.end(), std::nullopt);
        if (free == slots_.end()) return {AdmissionStatus::Full, {}};
        if (last_connection_ == std::numeric_limits<uint64_t>::max())
            return {AdmissionStatus::Exhausted, {}};
        const auto slot = static_cast<uint8_t>(free - slots_.begin());
        ParticipantRef ref{run_, ++last_connection_, slot};
        *free = Participant{principal, ref};
        return {AdmissionStatus::Accepted, ref};
    }

    std::optional<Participant> Resolve(const ParticipantRef& ref) const {
        if (!ref.Valid() || ref.run != run_) return {};
        const auto& entry = slots_[ref.slot];
        if (!entry || entry->ref != ref) return {};
        return entry;
    }

    bool Remove(const ParticipantRef& ref) {
        if (!Resolve(ref)) return false;
        slots_[ref.slot].reset();
        return true;
    }

    uint8_t PresentMask() const {
        uint8_t mask = 0;
        for (size_t i = 0; i < slots_.size(); ++i) {
            if (slots_[i]) mask |= static_cast<uint8_t>(1u << i);
        }
        return mask;
    }

    size_t Size() const {
        return static_cast<size_t>(std::count_if(slots_.begin(), slots_.end(),
                                               [](const auto& entry) { return entry.has_value(); }));
    }

    std::array<std::optional<Participant>, kClientCapacity> Snapshot() const { return slots_; }

private:
    const ServerRunId run_;
    uint64_t last_connection_ = 0;
    std::array<std::optional<Participant>, kClientCapacity> slots_{};
};

} // namespace net::tdm
