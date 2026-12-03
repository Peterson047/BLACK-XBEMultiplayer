#pragma once

#include <cstdint>

namespace game::mp {

// Default parity mask (bit i = i & 1) used only before authoritative occupancy
// assignment or in standalone single-slot tests.
constexpr uint8_t kDefaultTeamMask = 0xAAu;

inline uint8_t TeamOfMask(uint8_t team_mask, uint8_t player_id) {
    return player_id < 8 ? static_cast<uint8_t>((team_mask >> player_id) & 1u)
                         : static_cast<uint8_t>(player_id & 1u);
}

inline uint8_t SetTeamInMask(uint8_t team_mask, uint8_t player_id, uint8_t team) {
    if (player_id >= 8) return team_mask;
    const uint8_t bit = static_cast<uint8_t>(1u << player_id);
    return (team & 1u) ? static_cast<uint8_t>(team_mask | bit)
                       : static_cast<uint8_t>(team_mask & ~bit);
}

inline void CountActiveTeams(uint8_t active_mask, uint8_t team_mask, int& team0, int& team1, uint8_t exclude_id = 0xFF) {
    team0 = 0;
    team1 = 0;
    for (uint8_t i = 0; i < 8; ++i) {
        if (i == exclude_id) continue;
        if (!(active_mask & (1u << i))) continue;
        if (TeamOfMask(team_mask, i) == 0) ++team0;
        else ++team1;
    }
}

// Authoritative occupancy-based team selection for a joining player:
// places the newcomer on the team with fewer active players (tie -> Team 0).
inline uint8_t ChooseTeamByOccupancy(uint8_t active_mask, uint8_t team_mask, uint8_t joining_id) {
    int team0 = 0, team1 = 0;
    CountActiveTeams(active_mask, team_mask, team0, team1, joining_id);
    return (team0 <= team1) ? 0u : 1u;
}

// Between-match team rebalance: when active teams differ by >= 2 players, moves
// the minimum number of non-pinned players (highest slot IDs first) from the
// larger team to the smaller team until |team0 - team1| <= 1.
// Never mutates teams mid-combat; callers invoke only at match boundaries.
inline uint8_t RebalanceTeamsMask(uint8_t active_mask, uint8_t team_mask, uint8_t pinned_mask = 0) {
    int team0 = 0, team1 = 0;
    CountActiveTeams(active_mask, team_mask, team0, team1);
    const int diff = team0 - team1;
    if (diff >= -1 && diff <= 1) return team_mask;
    const uint8_t from_team = diff > 0 ? 0u : 1u;
    const uint8_t to_team = diff > 0 ? 1u : 0u;
    int moves_needed = (diff > 0 ? diff : -diff) / 2;
    uint8_t updated = team_mask;
    // First pass: move unpinned players (highest slots first so early joiners stay stable).
    for (int pass = 0; pass < 2 && moves_needed > 0; ++pass) {
        for (int i = 7; i >= 0 && moves_needed > 0; --i) {
            const uint8_t id = static_cast<uint8_t>(i);
            const uint8_t bit = static_cast<uint8_t>(1u << id);
            if (!(active_mask & bit)) continue;
            if (pass == 0 && (pinned_mask & bit)) continue;
            if (TeamOfMask(updated, id) != from_team) continue;
            updated = SetTeamInMask(updated, id, to_team);
            --moves_needed;
        }
    }
    return updated;
}

// Authoritative balanced team-switch check:
// A player may switch to the opposite team if and only if:
//  1) player_id is active in active_mask (< 8),
//  2) destination team will not exceed max_per_team (default 4 in 4v4 TDM),
//  3) switching does not create an imbalance > 1 player between teams
//     (i.e. new_to - new_from <= 1  <=>  count_to < count_from).
// Examples: 1v0->0v1 OK, 1v1->0v2 BLOCKED, 2v1(larger)->1v2 OK, 2v1(smaller)->0v3 BLOCKED,
// 2v2->1v3 BLOCKED, 3v1(larger)->2v2 OK, 3v2(larger)->2v3 OK.
inline bool CanSwitchTeam(uint8_t active_mask, uint8_t team_mask, uint8_t player_id, int max_per_team = 4) {
    if (player_id >= 8) return false;
    if (!(active_mask & static_cast<uint8_t>(1u << player_id))) return false;
    int team0 = 0, team1 = 0;
    CountActiveTeams(active_mask, team_mask, team0, team1);
    const uint8_t cur = TeamOfMask(team_mask, player_id);
    const int count_from = (cur == 0) ? team0 : team1;
    const int count_to = (cur == 0) ? team1 : team0;
    if (count_from <= 0) return false;
    const int new_from = count_from - 1;
    const int new_to = count_to + 1;
    return new_to <= max_per_team && (new_to - new_from) <= 1;
}

}  // namespace game::mp
