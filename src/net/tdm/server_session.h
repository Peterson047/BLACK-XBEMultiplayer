#pragma once

#include "net/tdm/gameplay_wire.h"
#include "net/tdm/match_rules.h"
#include "net/tdm/arsenal.h"

namespace net::tdm {

// Authority-thread session. Transport tokens are internal, never wire-selected.
// The transport supplies verified principals and never reuses allocated tokens.
// TLS completion may reorder those tokens; delivery is ordered within a channel.
// Equipment and accepted poses are supplied by game authority, not this protocol.
class ServerSession {
public:
    struct Result {
        std::optional<gameplay::Encoded> reply;
        bool close=false;
        // In-process diagnostic: wire Blocked may mean a match rule refusal,
        // not a geometric obstruction. The unchanged codec has no reason field.
        bool rule_blocked=false;
    };
    explicit ServerSession(ServerRunId run,bool competitive=true):run_(run),participants_(run),bindings_(participants_),shots_(bindings_),match_(participants_),competitive_(competitive),arsenal_(bindings_,Seed(run)) {}
    ServerSession(const ServerSession&)=delete;
    ServerSession& operator=(const ServerSession&)=delete;

    bool Connected(uint64_t token,PrincipalId principal,uint64_t now_ms) {
        if (!token || Find(token) || !principal.Valid() || !run_.Valid()) return false;
        for (auto& channel:channels_) if (!channel) {
            channel=Channel{token,principal,now_ms,{}};return true;
        }
        return false;
    }
    bool Disconnected(uint64_t token) {
        for (auto& channel:channels_) if (channel && channel->token==token) {
            if (channel->owner) {
                if(competitive_)match_.Leave(*channel->owner,last_now_);
                bindings_.Unbind(*channel->owner);participants_.Remove(*channel->owner);
                mappings_[channel->owner->slot].reset();
                if(competitive_)Reconcile();
                Bump();
            }
            channel.reset();return true;
        }
        return false;
    }
    std::optional<ParticipantRef> Owner(uint64_t token) const {
        const auto channel=Find(token);return channel?channel->owner:std::nullopt;
    }
    bool HelloExpired(uint64_t token,uint64_t now_ms) const {
        const auto channel=Find(token);
        return channel && !channel->owner && now_ms>=channel->opened_ms && now_ms-channel->opened_ms>=3000;
    }
    bool Competitive()const{return competitive_;}
    match::View MatchSnapshot()const{return match_.Snapshot();}
    bool Tick(uint64_t now_ms) {
        if(arsenal_busy_)return false;
        if(competitive_) {
            if(!match_.Tick(now_ms))return false;
            last_now_=now_ms;
            if(!Reconcile())return false;
        }else if(now_ms>last_now_)last_now_=now_ms;
        return true;
    }
    bool RequestTeam(const ParticipantRef& owner,combat::Team team,uint64_t now_ms) {
        if(!competitive_||!Tick(now_ms)||!match_.RequestTeam(owner,team,now_ms))return false;
        Bump();return Reconcile();
    }
    // Trusted authority callers must check AdminPolicy before these operations.
    bool StageRules(match::Rules rules) {
        if(!competitive_||!match_.StageRules(rules))return false;
        Bump();return true;
    }
    bool AdminReset(uint64_t now_ms) {
        if(!competitive_||!Tick(now_ms)||!match_.AdminReset(now_ms))return false;
        Bump();return Reconcile();
    }
    const Participants& Registry() const {return participants_;}
    enum class ArsenalAction {Select,Reload,Fire,Melee,Throw};
    bool ConfigureArsenal(std::span<const arsenal::WeaponSpec> specs,arsenal::MeleeSpec melee,arsenal::GrenadeSpec grenade) {
        return arsenal_.Configure(specs,melee,grenade);
    }
    bool GrantArsenal(const ParticipantRef& owner,uint64_t now,uint32_t selection_ms,uint32_t grenades) {
        const auto state=State(owner);return state&&arsenal_.GrantLife(owner,state->life,now,selection_ms,grenades);
    }
    bool SetArsenalPose(const ParticipantRef& owner,const combat::AcceptedPose& pose) {
        const auto state=State(owner);return state&&arsenal_.SetAcceptedPose(owner,state->life,pose);
    }
    std::optional<arsenal::Inventory> Inventory(const ParticipantRef& owner)const{return arsenal_.Inspect(owner);}
    arsenal::Effects Act(const ParticipantRef& owner,arsenal::Intent intent,ArsenalAction action,uint32_t weapon,
                         uint64_t now,const arsenal::Backend& backend) {
        arsenal::Effects result;
        if(arsenal_busy_||!Tick(now)){result.status=arsenal::Status::Busy;return result;}
        const auto source=State(owner);if(!source){result.status=arsenal::Status::InvalidOwner;return result;}
        if(source->life!=intent.expected_life){result.status=arsenal::Status::StaleLife;return result;}
        const auto token=competitive_?match_.Token(owner):std::nullopt;
        const bool attack=action==ArsenalAction::Fire||action==ArsenalAction::Melee||action==ArsenalAction::Throw;
        if(attack&&competitive_&&(!token||!match_.CanLaunchEffect(*token,now))){result.status=arsenal::Status::RuleBlocked;return result;}
        struct Guard {bool& flag;explicit Guard(bool& value):flag(value){flag=true;}~Guard(){flag=false;}} guard(arsenal_busy_);
        switch(action){
        case ArsenalAction::Select:result.status=arsenal_.Select(owner,intent,weapon,now);break;
        case ArsenalAction::Reload:result.status=arsenal_.Reload(owner,intent,now);break;
        case ArsenalAction::Fire:result=arsenal_.Fire(owner,intent,now,backend);break;
        case ArsenalAction::Melee:result=arsenal_.Melee(owner,intent,now,backend);break;
        case ArsenalAction::Throw:
            result=arsenal_.Throw(owner,intent,now);
            if(result.status==arsenal::Status::Committed)for(auto& entry:launches_)if(!entry){
                entry=Launch{result.action,match_.Snapshot().epoch,owner,source->life,source->team};break;
            }
            break;
        }
        if(action==ArsenalAction::Fire||action==ArsenalAction::Melee)CommitEffects(result,now,false,match_.Snapshot().epoch);
        Bump();return result;
    }
    const auto& LastArsenalEffects()const{return last_arsenal_effects_;}
    bool TickArsenal(uint64_t now,const arsenal::Backend& backend) {
        if(arsenal_busy_||!Tick(now))return false;
        arsenal_busy_=true;
        const auto effects=arsenal_.Tick(now,backend);last_arsenal_effects_=effects;
        for(const auto& result:effects)if(result){
            for(auto& launch:launches_)if(launch&&launch->action==result->action){
                if(launch->epoch==match_.Snapshot().epoch){
                    bool valid=true;
                    for(const auto& damage:result->damage)if(damage&&(damage->attacker!=launch->owner||damage->source_life!=launch->life||damage->source_team!=launch->team||damage->cause!=arsenal::Cause::Grenade))valid=false;
                    if(valid)CommitEffects(*result,now,true,launch->epoch);
                }
                launch.reset();break;
            }
        }
        arsenal_busy_=false;return true;
    }
    size_t Size() const {return participants_.Size();}
    std::optional<combat::State> State(const ParticipantRef& owner) const {return bindings_.Resolve(owner);}
    bool Equip(const ParticipantRef& owner,const combat::WeaponProfile& profile,uint32_t ammo) {
        const auto state=State(owner);
        if (!state || !shots_.Equip(owner,state->life,profile,ammo)) return false;
        Bump();return true;
    }
    bool SetAcceptedPose(const ParticipantRef& owner,const combat::AcceptedPose& pose) {
        const auto state=State(owner);
        if (!state || !shots_.SetAcceptedPose(owner,state->life,pose)) return false;
        if(arsenal_.Inspect(owner))arsenal_.SetAcceptedPose(owner,state->life,pose);
        Bump();return true;
    }
    gameplay::SnapshotState Snapshot() const {
        gameplay::SnapshotState result;result.run=run_;result.map_epoch=map_epoch_;result.revision=revision_;
        for (const auto& bound:bindings_.Snapshot()) if (bound) {
            gameplay::SnapshotEntry entry;entry.owner=bound->owner;entry.life=bound->entity.life;
            entry.team=bound->entity.team;entry.health=bound->entity.health;
            if (const auto fire=shots_.Inspect(bound->owner)) {
                entry.ammo=fire->ammo;entry.has_pose=fire->has_pose;
                if (entry.has_pose) {entry.origin=fire->pose.origin;entry.direction=fire->pose.direction;}
            }
            if(const auto inventory=arsenal_.Inspect(bound->owner))entry.ammo=inventory->magazine;
            result.entries[entry.owner.slot]=entry;
        }
        return result;
    }
    // Retire all lives while keeping authenticated identities and team choices.
    // Caller announces fresh Assignment states after restoring native bodies.
    // Counter exhaustion fails closed; reset is not transactional in that case.
    bool ResetMap() {
        if(arsenal_busy_)return false;
        if (map_epoch_==std::numeric_limits<uint64_t>::max()) return false;
        if(competitive_) {
            if(!match_.AdminReset(last_now_))return false;
            ++map_epoch_;Bump();return Reconcile();
        }
        arsenal_.ResetMap();launches_={};
        const auto previous=bindings_.Snapshot();bindings_.ResetMap();++map_epoch_;
        for (const auto& bound:previous) if (bound) {
            if (!bindings_.SpawnBinding(bound->owner,bound->entity.team,bound->entity.max_health)) return false;
        }
        Bump();return true;
    }
    std::optional<gameplay::Assigned> Assignment(uint64_t token) const {
        const auto owner=Owner(token);if (!owner) return {};
        const auto state=State(*owner);if (!state) return {};
        return gameplay::Assigned{*owner,state->life,state->team};
    }
    template<class Backend>
    Result Receive(uint64_t token,const gameplay::Frame& frame,uint64_t now_ms,Backend&& backend) {
        if(!Tick(now_ms))return {{},true};
        auto channel=Find(token);if (!channel) return {{},true};
        if (!gameplay::ClientCanSend(frame.kind)) return Close(token);
        if (!channel->owner) {
            if (HelloExpired(token,now_ms)) return Close(token);
            if (frame.kind!=gameplay::Kind::Hello || !gameplay::CompatibleHello(frame.Payload())) return Refuse(token,1);
            const auto admission=participants_.AdmitVerified(channel->principal);
            if (!admission.ref) return Refuse(token,admission.status==AdmissionStatus::Full?2:3);
            channel->owner=*admission.ref;
            combat::Team team=ChooseTeam();
            if(competitive_) {
                const auto player=match_.Join(*channel->owner,{},now_ms);
                if(!player)return Refuse(token,3);
                team=player->team;
                if(!Reconcile())return Refuse(token,3);
            }
            const auto state=bindings_.Resolve(*channel->owner);
            const auto life=competitive_?(state?std::optional{state->life}:std::nullopt):bindings_.SpawnBinding(*channel->owner,team,100);
            if (!life) return Refuse(token,3);
            Bump();
            const auto payload=gameplay::EncodeAssigned({*channel->owner,*life,team});
            return {gameplay::Encode(gameplay::Kind::Assigned,*payload),false};
        }
        switch (frame.kind) {
        case gameplay::Kind::Ping:return {gameplay::Encode(gameplay::Kind::Pong,frame.Payload()),false};
        case gameplay::Kind::StateRequest: {
            if (frame.payload[0]) return Close(token);
            const auto payload=gameplay::EncodeSnapshot(Snapshot());
            if (!payload) return Close(token);
            return {gameplay::Encode(gameplay::Kind::Snapshot,*payload),false};
        }
        case gameplay::Kind::Shot: {
            const auto intent=gameplay::DecodeShot(frame.Payload());
            if (!intent) return Close(token);
            const auto owner=*channel->owner;
            bool rule_blocked=false;
            std::optional<match::LifeToken> killed_target;
            const auto source_token=competitive_?match_.Token(owner):std::nullopt;
            const auto result=shots_.Fire(owner,*intent,now_ms,[&](const combat::ShotQuery& query)->std::optional<combat::Contact> {
                auto contact=backend(query);
                if(!competitive_||!contact||contact->impact!=combat::Impact::Hit||!contact->target)return contact;
                const auto target=MappedLife(*contact->target);
                if(!target||!source_token)return contact; // Bindings rejects stale/unowned targets.
                const auto a=match_.Resolve(source_token->owner),b=match_.Resolve(target->owner);
                // Preserve the explicit core FriendlyFire outcome during play.
                if(a&&b&&a->team==b->team&&match_.Snapshot().phase==match::Phase::Playing)return contact;
                if(!match_.CanDamage(*source_token,*target,now_ms)) {
                    rule_blocked=true;
                    return combat::Contact{combat::Impact::Blocked,{},contact->distance};
                }
                killed_target=*target;return contact;
            });
            if(competitive_&&result.outcome&&result.outcome->binding==combat::BindingStatus::Resolved&&
               result.outcome->combat==combat::ShotStatus::Killed&&source_token&&killed_target) {
                const auto death=match_.Death(*killed_target,*source_token,now_ms);
                if(death!=match::DeathStatus::Recorded)return Close(token); // Authority invariant failed closed.
                if(!Reconcile())return Close(token);
            }
            gameplay::Reply reply;reply.sequence=intent->sequence;reply.status=result.status;
            if (result.outcome) {reply.binding=result.outcome->binding;reply.combat=result.outcome->combat;}
            if (const auto state=shots_.Inspect(owner)) reply.ammo=state->ammo;
            Bump();const auto payload=gameplay::EncodeReply(reply);
            if (!payload) return Close(token);
            return {gameplay::Encode(gameplay::Kind::ShotReply,*payload),false,rule_blocked};
        }
        default:return Close(token);
        }
    }
private:
    static uint64_t Seed(const ServerRunId& run){uint64_t seed=0;for(size_t i=0;i<8;++i)seed|=uint64_t(run.bytes[i])<<(i*8);return seed;}
    void CommitEffects(const arsenal::Effects& result,uint64_t now,bool launched,uint64_t epoch) {
        if(result.status!=arsenal::Status::Committed||epoch!=match_.Snapshot().epoch)return;
        for(const auto& damage:result.damage)if(damage){
            const auto& event=*damage;
            if(event.action!=result.action||!std::isfinite(event.amount)||event.amount<=0)continue;
            const auto target=State(event.target);
            if(!target||target->life!=event.target_life||target->health<=0)continue;
            const bool self=event.attacker==event.target&&event.source_life==event.target_life;
            if(event.self!=self||(self&&event.cause!=arsenal::Cause::Grenade))continue;
            if(!self&&target->team==event.source_team)continue;
            const auto target_token=competitive_?match_.Token(event.target):std::nullopt;
            std::optional<match::LifeToken> source_token;
            if(competitive_){
                if(!target_token||!match_.CanReceiveEffect(*target_token,now))continue;
                if(!launched){
                    const auto source=State(event.attacker);source_token=match_.Token(event.attacker);
                    if(!source||source->life!=event.source_life||!source_token||!match_.CanDamage(*source_token,*target_token,now))continue;
                }
            }
            const auto applied=bindings_.ApplyEffectDamage(event.target,event.target_life,event.amount,event.source_team,self);
            if(applied.combat==combat::ShotStatus::Killed&&competitive_&&target_token){
                const auto death=launched?match_.EffectDeath(*target_token,event.attacker,event.source_team,self,now):match_.Death(*target_token,source_token,now);
                if(death!=match::DeathStatus::Recorded)continue;
            }
            Bump();
        }
        if(competitive_)Reconcile();
    }
    struct Mapping {match::LifeToken token;combat::LifeRef life;};
    std::optional<match::LifeToken> MappedLife(combat::LifeRef life)const {
        for(const auto& mapping:mappings_)if(mapping&&mapping->life==life) {
            const auto current=match_.Token(mapping->token.owner);
            if(current&&*current==mapping->token)return current;
        }
        return {};
    }
    bool Reconcile() {
        const auto epoch=match_.Snapshot().epoch;
        if(arsenal_epoch_!=epoch){if(!arsenal_.ResetMap())return false;launches_={};arsenal_epoch_=epoch;}
        bool changed=false;
        const auto view=match_.Snapshot();
        for(size_t slot=0;slot<kClientCapacity;++slot) {
            const auto& player=view.players[slot];auto& mapping=mappings_[slot];
            if(!player) {
                if(mapping){bindings_.Unbind(mapping->token.owner);mapping.reset();changed=true;}
                continue;
            }
            const auto token=match_.Token(player->owner);if(!token)return false;
            const auto state=bindings_.Resolve(player->owner);
            if(mapping&&mapping->token==*token&&state&&state->life==mapping->life&&state->team==player->team)continue;
            // A dead binding remains dead through an epoch transition. It
            // cannot fire; its next real respawn installs a fresh entity ID.
            if(!player->alive&&state&&state->health==0&&state->team==player->team) {
                mapping=Mapping{*token,state->life};changed=true;continue;
            }
            bindings_.Unbind(player->owner);
            const auto life=bindings_.SpawnBinding(player->owner,player->team,100);
            if(!life)return false;
            mapping=Mapping{*token,*life};changed=true;
        }
        if(changed)Bump();return true;
    }
    struct Channel {uint64_t token;PrincipalId principal;uint64_t opened_ms;std::optional<ParticipantRef> owner;};
    Channel* Find(uint64_t token) {for(auto& c:channels_)if(c&&c->token==token)return &*c;return nullptr;}
    const Channel* Find(uint64_t token) const {for(const auto& c:channels_)if(c&&c->token==token)return &*c;return nullptr;}
    Result Close(uint64_t token) {Disconnected(token);return {{},true};}
    Result Refuse(uint64_t token,uint8_t code) {
        const std::array<uint8_t,1> payload{code};auto reply=gameplay::Encode(gameplay::Kind::Refused,payload);
        Disconnected(token);return {reply,true};
    }
    combat::Team ChooseTeam() const {
        size_t black=0,wave=0;
        for (const auto& bound:bindings_.Snapshot()) if (bound) {
            if (bound->entity.team==combat::Team::BlackOps) ++black;else ++wave;
        }
        return black<=wave?combat::Team::BlackOps:combat::Team::SeventhWave;
    }
    void Bump() {if(revision_!=std::numeric_limits<uint64_t>::max())++revision_;}
    const ServerRunId run_;
    Participants participants_;
    combat::Bindings bindings_;
    combat::ShotPipeline shots_;
    match::Match match_;
    const bool competitive_;
    arsenal::Arsenal arsenal_;
    struct Launch {uint64_t action,epoch;ParticipantRef owner;combat::LifeRef life;combat::Team team;};
    std::array<std::optional<Launch>,32> launches_{};
    uint64_t arsenal_epoch_=1;
    bool arsenal_busy_=false;
    std::array<std::optional<arsenal::Effects>,32> last_arsenal_effects_{};
    std::array<std::optional<Mapping>,kClientCapacity> mappings_{};
    uint64_t last_now_=0;
    std::array<std::optional<Channel>,10> channels_{};
    uint64_t map_epoch_=1,revision_=1;
};
}
