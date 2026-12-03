#include "net/tdm/control_frame.h"
#include <cassert>
#include <iostream>
#include <vector>

using namespace net::tdm;

int main() {
    const auto hello = EncodeHello();
    const auto wire = EncodeControl(ControlKind::Hello, hello);
    assert(wire && wire->size == 24 && wire->bytes[6] == 16 && wire->bytes[7] == 0);
    for (size_t split = 0; split <= wire->size; ++split) {
        ControlReader reader;
        auto first = reader.Feed(wire->Bytes().first(split));
        assert(!first.rejected && first.consumed == split);
        if (split < wire->size) {
            assert(!first.frame);
            assert(reader.Incomplete() == (split != 0));
            first = reader.Feed(wire->Bytes().subspan(split));
        }
        assert(first.frame && first.frame->kind == ControlKind::Hello);
        assert(CheckHello(first.frame->Payload()) == HelloStatus::Compatible);
        assert(!reader.Incomplete());
    }
    ControlReader fragmented;
    for (size_t i = 0; i < wire->size; ++i) {
        const auto result = fragmented.Feed(wire->Bytes().subspan(i, 1));
        assert(!result.rejected && result.consumed == 1);
        assert(result.frame.has_value() == (i + 1 == wire->size));
    }
    std::vector<uint8_t> together;
    for (int i = 0; i < 1000; ++i) together.insert(together.end(), wire->Bytes().begin(), wire->Bytes().end());
    ControlReader reader;
    std::span<const uint8_t> input(together);
    unsigned frames = 0;
    while (!input.empty()) {
        const auto result = reader.Feed(input);
        assert(result.frame && result.consumed == wire->size && !result.rejected);
        input = input.subspan(result.consumed);
        ++frames;
    }
    assert(frames == 1000);
    for (size_t offset : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u}) {
        auto invalid = *wire;
        invalid.bytes[offset] ^= 0xff;
        ControlReader malformed;
        const auto result = malformed.Feed(invalid.Bytes());
        assert(result.rejected && !result.frame && result.consumed == kControlHeaderBytes);
        assert(malformed.Needed() == 0);
        const auto subsequent = malformed.Feed(wire->Bytes());
        assert(subsequent.rejected && !subsequent.frame && subsequent.consumed == 0);
    }
    assert(!EncodeControl(static_cast<ControlKind>(255), hello));
    assert(!EncodeControl(ControlKind::Assigned, hello));
    ServerRunId run; run.bytes[0] = 9;
    const auto ref = EncodeParticipant({run, 123, 7});
    const auto assigned = EncodeControl(ControlKind::Assigned, *ref);
    ControlReader assignment;
    const auto result = assignment.Feed(assigned->Bytes());
    assert(result.frame && DecodeParticipant(result.frame->Payload())->connection == 123);
    const std::array<uint8_t, 1> refused{1};
    const auto denied = EncodeControl(ControlKind::Refused, refused);
    assert(denied && denied->size == 9);
    ControlReader refusals;
    assert(refusals.Feed(denied->Bytes()).frame->kind == ControlKind::Refused);
    std::cout << "TDM control: fragmented/coalesced streams, exact bounds and terminal rejection passed\n";
}
