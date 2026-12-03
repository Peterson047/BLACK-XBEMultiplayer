#pragma once
#include "net/tdm/combat_authority.h"

namespace net::tdm::match {
using Team=combat::Team;
struct Rules {
    uint64_t duration_ms=600000;
    uint32_t kill_limit=50;
    bool operator==(const Rules&) const=default;
};
enum class Phase {Waiting,Countdown,Playing,Finished};
enum class EndReason {None,Time,KillLimit,Exhausted};
enum class Winner {None,BlackOps,SeventhWave,Draw};
struct LifeToken {
    uint64_t epoch=0;
    ParticipantRef owner;
    uint64_t generation=0;
    bool operator==(const LifeToken&) const=default;
};
struct Player {
    ParticipantRef owner;
    PrincipalId principal;
    Team team=Team::BlackOps;
    uint32_t kills=0,deaths=0;
    uint64_t generation=1;
    bool alive=true;
    uint64_t died_ms=0,spawned_ms=0;
    std::optional<Team> requested_team;
};
struct View {
    Phase phase=Phase::Waiting;
    uint64_t epoch=1,started_ms=0,countdown_ms=0;
    Rules active,pending;
    std::array<uint32_t,2> score{};
    Winner winner=Winner::None;
    EndReason reason=EndReason::None;
    std::array<std::optional<Player>,kClientCapacity> players{};
    std::optional<ParticipantRef> balance_candidate;
};
enum class DeathStatus {Recorded,ClockRegressed,StaleLife,AlreadyDead,NotPlaying,InvalidShooter,FriendlyFire,Protected};

// Authority-thread rules only. Participants and this owner persist across map
// resets. Admin authorization, actual damage, safe spawn placement and native
// body/inventory restoration belong to callers. No movement restrictions are
// imposed during Waiting. Death commits are serialized; exact time deadline
// precedes death, and the first committed limit kill freezes the result.
class Match {
public:
    explicit Match(const Participants& participants):participants_(participants){}
    Match(Participants&&)=delete;Match(const Participants&&)=delete;
    Match(const Match&)=delete;Match& operator=(const Match&)=delete;
    Match(Match&&)=delete;Match& operator=(Match&&)=delete;
    View Snapshot() const {
        View result=view_;
        for(auto& entry:result.players)if(entry&&!participants_.Resolve(entry->owner))entry.reset();
        return result;
    }
    std::optional<Player> Resolve(const ParticipantRef& owner) const {
        if(!participants_.Resolve(owner))return {};
        const auto& entry=view_.players[owner.slot];
        return entry&&entry->owner==owner?entry:std::nullopt;
    }
    std::optional<LifeToken> Token(const ParticipantRef& owner) const {
        const auto player=Resolve(owner);if(!player)return {};
        return LifeToken{view_.epoch,owner,player->generation};
    }
    bool StageRules(Rules rules) {
        if(!rules.duration_ms||!rules.kill_limit)return false;
        view_.pending=rules;return true;
    }
    std::optional<Player> Join(const ParticipantRef& owner,std::optional<Team> desired,uint64_t now) {
        if(!Tick(now)||!participants_.Resolve(owner)||(desired&&!ValidTeam(*desired)))return {};
        auto& entry=view_.players[owner.slot];if(entry)return {};
        const auto counts=Counts();Team team=desired.value_or(counts[0]<=counts[1]?Team::BlackOps:Team::SeventhWave);
        if(!CanJoin(team))team=Other(team);
        if(!CanJoin(team))return {};
        entry=Player{owner,participants_.Resolve(owner)->principal,team,0,0,1,true,0,now,{}};
        // A new arrival is replacement; balanced occupancy cancels the old
        // departure watch, including the usual allowable difference of one.
        const auto after=Counts();if(Gap(after)<=1)ClearBalance();else if(watching_departure_)Departure(now);
        Membership(now);return entry;
    }
    bool Leave(const ParticipantRef& owner,uint64_t now) {
        if(!Clock(now)||!owner.Valid())return false;
        auto& entry=view_.players[owner.slot];if(!entry||entry->owner!=owner)return false;
        entry.reset();Departure(now);Membership(now);return true;
    }
    bool Tick(uint64_t now) {
        if(!Clock(now))return false;
        bool departed=false;
        for(auto& entry:view_.players)if(entry&&!participants_.Resolve(entry->owner)){entry.reset();departed=true;}
        if(departed)Departure(now);
        Membership(now);
        if(view_.phase==Phase::Countdown && now-view_.countdown_ms>=5000) {
            const uint64_t start=view_.countdown_ms+5000; // Subtraction above proves no overflow.
            Begin(start);
        }
        if(view_.phase==Phase::Playing && now-view_.started_ms>=view_.active.duration_ms)Finish(EndReason::Time);
        SelectBalance(now);
        if(view_.phase!=Phase::Finished)for(auto& entry:view_.players)
            if(entry&&!entry->alive&&now-entry->died_ms>=3000) {
                SelectBalance(now);
                if(view_.balance_candidate&&*view_.balance_candidate==entry->owner) {
                    const auto counts=Counts();const Team smaller=counts[0]<counts[1]?Team::BlackOps:Team::SeventhWave;
                    if(AutomaticAllowed(now)&&CanSwitch(*entry,smaller)) {
                        entry->team=smaller;entry->requested_team.reset();ClearBalance();
                    }
                }
                if(entry->requested_team) {
                    if(CanSwitch(*entry,*entry->requested_team))entry->team=*entry->requested_team;
                    entry->requested_team.reset();
                }
                if(entry->generation==std::numeric_limits<uint64_t>::max()){Finish(EndReason::Exhausted);return true;}
                ++entry->generation;entry->alive=true;entry->spawned_ms=now;
            }
        Membership(now);
        return true;
    }
    // Called only after permission was checked by the server Admin policy.
    bool AdminReset(uint64_t now) {
        if(!Tick(now))return false;
        if(Minimum())return Begin(now);
        if(!Invalidate())return false;
        view_.phase=Phase::Waiting;view_.active=view_.pending;ClearRound(now);return true;
    }
    bool RequestTeam(const ParticipantRef& owner,Team destination,uint64_t now) {
        if(!Tick(now)||!ValidTeam(destination))return false;
        const auto player=Resolve(owner);if(!player)return false;
        auto& entry=*view_.players[owner.slot];
        if(destination==entry.team){entry.requested_team.reset();return true;}
        if(!CanSwitch(entry,destination))return false;
        entry.requested_team=destination;return true;
    }
    bool CanDamage(const LifeToken& source,const LifeToken& target,uint64_t now) const {
        if(has_clock_&&now<last_now_)return false;
        const auto a=Current(source),b=Current(target);
        return view_.phase==Phase::Playing && now>=view_.started_ms && now-view_.started_ms<view_.active.duration_ms &&
            a&&b&&a->alive&&b->alive&&source.owner!=target.owner&&a->team!=b->team&&
            now>=a->spawned_ms&&now-a->spawned_ms>=2000&&now>=b->spawned_ms&&now-b->spawned_ms>=2000;
    }
    bool CanReceiveEffect(const LifeToken& target,uint64_t now)const {
        if(has_clock_&&now<last_now_)return false;
        const auto victim=Current(target);
        return view_.phase==Phase::Playing&&now>=view_.started_ms&&now-view_.started_ms<view_.active.duration_ms&&
            victim&&victim->alive&&now>=victim->spawned_ms&&now-victim->spawned_ms>=2000;
    }
    bool CanLaunchEffect(const LifeToken& source,uint64_t now)const {return CanReceiveEffect(source,now);}
    // Only the session's launch ledger may call this for a resolved grenade.
    // Captured team belongs to the throw, even if the owner later respawns.
    DeathStatus EffectDeath(const LifeToken& target,const ParticipantRef& source,Team captured_team,bool self,uint64_t now) {
        if(!Tick(now))return DeathStatus::ClockRegressed;
        const auto victim=Current(target);if(!victim)return DeathStatus::StaleLife;
        if(!victim->alive)return DeathStatus::AlreadyDead;
        if(!CanReceiveEffect(target,now))return DeathStatus::Protected;
        if(!ValidTeam(captured_team)||self!=(source==target.owner))return DeathStatus::InvalidShooter;
        if(!self&&victim->team==captured_team)return DeathStatus::FriendlyFire;
        auto& dead=*view_.players[target.owner.slot];dead.alive=false;dead.died_ms=now;Increment(dead.deaths);
        if(!self){
            Increment(view_.score[Index(captured_team)]);
            if(const auto killer=Resolve(source);killer)Increment(view_.players[source.slot]->kills);
            if(view_.score[Index(captured_team)]>=view_.active.kill_limit)Finish(EndReason::KillLimit);
        }
        return DeathStatus::Recorded;
    }
    DeathStatus Death(const LifeToken& target,std::optional<LifeToken> source,uint64_t now) {
        if(!Tick(now))return DeathStatus::ClockRegressed;
        const auto victim=Current(target);if(!victim)return DeathStatus::StaleLife;
        if(!victim->alive)return DeathStatus::AlreadyDead;
        if(view_.phase==Phase::Finished)return DeathStatus::NotPlaying;
        const bool suicide=source&&source->owner==target.owner;
        if(source&&!Current(*source))return DeathStatus::InvalidShooter;
        if(source&&!suicide) {
            const auto shooter=Current(*source);
            if(!shooter->alive)return DeathStatus::InvalidShooter;
            if(view_.phase!=Phase::Playing)return DeathStatus::NotPlaying;
            if(shooter->team==victim->team)return DeathStatus::FriendlyFire;
            if(!CanDamage(*source,target,now))return DeathStatus::Protected;
        }
        auto& dead=*view_.players[target.owner.slot];dead.alive=false;dead.died_ms=now;
        if(view_.phase==Phase::Playing) {
            Increment(dead.deaths);
            if(source&&!suicide) {
                auto& killer=*view_.players[source->owner.slot];Increment(killer.kills);Increment(view_.score[Index(killer.team)]);
                if(view_.score[Index(killer.team)]>=view_.active.kill_limit)Finish(EndReason::KillLimit);
            }
        }
        SelectBalance(now);return DeathStatus::Recorded;
    }
private:
    static bool ValidTeam(Team team){return team==Team::BlackOps||team==Team::SeventhWave;}
    static size_t Index(Team team){return team==Team::BlackOps?0:1;}
    static Team Other(Team team){return team==Team::BlackOps?Team::SeventhWave:Team::BlackOps;}
    static unsigned Gap(const std::array<unsigned,2>& counts){return counts[0]>counts[1]?counts[0]-counts[1]:counts[1]-counts[0];}
    static void Increment(uint32_t& value){if(value!=std::numeric_limits<uint32_t>::max())++value;}
    bool Clock(uint64_t now){if(has_clock_&&now<last_now_)return false;has_clock_=true;last_now_=now;return true;}
    std::array<unsigned,2> Counts() const {
        std::array<unsigned,2> counts{};for(const auto& entry:view_.players)if(entry)++counts[Index(entry->team)];return counts;
    }
    bool Minimum()const{const auto counts=Counts();return counts[0]&&counts[1];}
    bool CanJoin(Team team)const {
        auto counts=Counts();const auto before=counts;if(counts[Index(team)]>=4)return false;++counts[Index(team)];
        return Gap(before)<=1?Gap(counts)<=1:Gap(counts)<Gap(before);
    }
    bool CanSwitch(const Player& player,Team team)const {
        if(!ValidTeam(team))return false;if(team==player.team)return true;
        auto counts=Counts();const auto before=counts;if(counts[Index(team)]>=4)return false;
        --counts[Index(player.team)];++counts[Index(team)];return Gap(before)<=1?Gap(counts)<=1:Gap(counts)<Gap(before);
    }
    std::optional<Player> Current(const LifeToken& token)const {
        if(token.epoch!=view_.epoch)return {};const auto player=Resolve(token.owner);
        return player&&player->generation==token.generation?player:std::nullopt;
    }
    bool Invalidate(){if(view_.epoch==std::numeric_limits<uint64_t>::max()){Finish(EndReason::Exhausted);return false;}++view_.epoch;return true;}
    void ClearBalance(){watching_departure_=false;view_.balance_candidate.reset();}
    void ClearRound(uint64_t now) {
        view_.score={};view_.winner=Winner::None;view_.reason=EndReason::None;view_.started_ms=0;view_.countdown_ms=0;ClearBalance();
        for(auto& entry:view_.players)if(entry) {
            entry->kills=entry->deaths=0;entry->alive=true;entry->spawned_ms=now;entry->requested_team.reset();
        }
    }
    bool Begin(uint64_t now) {
        for(const auto& entry:view_.players)if(entry&&entry->generation==std::numeric_limits<uint64_t>::max()){Finish(EndReason::Exhausted);return false;}
        if(!Invalidate())return false;
        view_.active=view_.pending;ClearRound(now);for(auto& entry:view_.players)if(entry)++entry->generation;
        view_.phase=Phase::Playing;view_.started_ms=now;return true;
    }
    void Finish(EndReason reason) {
        view_.phase=Phase::Finished;view_.reason=reason;ClearBalance();
        view_.winner=reason==EndReason::Exhausted?Winner::None:view_.score[0]>view_.score[1]?Winner::BlackOps:view_.score[1]>view_.score[0]?Winner::SeventhWave:Winner::Draw;
        for(auto& entry:view_.players)if(entry)entry->requested_team.reset();
    }
    void Membership(uint64_t now) {
        if(!Minimum()) {
            if(view_.phase!=Phase::Waiting){if(!Invalidate())return;view_.phase=Phase::Waiting;ClearBalance();}
        }else if(view_.phase==Phase::Waiting){view_.phase=Phase::Countdown;view_.countdown_ms=now;}
    }
    void Departure(uint64_t now){watching_departure_=true;departure_ms_=now;view_.balance_candidate.reset();}
    bool AutomaticAllowed(uint64_t now)const {
        if(!watching_departure_||view_.phase!=Phase::Playing||now<departure_ms_||now-departure_ms_<=120000)return false;
        const auto counts=Counts();if(counts[0]==counts[1]||!counts[0]||!counts[1])return false;
        const size_t smaller=counts[0]<counts[1]?0:1;return view_.score[smaller]<view_.score[1-smaller]&&counts[smaller]<4;
    }
    void SelectBalance(uint64_t now) {
        view_.balance_candidate.reset();if(!AutomaticAllowed(now))return;
        const auto counts=Counts();const Team larger=counts[0]>counts[1]?Team::BlackOps:Team::SeventhWave;
        const Player* strongest=nullptr;
        for(const auto& entry:view_.players)if(entry&&entry->team==larger) {
            if(!strongest||entry->kills>strongest->kills||
               (entry->kills==strongest->kills&&(entry->deaths<strongest->deaths||
               (entry->deaths==strongest->deaths&&entry->principal.bytes<strongest->principal.bytes))))strongest=&*entry;
        }
        if(strongest)view_.balance_candidate=strongest->owner;
    }
    const Participants& participants_;
    View view_;
    bool has_clock_=false,watching_departure_=false;
    uint64_t last_now_=0,departure_ms_=0;
};
}
