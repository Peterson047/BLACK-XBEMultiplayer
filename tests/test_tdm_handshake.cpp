#include "net/tdm/handshake.h"

#include <cassert>
#include <iostream>

using namespace net::tdm;

int main() {
    ServerRunId run;
    run.bytes[0] = 7;
    PrincipalId principal;
    principal.bytes[0] = 9;
    Participants participants(run);
    const auto hello = EncodeHello();
    assert(CheckHello(hello) == HelloStatus::Compatible);
    for (size_t n = 0; n < hello.size(); ++n) {
        assert(AdmitControlPeer(participants, principal, std::span(hello).first(n)).status == JoinStatus::Malformed);
    }
    std::array<uint8_t, kHelloBytes + 1> oversized{};
    std::copy(hello.begin(), hello.end(), oversized.begin());
    assert(CheckHello(oversized) == HelloStatus::Malformed);
    for (size_t offset : {0u, 6u, 7u, 14u, 15u}) {
        auto bad = hello;
        bad[offset] ^= 0xff;
        assert(AdmitControlPeer(participants, principal, bad).status == JoinStatus::Malformed);
    }
    for (size_t offset : {4u, 5u, 8u, 9u, 10u, 11u, 12u, 13u}) {
        auto bad = hello;
        bad[offset] ^= 0xff;
        assert(AdmitControlPeer(participants, principal, bad).status == JoinStatus::Incompatible);
    }
    assert(participants.Size() == 0);
    auto admitted = AdmitControlPeer(participants, principal, hello);
    assert(admitted.status == JoinStatus::Accepted && admitted.ref);
    assert(admitted.ref->connection == 1); // rejected negotiations consumed no ID
    assert(AdmitControlPeer(participants, principal, hello).status == JoinStatus::AlreadyConnected);
    assert(participants.Size() == 1);
    ParticipantRef ref{run, 0x0807060504030201ULL, 7};
    auto bytes = EncodeParticipant(ref);
    assert(bytes && (*bytes)[16] == 1 && (*bytes)[23] == 8 && (*bytes)[24] == 7);
    assert(DecodeParticipant(*bytes) == ref);
    assert(!EncodeParticipant({}));
    for (size_t n = 0; n < bytes->size(); ++n) assert(!DecodeParticipant(std::span(*bytes).first(n)));
    auto bad = *bytes;
    bad[24] = 8;
    assert(!DecodeParticipant(bad));
    bad = *bytes;
    std::fill_n(bad.begin(), 16, 0);
    assert(!DecodeParticipant(bad));
    bad = *bytes;
    std::fill_n(bad.begin() + 16, 8, 0);
    assert(!DecodeParticipant(bad));
    std::cout << "TDM handshake: strict negotiation, admission isolation and reference wire encoding passed\n";
}
