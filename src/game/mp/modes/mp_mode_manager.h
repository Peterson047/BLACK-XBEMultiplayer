#pragma once

#include "mp_game_mode.h"
#include <memory>
#include <string>
#include <vector>

namespace game::mp {

class ModeManager {
public:
    static ModeManager& Get();

    void Init();
    void RegisterMode(std::unique_ptr<IGameMode> mode);
    bool SetActiveMode(const std::string& id);
    IGameMode* ActiveMode();

    // Direct helper queries
    bool IsActive() const;
    bool IsTeamBased() const;
    uint8_t GetTeam(uint8_t player_id) const;
    bool IsTeammate(uint8_t player_a, uint8_t player_b) const;
    const char* GetTeamName(uint8_t team_or_player) const;
    uint32_t GetTeamColor(uint8_t player_id, uint8_t alpha = 255) const;
    bool CanDamage(uint8_t attacker_id, uint8_t victim_id) const;
    void OnPlayerKilled(uint8_t killer_id, uint8_t victim_id, uint32_t weapon_wire_id, bool is_headshot);
    float GetSpawnYaw(uint8_t player_id) const;
    bool CanSpawnBlock(uint8_t candidate_player, uint8_t other_player) const;
    uint32_t GetRespawnDelayMs(uint8_t player_id) const;
    std::string FormatWinnerText(uint8_t winner_id, uint8_t local_player_id) const;

private:
    ModeManager();
    std::vector<std::unique_ptr<IGameMode>> modes_;
    IGameMode* active_mode_ = nullptr;
};

// Global shorthand accessor
inline IGameMode* ActiveMode() {
    return ModeManager::Get().ActiveMode();
}

} // namespace game::mp
