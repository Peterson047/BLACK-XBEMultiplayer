#pragma once

#include <array>
#include <cstdint>
#include <limits>

namespace game::mp::match {
// Engine-independent rules kernel, driven by the host engine thread.
struct MatchRules {
    uint32_t frag_limit = 20;
    uint64_t duration_ms = 10 * 60 * 1000;
    uint64_t countdown_ms = 3000;
    bool suicide_penalty = true;
    uint32_t starting_grenades = 1;
    bool Valid() const {
        return frag_limit >= 1 && frag_limit <= 1000 &&
               duration_ms >= 1000 && duration_ms <= 24 * 60 * 60 * 1000 &&
               countdown_ms <= 60000 &&
               starting_grenades <= 9;
    }
};
enum class MatchPhase : uint8_t { Idle, Countdown, Playing, Finished };
enum class MatchEnd : uint8_t { None, FragLimit, TimeLimit, Abandoned };
// Fixed-width payload transported inside EventState::text (little-endian peers).
struct MatchState {
    uint32_t version=1, id=0, revision=0, phase=0, end=0, winner=0;
    uint16_t ready=0, starting_grenades=1;
    uint32_t remaining_ms=0, result_wait_ms=0;
    uint32_t frag_limit=20, duration_ms=600000, countdown_ms=3000;
    int32_t frags[2]{};
    uint32_t deaths[2]{};
};
static_assert(sizeof(MatchState)==64);
inline bool ValidMatchState(const MatchState& s) {
    const MatchRules rules{s.frag_limit,s.duration_ms,s.countdown_ms,true,s.starting_grenades};
    return s.version==1 && s.id && s.revision && rules.Valid() &&
        s.phase<=uint32_t(MatchPhase::Finished) && s.end<=uint32_t(MatchEnd::Abandoned) &&
        s.winner<=2 && s.ready<=255 && s.remaining_ms<=s.duration_ms+s.countdown_ms &&
        s.result_wait_ms<=10000 &&
        ((s.phase==uint32_t(MatchPhase::Finished)) == (s.end!=uint32_t(MatchEnd::None))) &&
        (s.phase==uint32_t(MatchPhase::Finished) || s.winner==0);
}
struct MatchScore { int32_t frags = 0; uint32_t deaths = 0; };

class Match {
public:
    bool Begin(uint32_t id, uint64_t now, const MatchRules& rules = {}) {
        if (!rules.Valid() || !id || id <= id_ ||
            (phase_ != MatchPhase::Idle && phase_ != MatchPhase::Finished) ||
            now > std::numeric_limits<uint64_t>::max() - rules.countdown_ms - rules.duration_ms)
            return false;
        id_ = id; rules_ = rules; scores_ = {}; dead_generation_ = {};
        live_at_ = now + rules.countdown_ms; last_time_ = now;
        phase_ = MatchPhase::Countdown; end_ = MatchEnd::None; winner_ = -1;
        Tick(now);
        return true;
    }
    void Tick(uint64_t now) {
        if (now < last_time_) return;
        last_time_ = now;
        if (phase_ == MatchPhase::Countdown && now >= live_at_) phase_ = MatchPhase::Playing;
        if (phase_ == MatchPhase::Playing && now - live_at_ >= rules_.duration_ms)
            Finish(MatchEnd::TimeLimit, Leader());
    }
    // A death is identified by match + victim's life generation, not delivery sequence.
    // At the exact time limit the clock wins; a late death cannot change the result.
    bool Eliminate(uint32_t match_id, uint8_t killer, uint8_t victim,
                   uint32_t victim_generation, uint64_t now) {
        if (now < last_time_) return false;
        Tick(now);
        if (phase_ != MatchPhase::Playing || match_id != id_ ||
            (killer != 255 && killer >= 8) || victim >= 8 ||
            !victim_generation || victim_generation <= dead_generation_[victim]) return false;
        dead_generation_[victim] = victim_generation;

        const uint8_t v_team = (victim % 2);
        ++scores_[v_team].deaths;

        if (killer != 255 && killer != victim) {
            const uint8_t k_team = (killer % 2);
            ++scores_[k_team].frags;
            if (scores_[k_team].frags >= int32_t(rules_.frag_limit)) Finish(MatchEnd::FragLimit, k_team);
        } else if (rules_.suicide_penalty) {
            --scores_[v_team].frags;
        }
        return true;
    }
    bool Abandon(uint32_t match_id, uint64_t now) {
        if (now < last_time_ || match_id != id_) return false;
        Tick(now);
        if (phase_ != MatchPhase::Countdown && phase_ != MatchPhase::Playing) return false;
        Finish(MatchEnd::Abandoned, -1);
        return true;
    }
    MatchPhase Phase() const { return phase_; }
    MatchEnd End() const { return end_; }
    int Winner() const { return winner_; } // -1: draw or abandoned, distinguished by End().
    uint32_t Id() const { return id_; }
    const std::array<MatchScore, 2>& Scores() const { return scores_; }
    uint64_t RemainingMs() const {
        if (phase_ == MatchPhase::Countdown) return live_at_ - last_time_;
        if (phase_ == MatchPhase::Playing) return rules_.duration_ms - (last_time_ - live_at_);
        return 0;
    }
private:
    int Leader() const {
        if (scores_[0].frags == scores_[1].frags) return -1;
        return scores_[0].frags > scores_[1].frags ? 0 : 1;
    }
    void Finish(MatchEnd reason, int winner) {
        phase_ = MatchPhase::Finished; end_ = reason; winner_ = winner;
    }
    MatchRules rules_{};
    uint32_t id_ = 0;
    uint64_t live_at_ = 0, last_time_ = 0;
    MatchPhase phase_ = MatchPhase::Idle;
    MatchEnd end_ = MatchEnd::None;
    int winner_ = -1;
    std::array<MatchScore, 2> scores_{};
    std::array<uint32_t, 8> dead_generation_{};
};
} // namespace game::mp::match

namespace game::coop::pvp {
using mp::match::MatchRules;
using mp::match::MatchPhase;
using mp::match::MatchEnd;
using mp::match::MatchState;
using mp::match::ValidMatchState;
using mp::match::MatchScore;
using mp::match::Match;
}
