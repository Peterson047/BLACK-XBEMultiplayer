#pragma once

#include "net/tdm/handshake.h"

namespace net::tdm {

// Bounded framing for the authenticated byte stream, not for raw UDP.
// Flags/reserved are zero. All lengths are little-endian. Unknown frame kinds
// terminate parsing; there is no scanning for magic inside attacker input.
enum class ControlKind : uint8_t { Hello = 1, Assigned = 2, Refused = 3 };
inline constexpr size_t kControlHeaderBytes = 8;
inline constexpr size_t kControlPayloadBytes = 25;
using ControlBytes = std::array<uint8_t, kControlHeaderBytes + kControlPayloadBytes>;

inline size_t PayloadSize(ControlKind kind) {
    switch (kind) {
    case ControlKind::Hello: return kHelloBytes;
    case ControlKind::Assigned: return ParticipantBytes{}.size();
    case ControlKind::Refused: return 1;
    }
    return 0;
}

struct ControlFrame {
    ControlKind kind = ControlKind::Hello;
    std::array<uint8_t, kControlPayloadBytes> payload{};
    std::span<const uint8_t> Payload() const { return {payload.data(), PayloadSize(kind)}; }
};

struct EncodedControl {
    ControlBytes bytes{};
    size_t size = 0;
    std::span<const uint8_t> Bytes() const { return {bytes.data(), size}; }
};

inline std::optional<EncodedControl> EncodeControl(ControlKind kind, std::span<const uint8_t> payload) {
    const size_t size = PayloadSize(kind);
    if (!size || payload.size() != size) return {};
    EncodedControl result;
    result.bytes[0] = 'T'; result.bytes[1] = 'D'; result.bytes[2] = 'C'; result.bytes[3] = '1';
    result.bytes[4] = static_cast<uint8_t>(kind);
    result.bytes[6] = static_cast<uint8_t>(size);
    result.bytes[7] = static_cast<uint8_t>(size >> 8);
    std::copy(payload.begin(), payload.end(), result.bytes.begin() + kControlHeaderBytes);
    result.size = kControlHeaderBytes + size;
    return result;
}

struct ControlRead {
    size_t consumed = 0;
    bool rejected = false;
    std::optional<ControlFrame> frame;
};

class ControlReader {
public:
    // Stops after one frame. Caller retains any unconsumed bytes and supplies
    // them on the next call; this object never builds an unbounded frame queue.
    ControlRead Feed(std::span<const uint8_t> input) {
        ControlRead result;
        if (rejected_) { result.rejected = true; return result; }
        while (!input.empty()) {
            const size_t count = std::min(input.size(), Needed());
            std::copy_n(input.begin(), count, bytes_.begin() + have_);
            have_ += count;
            result.consumed += count;
            input = input.subspan(count);
            if (have_ < kControlHeaderBytes) break;
            if (!payload_size_) {
                const auto kind = static_cast<ControlKind>(bytes_[4]);
                const size_t length = size_t(bytes_[6]) | (size_t(bytes_[7]) << 8);
                payload_size_ = PayloadSize(kind);
                if (bytes_[0] != 'T' || bytes_[1] != 'D' || bytes_[2] != 'C' || bytes_[3] != '1' ||
                    bytes_[5] || !payload_size_ || length != payload_size_) {
                    rejected_ = result.rejected = true;
                    return result;
                }
            }
            if (have_ == kControlHeaderBytes + payload_size_) {
                ControlFrame frame;
                frame.kind = static_cast<ControlKind>(bytes_[4]);
                std::copy_n(bytes_.begin() + kControlHeaderBytes, payload_size_, frame.payload.begin());
                result.frame = frame;
                have_ = payload_size_ = 0;
                return result;
            }
        }
        return result;
    }

    size_t Needed() const {
        if (rejected_) return 0;
        return (have_ < kControlHeaderBytes ? kControlHeaderBytes : kControlHeaderBytes + payload_size_) - have_;
    }
    bool Incomplete() const { return have_ != 0; }

private:
    ControlBytes bytes_{};
    size_t have_ = 0, payload_size_ = 0;
    bool rejected_ = false;
};

} // namespace net::tdm
