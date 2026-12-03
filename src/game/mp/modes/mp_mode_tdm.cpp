#include "mp_mode_tdm.h"
#include "mp_team_pure.h"
#include <algorithm>
#include <cstdlib>

namespace game::mp {

static uint32_t ReadEnvConfig(const char* name, uint32_t fallback, uint32_t low, uint32_t high) {
    const char* val = std::getenv(name);
    if (!val || !*val) return fallback;
    char* end = nullptr;
    unsigned long n = std::strtoul(val, &end, 10);
    if (end == val) return fallback;
    return std::clamp(static_cast<uint32_t>(n), low, high);
}

TdmGameMode::TdmGameMode() {
    config_.frag_limit = ReadEnvConfig("BLACK_PVP_FRAG_LIMIT", 50, 1, 1000);
    config_.time_limit_sec = ReadEnvConfig("BLACK_PVP_TIME_LIMIT", 600, 1, 86400);
    config_.respawn_delay_ms = 3000;
    config_.starting_grenades = ReadEnvConfig("BLACK_PVP_GRENADES", 1, 0, 9);
    config_.friendly_fire = false;
    config_.suicide_penalty = false;
    team_scores_[0].store(0);
    team_scores_[1].store(0);
}

uint8_t TdmGameMode::GetTeam(uint8_t player_id) const {
    return TeamOfMask(team_mask_.load(std::memory_order_acquire), player_id);
}

bool TdmGameMode::IsTeammate(uint8_t player_a, uint8_t player_b) const {
    return GetTeam(player_a) == GetTeam(player_b);
}

const char* TdmGameMode::GetTeamName(uint8_t team_index) const {
    const uint8_t team = (team_index < 2) ? team_index : GetTeam(team_index);
    return (team == 0) ? "Black Ops" : "Seventh Wave";
}

void TdmGameMode::SetTeam(uint8_t player_id, uint8_t team) {
    if (player_id >= 8) return;
    uint8_t cur = team_mask_.load(std::memory_order_acquire);
    while (!team_mask_.compare_exchange_weak(cur, SetTeamInMask(cur, player_id, team), std::memory_order_acq_rel)) {}
}

uint8_t TdmGameMode::GetTeamMask() const {
    return team_mask_.load(std::memory_order_acquire);
}

void TdmGameMode::ApplyTeamMask(uint8_t team_mask) {
    team_mask_.store(team_mask, std::memory_order_release);
}

uint8_t TdmGameMode::AssignTeamByOccupancy(uint8_t player_id, uint8_t active_mask) {
    if (player_id >= 8) return player_id & 1u;
    uint8_t cur = team_mask_.load(std::memory_order_acquire);
    uint8_t chosen = 0;
    uint8_t next = cur;
    do {
        chosen = ChooseTeamByOccupancy(active_mask, cur, player_id);
        next = SetTeamInMask(cur, player_id, chosen);
    } while (!team_mask_.compare_exchange_weak(cur, next, std::memory_order_acq_rel));
    return chosen;
}

bool TdmGameMode::RebalanceTeams(uint8_t active_mask, uint8_t pinned_mask) {
    uint8_t cur = team_mask_.load(std::memory_order_acquire);
    uint8_t next = cur;
    do {
        next = RebalanceTeamsMask(active_mask, cur, pinned_mask);
        if (next == cur) return false;
    } while (!team_mask_.compare_exchange_weak(cur, next, std::memory_order_acq_rel));
    return true;
}

void TdmGameMode::ResetTeams() {
    team_mask_.store(kDefaultTeamMask, std::memory_order_release);
}

uint32_t TdmGameMode::GetTeamColor(uint8_t player_id, uint8_t alpha) const {
    if (player_id >= 8) {
        return (static_cast<uint32_t>(alpha) << 24) | (200u << 16) | (200u << 8) | 200u;
    }
    const uint8_t team = GetTeam(player_id);
    if (team == 0) {
        // Black Ops: Blue/Cyan (R: 80, G: 190, B: 245)
        return (static_cast<uint32_t>(alpha) << 24) | (245u << 16) | (190u << 8) | 80u;
    } else {
        // Seventh Wave: Orange/Red (R: 245, G: 110, B: 60)
        return (static_cast<uint32_t>(alpha) << 24) | (60u << 16) | (110u << 8) | 245u;
    }
}

bool TdmGameMode::CanDamage(uint8_t attacker_id, uint8_t victim_id) const {
    if (attacker_id == victim_id) return false;
    // Friendly fire disabled
    if (IsTeammate(attacker_id, victim_id)) return false;
    return true;
}

void TdmGameMode::OnPlayerKilled(uint8_t killer_id, uint8_t victim_id, uint32_t /*weapon_wire_id*/, bool /*is_headshot*/) {
    if (killer_id == victim_id) return;
    if (IsTeammate(killer_id, victim_id)) return;
    const uint8_t team = GetTeam(killer_id);
    if (team < 2) {
        team_scores_[team].fetch_add(1, std::memory_order_relaxed);
    }
}

float TdmGameMode::GetSpawnYaw(uint8_t player_id) const {
    return (GetTeam(player_id) == 0) ? -90.0f : 90.0f;
}

bool TdmGameMode::CanSpawnBlock(uint8_t candidate_player, uint8_t other_player) const {
    // Teammates do not block each other's spawns in TDM
    return !IsTeammate(candidate_player, other_player);
}

uint32_t TdmGameMode::GetRespawnDelayMs(uint8_t /*player_id*/) const {
    return config_.respawn_delay_ms;
}

void TdmGameMode::ResetMatch(uint32_t match_id) {
    current_match_id_ = match_id;
    team_scores_[0].store(0);
    team_scores_[1].store(0);
}

void TdmGameMode::OnMatchTick(uint64_t /*now_ms*/) {
}

bool TdmGameMode::CheckMatchFinished(uint8_t& out_winner, MatchEndReason& out_reason) const {
    const int32_t s0 = team_scores_[0].load(std::memory_order_relaxed);
    const int32_t s1 = team_scores_[1].load(std::memory_order_relaxed);
    const int32_t limit = static_cast<int32_t>(config_.frag_limit);

    if (s0 >= limit) {
        out_winner = 1; // Team 0 (Black Ops)
        out_reason = MatchEndReason::FragLimit;
        return true;
    }
    if (s1 >= limit) {
        out_winner = 2; // Team 1 (Seventh Wave)
        out_reason = MatchEndReason::FragLimit;
        return true;
    }
    return false;
}

void TdmGameMode::GetScores(std::array<int32_t, 2>& scores) const {
    scores[0] = team_scores_[0].load(std::memory_order_relaxed);
    scores[1] = team_scores_[1].load(std::memory_order_relaxed);
}

void TdmGameMode::SetTeamScore(uint8_t team_idx, int32_t score) {
    if (team_idx < 2) {
        team_scores_[team_idx].store(score, std::memory_order_relaxed);
    }
}

std::string TdmGameMode::FormatWinnerText(uint8_t winner_id, uint8_t /*local_player_id*/) const {
    if (winner_id == 1) return "BLACK OPS WINS";
    if (winner_id == 2) return "SEVENTH WAVE WINS";
    return "DRAW";
}

} // namespace game::mp
