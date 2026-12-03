#pragma once

#include <cstdint>
#include <string>
#include <array>
#include <optional>

namespace game::mp {

enum class MatchPhase {
    Idle = 0,
    Waiting = 1,
    Countdown = 2,
    Playing = 3,
    Finished = 4
};

enum class MatchEndReason {
    None = 0,
    Time = 1,
    FragLimit = 2,
    Abandoned = 3
};

struct GameModeConfig {
    uint32_t frag_limit = 50;
    uint32_t time_limit_sec = 600;
    uint32_t respawn_delay_ms = 3000;
    uint32_t starting_grenades = 1;
    bool friendly_fire = false;
    bool suicide_penalty = false;
};

// Abstract contract for any multiplayer game mode (TDM, FFA, CTF, etc.)
class IGameMode {
public:
    virtual ~IGameMode() = default;

    virtual const char* Id() const = 0;
    virtual const char* DisplayName() const = 0;
    virtual bool IsTeamBased() const = 0;

    // Team identification and authoritative occupancy assignment
    virtual uint8_t GetTeam(uint8_t player_id) const = 0;
    virtual bool IsTeammate(uint8_t player_a, uint8_t player_b) const = 0;
    virtual const char* GetTeamName(uint8_t team_or_player) const = 0;
    virtual uint32_t GetTeamColor(uint8_t player_id, uint8_t alpha = 255) const = 0;
    virtual void SetTeam(uint8_t /*player_id*/, uint8_t /*team*/) {}
    virtual uint8_t GetTeamMask() const { return 0xAAu; }
    virtual void ApplyTeamMask(uint8_t /*team_mask*/) {}
    virtual uint8_t AssignTeamByOccupancy(uint8_t player_id, uint8_t /*active_mask*/) { return GetTeam(player_id); }
    virtual bool RebalanceTeams(uint8_t /*active_mask*/, uint8_t /*pinned_mask*/ = 0) { return false; }
    virtual void ResetTeams() {}

    // Combat rules
    virtual bool CanDamage(uint8_t attacker_id, uint8_t victim_id) const = 0;
    virtual void OnPlayerKilled(uint8_t killer_id, uint8_t victim_id, uint32_t weapon_wire_id, bool is_headshot) = 0;

    // Spawning rules. Which actual spawn points exist is map data, not mode
    // data: callers resolve them via the active MapDef (game::mp::map),
    // keyed off GetTeam() above.
    virtual float GetSpawnYaw(uint8_t player_id) const = 0;
    virtual bool CanSpawnBlock(uint8_t candidate_player, uint8_t other_player) const = 0;
    virtual uint32_t GetRespawnDelayMs(uint8_t player_id) const = 0;

    // Match cycle and scoring
    virtual void ResetMatch(uint32_t match_id) = 0;
    virtual void OnMatchTick(uint64_t now_ms) = 0;
    virtual uint32_t GetFragLimit() const = 0;
    virtual uint64_t GetDurationMs() const = 0;
    virtual uint32_t GetStartingGrenades() const { return 1; }
    virtual void SetStartingGrenades(uint32_t /*count*/) {}
    virtual void SetFragLimit(uint32_t /*limit*/) {}
    virtual void SetTimeLimitSec(uint32_t /*seconds*/) {}
    virtual bool CheckMatchFinished(uint8_t& out_winner, MatchEndReason& out_reason) const = 0;
    virtual void GetScores(std::array<int32_t, 2>& scores) const = 0;
    virtual std::string FormatWinnerText(uint8_t winner_id, uint8_t local_player_id) const = 0;
};

} // namespace game::mp
