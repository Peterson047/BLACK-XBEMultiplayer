#pragma once

#include "mp_game_mode.h"
#include <atomic>
#include <cstdlib>

namespace game::mp {

class TdmGameMode : public IGameMode {
public:
    TdmGameMode();
    ~TdmGameMode() override = default;

    const char* Id() const override { return "tdm"; }
    const char* DisplayName() const override { return "Team Deathmatch"; }
    bool IsTeamBased() const override { return true; }

    uint8_t GetTeam(uint8_t player_id) const override;
    bool IsTeammate(uint8_t player_a, uint8_t player_b) const override;
    const char* GetTeamName(uint8_t team_index) const override;
    uint32_t GetTeamColor(uint8_t player_id, uint8_t alpha = 255) const override;
    void SetTeam(uint8_t player_id, uint8_t team) override;
    uint8_t GetTeamMask() const override;
    void ApplyTeamMask(uint8_t team_mask) override;
    uint8_t AssignTeamByOccupancy(uint8_t player_id, uint8_t active_mask) override;
    bool RebalanceTeams(uint8_t active_mask, uint8_t pinned_mask = 0) override;
    void ResetTeams() override;

    bool CanDamage(uint8_t attacker_id, uint8_t victim_id) const override;
    void OnPlayerKilled(uint8_t killer_id, uint8_t victim_id, uint32_t weapon_wire_id, bool is_headshot) override;

    float GetSpawnYaw(uint8_t player_id) const override;
    bool CanSpawnBlock(uint8_t candidate_player, uint8_t other_player) const override;
    uint32_t GetRespawnDelayMs(uint8_t player_id) const override;

    void ResetMatch(uint32_t match_id) override;
    void OnMatchTick(uint64_t now_ms) override;
    uint32_t GetFragLimit() const override { return config_.frag_limit; }
    uint64_t GetDurationMs() const override { return static_cast<uint64_t>(config_.time_limit_sec) * 1000; }
    uint32_t GetStartingGrenades() const override { return config_.starting_grenades; }
    void SetStartingGrenades(uint32_t count) override { config_.starting_grenades = (count <= 9) ? count : 9; }
    void SetFragLimit(uint32_t limit) override { if (limit >= 1 && limit <= 1000) config_.frag_limit = limit; }
    void SetTimeLimitSec(uint32_t seconds) override { if (seconds >= 1 && seconds <= 86400) config_.time_limit_sec = seconds; }
    bool CheckMatchFinished(uint8_t& out_winner, MatchEndReason& out_reason) const override;
    void GetScores(std::array<int32_t, 2>& scores) const override;
    std::string FormatWinnerText(uint8_t winner_id, uint8_t local_player_id) const override;

    void SetTeamScore(uint8_t team_idx, int32_t score);

private:
    GameModeConfig config_;
    uint32_t current_match_id_ = 0;
    std::array<std::atomic<int32_t>, 2> team_scores_{};
    std::atomic<uint8_t> team_mask_{0xAAu};
};

} // namespace game::mp
