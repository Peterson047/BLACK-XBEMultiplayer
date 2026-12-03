#pragma once

#include "net/tdm/participants.h"

#include <span>

namespace net::tdm {

// New control protocol, intentionally incompatible with the legacy BLAC/Ready
// packets. Explicit little-endian encoding; no native struct is sent on wire.
inline constexpr uint16_t kControlVersion = 1;
inline constexpr uint32_t kRequiredCapabilities = 1; // scoped ParticipantRef
inline constexpr size_t kHelloBytes = 16;
using HelloBytes = std::array<uint8_t, kHelloBytes>;

enum class HelloStatus { Compatible, Malformed, Incompatible };

inline HelloBytes EncodeHello() {
    return {'T', 'D', 'M', '1', uint8_t(kControlVersion), uint8_t(kControlVersion >> 8), 1, 0,
            uint8_t(kRequiredCapabilities), uint8_t(kRequiredCapabilities >> 8),
            uint8_t(kRequiredCapabilities >> 16), uint8_t(kRequiredCapabilities >> 24),
            uint8_t(kClientCapacity), 4, 0, 0};
}

inline HelloStatus CheckHello(std::span<const uint8_t> bytes) {
    if (bytes.size() != kHelloBytes) return HelloStatus::Malformed;
    if (bytes[0] != 'T' || bytes[1] != 'D' || bytes[2] != 'M' || bytes[3] != '1')
        return HelloStatus::Malformed;
    if (bytes[6] != 1 || bytes[7] || bytes[14] || bytes[15]) return HelloStatus::Malformed;
    const uint16_t version = uint16_t(bytes[4]) | (uint16_t(bytes[5]) << 8);
    const uint32_t capabilities = uint32_t(bytes[8]) | (uint32_t(bytes[9]) << 8) |
                                  (uint32_t(bytes[10]) << 16) | (uint32_t(bytes[11]) << 24);
    // Strict v1 negotiation. Unknown capabilities require a new negotiation
    // contract rather than silently accepting different packet semantics.
    if (version != kControlVersion || capabilities != kRequiredCapabilities ||
        bytes[12] != kClientCapacity || bytes[13] != 4) return HelloStatus::Incompatible;
    return HelloStatus::Compatible;
}

enum class JoinStatus { Accepted, Malformed, Incompatible, InvalidIdentity,
                        AlreadyConnected, Full, Exhausted };
struct JoinResult {
    JoinStatus status;
    std::optional<ParticipantRef> ref;
};

// Called only AFTER authentication. Principal comes from the verified control
// channel, not from hello or any client identity claim. Admission is serialized
// on the same authority thread that owns Participants.
inline JoinResult AdmitControlPeer(Participants& participants, const PrincipalId& verified_principal,
                                  std::span<const uint8_t> hello) {
    const auto status = CheckHello(hello);
    if (status == HelloStatus::Malformed) return {JoinStatus::Malformed, {}};
    if (status == HelloStatus::Incompatible) return {JoinStatus::Incompatible, {}};
    const auto admission = participants.AdmitVerified(verified_principal);
    switch (admission.status) {
    case AdmissionStatus::Accepted: return {JoinStatus::Accepted, admission.ref};
    case AdmissionStatus::InvalidIdentity: return {JoinStatus::InvalidIdentity, {}};
    case AdmissionStatus::AlreadyConnected: return {JoinStatus::AlreadyConnected, {}};
    case AdmissionStatus::Full: return {JoinStatus::Full, {}};
    case AdmissionStatus::Exhausted: return {JoinStatus::Exhausted, {}};
    }
    return {JoinStatus::InvalidIdentity, {}};
}

// Reply payload inside the authenticated channel. Framing/type belongs to the
// future control transport. Does not carry or grant Admin permission.
using ParticipantBytes = std::array<uint8_t, 25>;
inline std::optional<ParticipantBytes> EncodeParticipant(const ParticipantRef& ref) {
    if (!ref.Valid()) return {};
    ParticipantBytes bytes{};
    std::copy(ref.run.bytes.begin(), ref.run.bytes.end(), bytes.begin());
    for (size_t i = 0; i < 8; ++i) bytes[16 + i] = uint8_t(ref.connection >> (i * 8));
    bytes[24] = ref.slot;
    return bytes;
}

inline std::optional<ParticipantRef> DecodeParticipant(std::span<const uint8_t> bytes) {
    if (bytes.size() != ParticipantBytes{}.size()) return {};
    ParticipantRef ref;
    std::copy_n(bytes.begin(), 16, ref.run.bytes.begin());
    for (size_t i = 0; i < 8; ++i) ref.connection |= uint64_t(bytes[16 + i]) << (i * 8);
    ref.slot = bytes[24];
    return ref.Valid() ? std::optional{ref} : std::nullopt;
}

} // namespace net::tdm
