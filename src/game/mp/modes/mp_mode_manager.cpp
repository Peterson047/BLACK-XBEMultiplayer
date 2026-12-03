#include "mp_mode_manager.h"
#include "mp_mode_tdm.h"

namespace game::mp {

ModeManager& ModeManager::Get() {
    static ModeManager instance;
    return instance;
}

ModeManager::ModeManager() {
    Init();
}

void ModeManager::Init() {
    if (!modes_.empty()) return;
    // Register default Team Deathmatch mode
    auto tdm = std::make_unique<TdmGameMode>();
    active_mode_ = tdm.get();
    modes_.push_back(std::move(tdm));
}

void ModeManager::RegisterMode(std::unique_ptr<IGameMode> mode) {
    if (!mode) return;
    for (auto& m : modes_) {
        if (m->Id() == mode->Id()) {
            m = std::move(mode);
            return;
        }
    }
    modes_.push_back(std::move(mode));
}

bool ModeManager::SetActiveMode(const std::string& id) {
    for (auto& m : modes_) {
        if (m->Id() == id) {
            active_mode_ = m.get();
            return true;
        }
    }
    return false;
}

IGameMode* ModeManager::ActiveMode() {
    if (!active_mode_ && !modes_.empty()) {
        active_mode_ = modes_.front().get();
    }
    return active_mode_;
}

bool ModeManager::IsActive() const {
    return active_mode_ != nullptr;
}

bool ModeManager::IsTeamBased() const {
    return active_mode_ ? active_mode_->IsTeamBased() : true;
}

uint8_t ModeManager::GetTeam(uint8_t player_id) const {
    return active_mode_ ? active_mode_->GetTeam(player_id) : (player_id % 2 == 0 ? 0 : 1);
}

bool ModeManager::IsTeammate(uint8_t player_a, uint8_t player_b) const {
    return active_mode_ ? active_mode_->IsTeammate(player_a, player_b) : (GetTeam(player_a) == GetTeam(player_b));
}

const char* ModeManager::GetTeamName(uint8_t team_or_player) const {
    return active_mode_ ? active_mode_->GetTeamName(team_or_player) : "Player";
}

uint32_t ModeManager::GetTeamColor(uint8_t player_id, uint8_t alpha) const {
    return active_mode_ ? active_mode_->GetTeamColor(player_id, alpha) : 0xFFFFFFFFu;
}

bool ModeManager::CanDamage(uint8_t attacker_id, uint8_t victim_id) const {
    return active_mode_ ? active_mode_->CanDamage(attacker_id, victim_id) : (attacker_id != victim_id);
}

void ModeManager::OnPlayerKilled(uint8_t killer_id, uint8_t victim_id, uint32_t weapon_wire_id, bool is_headshot) {
    if (active_mode_) {
        active_mode_->OnPlayerKilled(killer_id, victim_id, weapon_wire_id, is_headshot);
    }
}

float ModeManager::GetSpawnYaw(uint8_t player_id) const {
    return active_mode_ ? active_mode_->GetSpawnYaw(player_id) : -90.0f;
}

bool ModeManager::CanSpawnBlock(uint8_t candidate_player, uint8_t other_player) const {
    return active_mode_ ? active_mode_->CanSpawnBlock(candidate_player, other_player) : (candidate_player != other_player);
}

uint32_t ModeManager::GetRespawnDelayMs(uint8_t player_id) const {
    return active_mode_ ? active_mode_->GetRespawnDelayMs(player_id) : 3000;
}

std::string ModeManager::FormatWinnerText(uint8_t winner_id, uint8_t local_player_id) const {
    return active_mode_ ? active_mode_->FormatWinnerText(winner_id, local_player_id) : "MATCH OVER";
}

} // namespace game::mp
