#pragma once

#include <array>
#include <cmath>
#include <optional>
#include <utility>

#include "net/tdm/combat_binding.h"

namespace net::tdm::combat {

// Not a wire codec. A client intention cannot declare a weapon, ray, victim,
// damage or collision outcome. Channel ownership is supplied separately.
struct ShotIntent {
    LifeRef expected_life;
    uint64_t sequence=0;
};
struct AcceptedPose {
    std::array<float,3> origin{},direction{};
    uint64_t accepted_ms=0;
    bool operator==(const AcceptedPose&) const = default;
};
struct WeaponProfile {
    uint32_t weapon=0,interval_ms=0,max_pose_age_ms=0;
    float damage=0,max_distance=0;
    bool operator==(const WeaponProfile&) const = default;
};
struct ShotQuery {
    LifeRef source;
    uint64_t sequence=0;
    uint32_t weapon=0;
    std::array<float,3> origin{},direction{};
    float max_distance=0;
};
// Trusted backend selects the nearest body/obstruction. It cannot return damage
// or replace the source. nullopt means a technical failure, never a valid miss.
struct Contact {
    Impact impact=Impact::Miss;
    std::optional<LifeRef> target;
    float distance=0;
    uint8_t region=0;
};
enum class PipelineStatus {
    InvalidParticipant,StaleLife,InvalidSequence,Dead,NoWeapon,InvalidPose,StalePose,
    NoAmmo,Cooldown,ClockRegressed,Busy,BackendFailure,InvalidContact,Committed
};
struct PipelineResult {
    PipelineStatus status;
    std::optional<BoundShotResult> outcome;
};
struct FireState {
    LifeRef life;
    uint64_t last_attempt=0;
    uint32_t ammo=0;
    bool equipped=false,has_pose=false,has_fired=false;
    uint64_t last_fire_ms=0;
    uint32_t cooldown_ms=0;
    WeaponProfile profile;
    AcceptedPose pose;
    bool operator==(const FireState&) const = default;
};

// Authority-thread, one server-monotonic clock domain (not reset by map load).
// Bindings must outlive this facade. Pose, equipment and ammunition setters are
// authority operations after movement/inventory validation, NEVER wire fields.
// This single-hit hitscan slice has no inventory/reload/region damage catalog,
// pellets, grenades, melee, protection or lag compensation.
class ShotPipeline {
public:
    explicit ShotPipeline(Bindings& bindings) : bindings_(bindings) {}
    ShotPipeline(Bindings&&)=delete;
    ShotPipeline(const ShotPipeline&)=delete;
    ShotPipeline& operator=(const ShotPipeline&)=delete;
    ShotPipeline(ShotPipeline&&)=delete;
    ShotPipeline& operator=(ShotPipeline&&)=delete;

    bool Equip(const ParticipantRef& owner,LifeRef life,const WeaponProfile& profile,uint32_t ammo) {
        if (executing_ || !ValidProfile(profile) || !Current(owner,life)) return false;
        auto& state=Ensure(owner,life);
        // Repeated equipment updates must not refill the current weapon. A
        // future inventory/reload authority supplies legitimate ammunition.
        if (state.equipped && state.profile.weapon==profile.weapon) return false;
        state.profile=profile;
        state.ammo=ammo;
        state.equipped=true;
        // Preserve the previous shot's cooldown and consumed attempt sequence.
        return true;
    }

    bool SetAcceptedPose(const ParticipantRef& owner,LifeRef life,const AcceptedPose& pose) {
        if (executing_ || !ValidPose(pose) || !Current(owner,life)) return false;
        auto& state=Ensure(owner,life);
        state.pose=pose;
        state.has_pose=true;
        return true;
    }

    std::optional<FireState> Inspect(const ParticipantRef& owner) const {
        const auto bound=bindings_.Resolve(owner);
        if (!bound) return {};
        const auto& entry=states_[owner.slot];
        if (!entry || entry->owner!=owner || entry->state.life!=bound->life) return {};
        return entry->state;
    }

    template<class Backend>
    PipelineResult Fire(const ParticipantRef& authenticated_sender,const ShotIntent& intent,
                        uint64_t now_ms,Backend&& backend) {
        if (executing_) return {PipelineStatus::Busy,{}};
        const auto source=bindings_.Resolve(authenticated_sender);
        if (!source) return {PipelineStatus::InvalidParticipant,{}};
        if (source->life!=intent.expected_life) return {PipelineStatus::StaleLife,{}};
        // A clock regression is an authority invariant failure, not a client
        // refusal: it changes neither resources nor the consumed sequence.
        if (has_clock_ && now_ms<last_now_ms_) return {PipelineStatus::ClockRegressed,{}};
        const auto previous=Inspect(authenticated_sender);
        if (!intent.sequence || (previous && intent.sequence<=previous->last_attempt))
            return {PipelineStatus::InvalidSequence,{}};
        auto& state=Ensure(authenticated_sender,source->life);
        state.last_attempt=intent.sequence;
        has_clock_=true;
        last_now_ms_=now_ms;
        if (source->health<=0) return {PipelineStatus::Dead,{}};
        if (!state.equipped) return {PipelineStatus::NoWeapon,{}};
        if (!state.has_pose || !ValidPose(state.pose) || state.pose.accepted_ms>now_ms)
            return {PipelineStatus::InvalidPose,{}};
        if (now_ms-state.pose.accepted_ms>state.profile.max_pose_age_ms)
            return {PipelineStatus::StalePose,{}};
        if (!state.ammo) return {PipelineStatus::NoAmmo,{}};
        // Subtraction avoids overflow at UINT64_MAX. last_fire is in the same
        // globally monotonic clock domain, including after equipment changes.
        if (state.has_fired && now_ms-state.last_fire_ms<state.cooldown_ms)
            return {PipelineStatus::Cooldown,{}};
        --state.ammo;
        state.has_fired=true;
        state.last_fire_ms=now_ms;
        state.cooldown_ms=state.profile.interval_ms;
        const ShotQuery query{source->life,intent.sequence,state.profile.weapon,
                              state.pose.origin,state.pose.direction,state.profile.max_distance};
        const float damage=state.profile.damage;
        struct Guard {
            bool& active;
            explicit Guard(bool& flag) : active(flag) { active=true; }
            ~Guard() { active=false; }
        } guard(executing_);
        std::optional<Contact> contact;
        try { contact=std::forward<Backend>(backend)(query); }
        catch (...) { return {PipelineStatus::BackendFailure,{}}; }
        if (!contact) return {PipelineStatus::BackendFailure,{}};
        if (!ValidContact(*contact,query.max_distance)) return {PipelineStatus::InvalidContact,{}};
        const ResolvedShot resolved{query.source,query.sequence,contact->impact,contact->target,
                                   contact->impact==Impact::Hit ? damage : 0};
        // Recheck channel/life/target at commit if a backend invalidated an
        // owner. Backend reentry into pipeline mutators is rejected by Guard.
        return {PipelineStatus::Committed,bindings_.ApplyResolvedShot(authenticated_sender,resolved)};
    }

private:
    struct Entry { ParticipantRef owner; FireState state; };
    bool Current(const ParticipantRef& owner,LifeRef life) const {
        const auto source=bindings_.Resolve(owner);
        return source && source->life==life;
    }
    FireState& Ensure(const ParticipantRef& owner,LifeRef life) {
        auto& entry=states_[owner.slot];
        if (!entry || entry->owner!=owner || entry->state.life!=life) {
            FireState state;
            state.life=life;
            entry=Entry{owner,state};
        }
        return entry->state;
    }
    static bool ValidProfile(const WeaponProfile& profile) {
        return profile.weapon && profile.interval_ms && profile.max_pose_age_ms &&
               std::isfinite(profile.damage) && profile.damage>0 &&
               std::isfinite(profile.max_distance) && profile.max_distance>0;
    }
    static bool ValidPose(const AcceptedPose& pose) {
        float norm=0;
        for (size_t i=0;i<3;++i) {
            if (!std::isfinite(pose.origin[i]) || !std::isfinite(pose.direction[i])) return false;
            norm+=pose.direction[i]*pose.direction[i];
        }
        return std::isfinite(norm) && std::fabs(norm-1)<=.001f;
    }
    static bool ValidContact(const Contact& contact,float maximum) {
        if (!std::isfinite(contact.distance)) return false;
        if (contact.impact==Impact::Miss) return !contact.target && contact.distance==0;
        if (contact.distance<=0 || contact.distance>maximum) return false;
        if (contact.impact==Impact::Blocked) return !contact.target;
        return contact.impact==Impact::Hit && bool(contact.target);
    }
    Bindings& bindings_;
    std::array<std::optional<Entry>,kClientCapacity> states_{};
    bool executing_=false,has_clock_=false;
    uint64_t last_now_ms_=0;
};
}
