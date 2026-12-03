#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

#include "net/tdm/participants.h"

namespace net::tdm::combat {

// Entity identity is independent of client slots and native actor pointers.
// IDs are local to one Authority lifetime, never standalone wire identities.
// Keep that owner across map/match resets. A future network caller must bind
// its server run and authenticated participant before selecting a life here.
// No participant admission or authentication is performed in this module.
struct EntityId {
    uint64_t value=0;
    bool operator==(const EntityId&) const = default;
};
struct LifeRef {
    EntityId entity;
    uint64_t generation=0;
    bool operator==(const LifeRef&) const = default;
};
enum class Team { BlackOps, SeventhWave };
struct State {
    LifeRef life;
    Team team;
    float health=0, max_health=0;
    uint64_t last_sequence=0;
    bool operator==(const State&) const = default;
};
enum class Impact { Miss, Blocked, Hit };
struct ResolvedShot {
    LifeRef shooter;
    uint64_t sequence=0;
    Impact impact=Impact::Miss;
    std::optional<LifeRef> target;
    float damage=0;
};
enum class ShotStatus {
    InvalidShooter, StaleShooter, DeadShooter, InvalidSequence,
    InvalidResolution, UnknownTarget, StaleTarget, DeadTarget,
    SelfHit, FriendlyFire, Miss, Blocked, Hit, Killed
};

// Authority-thread owner. The caller supplies trusted collision/occlusion and
// weapon damage, NEVER a client-declared hit. This is life/damage accounting,
// not transport, movement validation, fire-rate, armor, timers or match scoring.
class Authority {
public:
    Authority()=default;
    Authority(const Authority&)=delete;
    Authority& operator=(const Authority&)=delete;
    Authority(Authority&&)=delete;
    Authority& operator=(Authority&&)=delete;

    std::optional<LifeRef> Spawn(Team team,float max_health) {
        if ((team!=Team::BlackOps && team!=Team::SeventhWave) ||
            !std::isfinite(max_health) || max_health<=0 ||
            last_entity_==std::numeric_limits<uint64_t>::max()) return {};
        for (auto& entry:entities_) if (!entry) {
            LifeRef life{EntityId{++last_entity_},1};
            entry=State{life,team,max_health,max_health,0};
            return life;
        }
        return {};
    }

    std::optional<State> Inspect(EntityId id) const {
        for (const auto& entry:entities_) if (entry && entry->life.entity==id) return entry;
        return {};
    }

    bool Remove(LifeRef life) {
        for (auto& entry:entities_) if (entry && entry->life==life) {
            entry.reset();
            return true;
        }
        return false;
    }

    // Scheduling/permission belongs to the authority caller. A living entity
    // cannot be reset through this operation. Old-life references stay invalid.
    std::optional<LifeRef> Respawn(LifeRef previous) {
        auto* state=Find(previous.entity);
        if (!state || state->life!=previous || state->health>0 ||
            previous.generation==std::numeric_limits<uint64_t>::max()) return {};
        ++state->life.generation;
        state->health=state->max_health;
        state->last_sequence=0;
        return state->life;
    }

    ShotStatus ApplyResolvedShot(const ResolvedShot& shot) {
        auto* source=Find(shot.shooter.entity);
        if (!source) return ShotStatus::InvalidShooter;
        if (source->life!=shot.shooter) return ShotStatus::StaleShooter;
        if (source->health<=0) return ShotStatus::DeadShooter;
        if (!shot.sequence || shot.sequence<=source->last_sequence) return ShotStatus::InvalidSequence;
        if (shot.impact==Impact::Miss || shot.impact==Impact::Blocked) {
            if (shot.target || shot.damage!=0) return ShotStatus::InvalidResolution;
            source->last_sequence=shot.sequence;
            return shot.impact==Impact::Miss ? ShotStatus::Miss : ShotStatus::Blocked;
        }
        if (shot.impact!=Impact::Hit || !shot.target ||
            !std::isfinite(shot.damage) || shot.damage<=0) return ShotStatus::InvalidResolution;
        auto* target=Find(shot.target->entity);
        if (!target) return ShotStatus::UnknownTarget;
        if (target->life!=*shot.target) return ShotStatus::StaleTarget;
        if (target==source) return ShotStatus::SelfHit;
        if (target->health<=0) return ShotStatus::DeadTarget;
        // Friendly fire is off in the initial TDM contract. The shot still
        // happened, so replaying its sequence cannot later damage an enemy.
        source->last_sequence=shot.sequence;
        if (target->team==source->team) return ShotStatus::FriendlyFire;
        target->health=std::max(0.f,target->health-shot.damage);
        return target->health==0 ? ShotStatus::Killed : ShotStatus::Hit;
    }

    // Trusted server-owned effects only. Intent validation, captured attack
    // identity, deduplication and match protection belong to the session.
    // Self damage is reserved for an already verified grenade effect.
    ShotStatus ApplyEffectDamage(LifeRef life,float damage,Team source_team,bool grenade_self) {
        if(!std::isfinite(damage)||damage<=0||(source_team!=Team::BlackOps&&source_team!=Team::SeventhWave))return ShotStatus::InvalidResolution;
        auto* target=Find(life.entity);
        if(!target)return ShotStatus::UnknownTarget;
        if(target->life!=life)return ShotStatus::StaleTarget;
        if(target->health<=0)return ShotStatus::DeadTarget;
        if(!grenade_self&&target->team==source_team)return ShotStatus::FriendlyFire;
        target->health=std::max(0.f,target->health-damage);
        return target->health==0?ShotStatus::Killed:ShotStatus::Hit;
    }

private:
    State* Find(EntityId id) {
        for (auto& entry:entities_) if (entry && entry->life.entity==id) return &*entry;
        return nullptr;
    }
    uint64_t last_entity_=0;
    std::array<std::optional<State>,kClientCapacity> entities_{};
};
}
