#pragma once

#include "net/tdm/combat_authority.h"

namespace net::tdm::combat {

struct BoundState {
    ParticipantRef owner;
    State entity;
};
enum class BindingStatus { Resolved, InvalidParticipant, Unbound, StaleLife, InvalidTarget };
struct BoundShotResult {
    BindingStatus binding=BindingStatus::InvalidParticipant;
    std::optional<ShotStatus> combat;
};

// Authority-thread facade. Participants must outlive this owner. Preserve both
// owners across map resets; ResetMap retires entities, not authenticated peers.
// authenticated_sender is supplied by the verified channel, NEVER a field a
// client may select. ResolvedShot is still a trusted server collision result;
// this interface is not a wire ShotIntent or a weapon/cadence validator.
class Bindings {
public:
    explicit Bindings(const Participants& participants) : participants_(participants) {}
    Bindings(Participants&&)=delete;
    Bindings(const Participants&&)=delete;
    Bindings(const Bindings&)=delete;
    Bindings& operator=(const Bindings&)=delete;
    Bindings(Bindings&&)=delete;
    Bindings& operator=(Bindings&&)=delete;

    std::optional<LifeRef> SpawnBinding(const ParticipantRef& owner,Team team,float max_health) {
        if (!participants_.Resolve(owner)) return {};
        SweepDisconnected();
        if (bindings_[owner.slot]) return {}; // never reset a duplicate binding
        const auto life=authority_.Spawn(team,max_health);
        if (!life) return {};
        bindings_[owner.slot]=Entry{owner,life->entity};
        return life;
    }

    std::optional<State> Resolve(const ParticipantRef& owner) const {
        if (!participants_.Resolve(owner)) return {};
        const auto& entry=bindings_[owner.slot];
        if (!entry || entry->owner!=owner) return {};
        return authority_.Inspect(entry->entity);
    }

    // May be called after Participants::Remove for a delayed disconnect event.
    // Full-reference equality prevents that event from retiring a replacement.
    bool Unbind(const ParticipantRef& owner) {
        if (!owner.Valid()) return false;
        auto& entry=bindings_[owner.slot];
        if (!entry || entry->owner!=owner) return false;
        Retire(entry);
        return true;
    }

    size_t SweepDisconnected() {
        size_t removed=0;
        for (auto& entry:bindings_) if (entry && !participants_.Resolve(entry->owner)) {
            Retire(entry);
            ++removed;
        }
        return removed;
    }

    size_t ResetMap() {
        size_t removed=0;
        for (auto& entry:bindings_) if (entry) {
            Retire(entry);
            ++removed;
        }
        return removed;
    }

    std::optional<LifeRef> Respawn(const ParticipantRef& owner,LifeRef expected) {
        const auto state=Resolve(owner);
        if (!state || state->life!=expected) return {};
        return authority_.Respawn(expected);
    }

    BoundShotResult ApplyEffectDamage(const ParticipantRef& target,LifeRef life,float damage,Team source_team,bool grenade_self) {
        const auto current=Resolve(target);
        if(!current)return {BindingStatus::InvalidTarget,{}};
        if(current->life!=life)return {BindingStatus::StaleLife,{}};
        return {BindingStatus::Resolved,authority_.ApplyEffectDamage(life,damage,source_team,grenade_self)};
    }

    BoundShotResult ApplyResolvedShot(const ParticipantRef& authenticated_sender,const ResolvedShot& shot) {
        if (!participants_.Resolve(authenticated_sender)) return {BindingStatus::InvalidParticipant,{}};
        const auto source=Resolve(authenticated_sender);
        if (!source) return {BindingStatus::Unbound,{}};
        if (source->life!=shot.shooter) return {BindingStatus::StaleLife,{}};
        if (shot.target && !CurrentOwnedLife(*shot.target)) return {BindingStatus::InvalidTarget,{}};
        return {BindingStatus::Resolved,authority_.ApplyResolvedShot(shot)};
    }

    std::array<std::optional<BoundState>,kClientCapacity> Snapshot() const {
        std::array<std::optional<BoundState>,kClientCapacity> result{};
        for (size_t i=0;i<bindings_.size();++i) if (const auto& entry=bindings_[i];entry) {
            if (const auto state=Resolve(entry->owner)) result[i]=BoundState{entry->owner,*state};
        }
        return result;
    }

private:
    struct Entry { ParticipantRef owner; EntityId entity; };
    void Retire(std::optional<Entry>& entry) {
        if (const auto state=authority_.Inspect(entry->entity)) authority_.Remove(state->life);
        entry.reset();
    }
    bool CurrentOwnedLife(LifeRef life) const {
        for (const auto& entry:bindings_) if (entry && entry->entity==life.entity) {
            const auto state=Resolve(entry->owner);
            return state && state->life==life;
        }
        return false;
    }
    const Participants& participants_;
    Authority authority_;
    std::array<std::optional<Entry>,kClientCapacity> bindings_{};
};
}
