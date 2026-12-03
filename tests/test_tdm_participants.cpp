#include "net/tdm/participants.h"

#include <cassert>
#include <iostream>

using namespace net::tdm;

PrincipalId Principal(uint8_t id) {
    PrincipalId value;
    value.bytes[0] = id;
    return value;
}
ServerRunId Run(uint8_t id) {
    ServerRunId value;
    value.bytes[0] = id;
    return value;
}

int main() {
    Participants invalid({});
    assert(invalid.AdmitVerified(Principal(1)).status == AdmissionStatus::InvalidIdentity);
    Participants room(Run(1));
    assert(room.Size() == 0 && room.PresentMask() == 0);
    assert(room.AdmitVerified({}).status == AdmissionStatus::InvalidIdentity);
    std::array<ParticipantRef, kClientCapacity> original;
    for (uint8_t i = 0; i < kClientCapacity; ++i) {
        auto result = room.AdmitVerified(Principal(i + 1));
        assert(result.status == AdmissionStatus::Accepted && result.ref);
        original[i] = *result.ref;
        assert(original[i].slot == i);
        assert(room.Resolve(original[i])->principal == Principal(i + 1));
    }
    assert(room.Size() == 8 && room.PresentMask() == 255);
    auto full = room.Snapshot();
    auto duplicate = room.AdmitVerified(Principal(1));
    assert(duplicate.status == AdmissionStatus::AlreadyConnected && !duplicate.ref);
    auto ninth = room.AdmitVerified(Principal(9));
    assert(ninth.status == AdmissionStatus::Full && !ninth.ref);
    assert(room.Snapshot() == full);

    // Every slot can be recycled, but no reference from the prior occupant
    // may resolve or remove the new connection, even for the same principal.
    uint64_t last_connection = original.back().connection;
    for (uint8_t i = 0; i < kClientCapacity; ++i) {
        assert(room.Remove(original[i]));
        assert(!room.Remove(original[i]));
        assert(room.PresentMask() == static_cast<uint8_t>(255u & ~(1u << i)));
        auto replacement = room.AdmitVerified(Principal(i + 1));
        assert(replacement.ref && replacement.ref->slot == i);
        assert(replacement.ref->connection > last_connection);
        last_connection = replacement.ref->connection;
        assert(!room.Resolve(original[i]) && !room.Remove(original[i]));
        assert(room.Resolve(*replacement.ref));
    }
    assert(room.Size() == 8 && room.PresentMask() == 255);

    Participants restarted(Run(2));
    auto first = restarted.AdmitVerified(Principal(1));
    assert(first.ref && first.ref->slot == original[0].slot);
    assert(first.ref->connection == original[0].connection);
    assert(!restarted.Resolve(original[0]) && !restarted.Remove(original[0]));
    assert(!room.Resolve(*first.ref));
    assert(!room.Resolve({}) && !room.Remove({}));
    auto forged = *first.ref;
    forged.slot = 255;
    assert(!restarted.Resolve(forged));
    forged = *first.ref;
    forged.connection = 0;
    assert(!restarted.Resolve(forged));

    // A snapshot is detached from the registry and cannot mutate authority.
    auto snapshot = room.Snapshot();
    for (auto& entry : snapshot) entry.reset();
    assert(room.Size() == 8);
    for (const auto& entry : room.Snapshot()) assert(room.Remove(entry->ref));
    assert(room.Size() == 0 && room.PresentMask() == 0);
    assert(room.AdmitVerified(Principal(1)).ref->connection > last_connection);
    std::cout << "TDM participants: capacity, duplicate admission, stale references and run isolation passed\n";
}
