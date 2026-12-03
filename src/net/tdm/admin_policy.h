#pragma once

#include "net/tdm/participants.h"
#include <span>

namespace net::tdm {

// Authority-thread policy. Rights are looked up on every command, never cached
// on a slot or supplied as a flag by the client. Empty policy denies everyone.
class AdminPolicy {
public:
    static constexpr size_t kMaxKeys = 64;

    bool Replace(std::span<const PrincipalId> keys) {
        if (keys.size() > kMaxKeys) return false;
        for (size_t i = 0; i < keys.size(); ++i) {
            if (!keys[i].Valid()) return false;
            for (size_t j = 0; j < i; ++j) if (keys[i] == keys[j]) return false;
        }
        std::copy(keys.begin(), keys.end(), keys_.begin());
        size_ = keys.size();
        return true;
    }

    bool Allows(const Participants& participants, const ParticipantRef& ref) const {
        const auto participant = participants.Resolve(ref);
        if (!participant) return false;
        return std::find(keys_.begin(), keys_.begin() + size_, participant->principal) != keys_.begin() + size_;
    }

private:
    std::array<PrincipalId, kMaxKeys> keys_{};
    size_t size_ = 0;
};

} // namespace net::tdm
