#pragma once

#include "net/tdm/combat_binding.h"
#include "net/tdm/shot_pipeline.h"
#include <functional>
#include <span>
#include <utility>

namespace net::tdm::arsenal {
using Vec3=std::array<float,3>;
using combat::LifeRef;
using combat::Team;

// Verified GlobData/MainUK identities, not invented balance presets. M240 has
// no verified native identity and is deliberately absent from this catalogue.
struct Identity {uint32_t id,key_a,key_b;const char* name;};
inline constexpr Identity kIdentities[]={
    {1,0x182C0000,0x544614B7,"DC3 Elite"},{2,0xBC278000,0x5446151E,"SPAS 12"},
    {3,0xB8230000,0x54461524,"Walther 2000"},{4,0x80DB8000,0x54461523,"Uzi"},
    {5,0xD7970000,0x5446127A,"G36C"},{6,0x97C60000,0x54461272,"AK 47"},
    {7,0x37A78000,0x54461500,"RPG"},{8,0xA0940000,0x5446135E,"M203"},
    {9,0x31830000,0x54461523,"MAC10 Elite"},{10,0x487F8000,0x544614A4,"P90"},
    {11,0xE61C8000,0x54461388,"M249"},{12,0x10FD0000,0x54461439,"Magnum"},
    {13,0x5B1E8000,0x5446142A,"M16"},{14,0xFFAE0000,0x544614FC,"Remington 870"},
    {15,0x79860000,0x54461357,"Glock"},{16,0x1FFA0000,0x54461441,"MP5"},
    {17,0x3E9D8000,0x5446129C,"M16 A2"},
};
inline const Identity* FindIdentity(uint32_t id){for(const auto& value:kIdentities)if(value.id==id)return &value;return nullptr;}
struct WeaponSpec {
    uint32_t id=0,magazine=0,reserve=0,reload_ms=0,interval_ms=0,max_pose_age_ms=0;
    float damage=0,range=0,min_damage_fraction=0,spread_radians=0;
    uint8_t pellets=1;
    bool operator==(const WeaponSpec&)const=default;
};
struct MeleeSpec {float damage=0,range=0;uint32_t interval_ms=0,max_pose_age_ms=0;};
struct GrenadeSpec {
    float speed=0,gravity=0,bounce=0,radius=0,damage=0;
    uint32_t fuse_ms=0,interval_ms=0,max_pose_age_ms=0;
};
enum class Cause {Bullet,Pellet,Melee,Grenade};
enum class Status {Committed,InvalidOwner,StaleLife,Dead,InvalidSequence,ClockRegressed,
    LoadoutClosed,UnknownWeapon,NoWeapon,Reloading,MagazineFull,NoReserve,NoAmmo,
    Cooldown,NoPose,StalePose,Busy,BackendFailure,InvalidContact,ProjectileFull,Exhausted,RuleBlocked};
struct Intent {LifeRef expected_life;uint64_t sequence=0;};
struct DamageEvent {
    uint64_t action=0;
    ParticipantRef attacker,target;
    LifeRef source_life,target_life;
    Team source_team=Team::BlackOps;
    Cause cause=Cause::Bullet;
    float amount=0;
    bool self=false;
    uint32_t weapon=0; // zero for melee/grenades; never reuse Remington ID 14
};
// Effects are trusted proposals, NOT committed HP/scoring. The game authority
// must revalidate target identity/life, match/protection and event uniqueness in
// one atomic damage commit. Only Grenade may propose self damage. Its source
// identity/team is captured at throw and may be dead/disconnected at impact;
// never resolve its old slot as a new attacker. Native HP is never modified here.
struct Effects {
    Status status=Status::InvalidOwner;
    uint64_t action=0;
    uint32_t weapon=0;
    std::optional<Vec3> explosion_origin;
    std::array<std::optional<DamageEvent>,kClientCapacity> damage{};
};
struct Ray {Vec3 origin{},direction{};float range=0;LifeRef source;uint64_t action=0;uint8_t pellet=0;};
struct Contact {combat::Impact impact=combat::Impact::Miss;std::optional<LifeRef> target;float distance=0;uint8_t region=0;};
struct Sweep {float fraction=1;Vec3 normal{};}; // fraction 1 = unobstructed, zero normal
struct Backend {
    std::function<std::optional<Contact>(const Ray&)> ray;
    std::function<std::optional<Sweep>(const Vec3&,const Vec3&)> sweep;
    std::function<std::optional<Vec3>(const combat::BoundState&)> center;
    std::function<std::optional<bool>(const Vec3&,const Vec3&)> clear;
};
struct Inventory {
    ParticipantRef owner;LifeRef life;
    uint64_t last_sequence=0,selection_until=0,reload_at=0,last_attack=0;
    uint32_t weapon=0,magazine=0,reserve=0,grenades=0,cooldown_ms=0;
    bool selection_open=false,attacked=false;
    std::optional<combat::AcceptedPose> pose;
};
struct Projectile {
    uint64_t id=0,born_ms=0,simulated_ms=0;
    ParticipantRef attacker;LifeRef source_life;Team source_team;
    Vec3 position{},velocity{};GrenadeSpec spec;
    bool resting=false;
};

class Arsenal {
public:
    explicit Arsenal(const combat::Bindings& bindings,uint64_t spread_seed):bindings_(bindings),spread_seed_(spread_seed){}
    Arsenal(combat::Bindings&&,uint64_t)=delete;
    Arsenal(const Arsenal&)=delete;Arsenal& operator=(const Arsenal&)=delete;
    Arsenal(Arsenal&&)=delete;Arsenal& operator=(Arsenal&&)=delete;

    // Configure before granting any life. No runtime tuning/refill through a
    // client selection. Projectile launchers need a separate native contract.
    bool Configure(std::span<const WeaponSpec> specs,MeleeSpec melee,GrenadeSpec grenade){
        if(busy_ || used_ || specs.empty() || specs.size()>17 || !Valid(melee) || !Valid(grenade))return false;
        std::array<std::optional<WeaponSpec>,17> next{};
        for(const auto& spec:specs){if(!Valid(spec) || next[spec.id-1])return false;next[spec.id-1]=spec;}
        specs_=next;melee_=melee;grenade_=grenade;configured_=true;return true;
    }
    bool GrantLife(const ParticipantRef& owner,LifeRef life,uint64_t now,uint32_t selection_ms,uint32_t grenades){
        if(busy_ || !configured_ || !Clock(now) || selection_ms>30000 || grenades>32 ||
           now>UINT64_MAX-selection_ms)return false;
        const auto state=bindings_.Resolve(owner);
        if(!state || state->life!=life || state->health<=0)return false;
        auto& slot=inventories_[owner.slot];if(slot && slot->owner==owner && slot->life==life)return false;
        Inventory value;value.owner=owner;value.life=life;value.grenades=grenades;
        value.selection_open=true;value.selection_until=now+selection_ms;
        slot=value;used_=true;return true;
    }
    std::optional<Inventory> Inspect(const ParticipantRef& owner)const{
        const auto* value=Find(owner);return value?std::optional{*value}:std::nullopt;
    }
    bool CloseSelection(const ParticipantRef& owner){if(busy_)return false;auto* value=Find(owner);if(!value)return false;value->selection_open=false;return true;}
    bool SetAcceptedPose(const ParticipantRef& owner,LifeRef life,const combat::AcceptedPose& pose){
        if(busy_ || !Finite(pose.origin) || !Unit(pose.direction))return false;
        auto* value=Find(owner);if(!value || value->life!=life || (value->pose && pose.accepted_ms<value->pose->accepted_ms))return false;
        value->pose=pose;return true;
    }
    Status Select(const ParticipantRef& owner,Intent intent,uint32_t weapon,uint64_t now){
        Status status;auto* value=Begin(owner,intent,now,status);if(!value)return status;
        if(!value->selection_open || now>value->selection_until || value->weapon)return Status::LoadoutClosed;
        const auto* spec=Spec(weapon);if(!spec)return Status::UnknownWeapon;
        value->weapon=weapon;value->magazine=spec->magazine;value->reserve=spec->reserve;
        value->selection_open=false;return Status::Committed;
    }
    Status Reload(const ParticipantRef& owner,Intent intent,uint64_t now){
        Status status;auto* value=Begin(owner,intent,now,status);if(!value)return status;
        const auto* spec=Spec(value->weapon);if(!spec)return Status::NoWeapon;
        CompleteReload(*value,now);
        if(value->reload_at)return Status::Reloading;
        if(value->magazine==spec->magazine)return Status::MagazineFull;
        if(!value->reserve)return Status::NoReserve;
        if(now>UINT64_MAX-spec->reload_ms)return Status::Exhausted;
        value->reload_at=now+spec->reload_ms;return Status::Committed;
    }
    Effects Fire(const ParticipantRef& owner,Intent intent,uint64_t now,const Backend& backend){
        Effects result;auto* value=Begin(owner,intent,now,result.status);if(!value)return result;
        const auto* spec=Spec(value->weapon);if(!spec){result.status=Status::NoWeapon;return result;}
        CompleteReload(*value,now);result.weapon=spec->id;
        if(value->reload_at){result.status=Status::Reloading;return result;}
        if((result.status=CanAttack(*value,now,spec->max_pose_age_ms))!=Status::Committed)return result;
        if(!value->magazine){result.status=Status::NoAmmo;return result;}
        if(!Allocate(result)){return result;}
        --value->magazine;Attack(*value,now,spec->interval_ms);
        const auto pose=*value->pose;const auto source=bindings_.Resolve(owner);
        Guard guard(busy_);
        for(uint8_t pellet=0;pellet<spec->pellets;++pellet){
            Ray query{pose.origin,Direction(pose.direction,*spec,intent.expected_life,intent.sequence,pellet),spec->range,intent.expected_life,result.action,pellet};
            const auto contact=Invoke(backend.ray,query);
            if(!contact){result.status=Status::BackendFailure;result.damage={};return result;}
            if(!Valid(*contact,spec->range)){result.status=Status::InvalidContact;result.damage={};return result;}
            if(contact->impact==combat::Impact::Hit){
                const float fraction=spec->min_damage_fraction+(1-spec->min_damage_fraction)*(1-contact->distance/spec->range);
                float multiplier=1.f;
                if(contact->region==1)multiplier=2.f;
                else if(contact->region==3||contact->region==4)multiplier=.75f;
                const float final_damage=std::clamp(spec->damage*fraction*multiplier,1.f,100.f);
                if(!Add(result,owner,intent.expected_life,source->team,*contact->target,final_damage,
                        spec->pellets>1?Cause::Pellet:Cause::Bullet)){
                    result.status=Status::InvalidContact;result.damage={};return result;
                }
            }
        }
        if(!Current(owner,intent.expected_life)){result.status=Status::StaleLife;result.damage={};}
        return result;
    }
    Effects Melee(const ParticipantRef& owner,Intent intent,uint64_t now,const Backend& backend){
        Effects result;auto* value=Begin(owner,intent,now,result.status);if(!value)return result;
        if((result.status=CanAttack(*value,now,melee_.max_pose_age_ms))!=Status::Committed)return result;
        if(!Allocate(result))return result;
        Attack(*value,now,melee_.interval_ms);value->reload_at=0;
        const Ray query{value->pose->origin,value->pose->direction,melee_.range,intent.expected_life,result.action,0};
        const auto source=bindings_.Resolve(owner);Guard guard(busy_);
        const auto contact=Invoke(backend.ray,query);
        if(!contact)result.status=Status::BackendFailure;
        else if(!Valid(*contact,melee_.range))result.status=Status::InvalidContact;
        else if(contact->impact==combat::Impact::Hit && !Add(result,owner,intent.expected_life,source->team,*contact->target,melee_.damage,Cause::Melee))result.status=Status::InvalidContact;
        if(!Current(owner,intent.expected_life))result.status=Status::StaleLife;
        if(result.status!=Status::Committed)result.damage={};return result;
    }
    Effects Throw(const ParticipantRef& owner,Intent intent,uint64_t now){
        Effects result;auto* value=Begin(owner,intent,now,result.status);if(!value)return result;
        if((result.status=CanAttack(*value,now,grenade_.max_pose_age_ms))!=Status::Committed)return result;
        if(!value->grenades){result.status=Status::NoAmmo;return result;}
        auto free=std::find_if(projectiles_.begin(),projectiles_.end(),[](const auto& entry){return !entry;});
        if(free==projectiles_.end()){result.status=Status::ProjectileFull;return result;}
        if(now>UINT64_MAX-grenade_.fuse_ms){result.status=Status::Exhausted;return result;}
        if(!Allocate(result))return result;
        const auto source=bindings_.Resolve(owner);
        Projectile projectile{result.action,now,now,owner,intent.expected_life,source->team,value->pose->origin,{},grenade_};
        for(size_t i=0;i<3;++i)projectile.velocity[i]=value->pose->direction[i]*grenade_.speed;
        *free=projectile;--value->grenades;Attack(*value,now,grenade_.interval_ms);value->reload_at=0;return result;
    }
    // Fixed <=20 ms steps, <=64 steps per projectile per call. Backlog is kept,
    // never fast-forwarded through walls. Fuse uses server simulation time.
    // At most 32 projectiles, each producing one bounded Effects result.
    std::array<std::optional<Effects>,32> Tick(uint64_t now,const Backend& backend){
        std::array<std::optional<Effects>,32> result{};if(busy_ || !Clock(now))return result;
        for(auto& inventory:inventories_)if(inventory&&Find(inventory->owner))CompleteReload(*inventory,now);
        Guard guard(busy_);
        for(size_t slot=0;slot<projectiles_.size();++slot)if(auto& entry=projectiles_[slot];entry){
            auto& projectile=*entry;bool failed=false;
            const uint64_t deadline=projectile.born_ms+projectile.spec.fuse_ms;
            if(projectile.resting)projectile.simulated_ms=std::min(now,deadline);
            for(unsigned step=0;step<64 && projectile.simulated_ms<std::min(now,deadline);++step){
                const auto end=std::min({now,deadline,projectile.simulated_ms+std::min<uint64_t>(20,UINT64_MAX-projectile.simulated_ms)});
                const float dt=float(end-projectile.simulated_ms)/1000;
                Vec3 next=projectile.position;
                for(size_t i=0;i<3;++i)next[i]+=projectile.velocity[i]*dt;
                next[1]-=.5f*projectile.spec.gravity*dt*dt;
                const auto hit=Invoke(backend.sweep,projectile.position,next);
                if(!hit || !Valid(*hit) || !Finite(next)){failed=true;break;}
                for(size_t i=0;i<3;++i)projectile.position[i]+=(next[i]-projectile.position[i])*hit->fraction;
                projectile.velocity[1]-=projectile.spec.gravity*dt;
                if(hit->fraction<1){
                    const float dot=Dot(projectile.velocity,hit->normal);
                    for(size_t i=0;i<3;++i)projectile.velocity[i]=(projectile.velocity[i]-2*dot*hit->normal[i])*projectile.spec.bounce;
                    if(projectile.spec.bounce==0&&hit->normal[1]>.5f){
                        projectile.resting=true;projectile.simulated_ms=std::min(now,deadline);
                    }
                }
                if(!projectile.resting)projectile.simulated_ms=end;
            }
            if(failed){Effects failure;failure.action=projectile.id;failure.status=Status::BackendFailure;result[slot]=failure;entry.reset();}
            else if(projectile.simulated_ms==deadline){result[slot]=Explode(projectile,backend);entry.reset();}
        }
        return result;
    }
    std::array<std::optional<Projectile>,32> Projectiles()const{return projectiles_;}
    // Match/map reset must explicitly invalidate all queued explosions. Never
    // reset the action counter or server clock, even when the map changes.
    bool ResetMap(){if(busy_)return false;inventories_={};projectiles_={};return true;}

private:
    struct Guard{bool& busy;explicit Guard(bool& value):busy(value){busy=true;}~Guard(){busy=false;}};
    template<class F,class... Args>static auto Invoke(const F& function,Args&&... args)->decltype(function(std::forward<Args>(args)...)){
        if(!function)return {};try{return function(std::forward<Args>(args)...);}catch(...){return {};}
    }
    static bool Finite(const Vec3& value){return std::all_of(value.begin(),value.end(),[](float v){return std::isfinite(v);});}
    static float Dot(const Vec3& a,const Vec3& b){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
    static bool Unit(const Vec3& value){return Finite(value)&&std::abs(Dot(value,value)-1)<.001f;}
    static bool Positive(float value){return std::isfinite(value)&&value>0;}
    static bool Valid(const WeaponSpec& value){
        const bool shotgun=value.id==2 || value.id==14;
        return FindIdentity(value.id) && value.id!=7 && value.id!=8 && value.magazine>0 && value.magazine<=1000 && value.reserve<=1000000 &&
            value.reload_ms>0 && value.reload_ms<=60000 && value.interval_ms>0 && value.max_pose_age_ms>0 &&
            Positive(value.damage) && Positive(value.range) && Positive(value.min_damage_fraction) && value.min_damage_fraction<=1 &&
            std::isfinite(value.spread_radians) && value.spread_radians>=0 && value.spread_radians<=.5f && value.pellets>0 && value.pellets<=16 &&
            (shotgun?value.pellets>=2:value.pellets==1);
    }
    static bool Valid(const MeleeSpec& value){return Positive(value.damage)&&Positive(value.range)&&value.interval_ms>0&&value.max_pose_age_ms>0;}
    static bool Valid(const GrenadeSpec& value){return Positive(value.speed)&&std::isfinite(value.gravity)&&value.gravity>=0&&std::isfinite(value.bounce)&&value.bounce>=0&&value.bounce<=1&&Positive(value.radius)&&Positive(value.damage)&&value.fuse_ms>0&&value.fuse_ms<=60000&&value.interval_ms>0&&value.max_pose_age_ms>0;}
    static bool Valid(const Contact& contact,float range){
        if(contact.impact==combat::Impact::Miss)return !contact.target&&contact.distance==0;
        if(contact.impact==combat::Impact::Blocked)return !contact.target&&Positive(contact.distance)&&contact.distance<=range;
        return contact.impact==combat::Impact::Hit&&contact.target&&contact.target->entity.value&&contact.target->generation&&Positive(contact.distance)&&contact.distance<=range;
    }
    static bool Valid(const Sweep& hit){return std::isfinite(hit.fraction)&&hit.fraction>=0&&hit.fraction<=1&&(hit.fraction==1?hit.normal==Vec3{}:Unit(hit.normal));}
    const WeaponSpec* Spec(uint32_t id)const{return id>0&&id<=specs_.size()&&specs_[id-1]?&*specs_[id-1]:nullptr;}
    bool Current(const ParticipantRef& owner,LifeRef life)const{const auto state=bindings_.Resolve(owner);return state&&state->life==life&&state->health>0;}
    Inventory* Find(const ParticipantRef& owner){return const_cast<Inventory*>(std::as_const(*this).Find(owner));}
    const Inventory* Find(const ParticipantRef& owner)const{
        if(!owner.Valid())return nullptr;
        const auto& value=inventories_[owner.slot];
        if(!value || value->owner!=owner)return nullptr;
        const auto state=bindings_.Resolve(owner);return state&&state->life==value->life?&*value:nullptr;
    }
    bool Clock(uint64_t now){if(has_clock_&&now<last_clock_)return false;last_clock_=now;has_clock_=true;return true;}
    Inventory* Begin(const ParticipantRef& owner,Intent intent,uint64_t now,Status& status){
        if(busy_){status=Status::Busy;return nullptr;}
        const auto state=bindings_.Resolve(owner);if(!state){status=Status::InvalidOwner;return nullptr;}
        if(state->life!=intent.expected_life){status=Status::StaleLife;return nullptr;}
        auto* value=Find(owner);if(!value){status=Status::NoWeapon;return nullptr;}
        if(!Clock(now)){status=Status::ClockRegressed;return nullptr;}
        if(!intent.sequence || intent.sequence<=value->last_sequence){status=Status::InvalidSequence;return nullptr;}
        value->last_sequence=intent.sequence;
        if(state->health<=0){status=Status::Dead;return nullptr;}
        CompleteReload(*value,now);
        status=Status::Committed;return value;
    }
    void CompleteReload(Inventory& value,uint64_t now){
        if(value.reload_at && now>=value.reload_at){
            const auto* spec=Spec(value.weapon);const auto amount=std::min(spec->magazine-value.magazine,value.reserve);
            value.magazine+=amount;value.reserve-=amount;value.reload_at=0;
        }
    }
    Status CanAttack(const Inventory& value,uint64_t now,uint32_t max_age)const{
        if(!value.pose)return Status::NoPose;
        if(now<value.pose->accepted_ms || now-value.pose->accepted_ms>max_age)return Status::StalePose;
        if(value.attacked && now-value.last_attack<value.cooldown_ms)return Status::Cooldown;
        return Status::Committed;
    }
    static void Attack(Inventory& value,uint64_t now,uint32_t interval){value.attacked=true;value.last_attack=now;value.cooldown_ms=interval;value.selection_open=false;}
    bool Allocate(Effects& result){if(next_action_==UINT64_MAX){result.status=Status::Exhausted;return false;}result.action=++next_action_;return true;}
    Vec3 Direction(const Vec3& front,const WeaponSpec& spec,LifeRef source,uint64_t sequence,uint8_t pellet)const{
        if(spec.pellets==1 || spec.spread_radians==0)return front;
        Vec3 right=std::abs(front[1])<.99f?Vec3{front[2],0,-front[0]}:Vec3{-front[1],front[0],0};
        const float length=std::sqrt(Dot(right,right));for(auto& v:right)v/=length;
        const Vec3 up{front[1]*right[2]-front[2]*right[1],front[2]*right[0]-front[0]*right[2],front[0]*right[1]-front[1]*right[0]};
        uint64_t hash=sequence^spread_seed_^source.entity.value^(source.generation*0x9e3779b97f4a7c15ULL);
        hash^=hash>>30;hash*=0xbf58476d1ce4e5b9ULL;hash^=hash>>27;
        constexpr float pi=3.14159265358979323846f;
        const float angle=2*pi*(float(pellet)/spec.pellets+float(hash&65535)/65536);
        const float radius=std::tan(spec.spread_radians)*std::sqrt((float(pellet)+.5f)/spec.pellets);
        Vec3 direction{};for(size_t i=0;i<3;++i)direction[i]=front[i]+radius*(right[i]*std::cos(angle)+up[i]*std::sin(angle));
        const float norm=std::sqrt(Dot(direction,direction));for(auto& v:direction)v/=norm;return direction;
    }
    bool Add(Effects& result,const ParticipantRef& source,LifeRef source_life,Team team,LifeRef target,float damage,Cause cause){
        if(!Positive(damage))return false;
        for(const auto& bound:bindings_.Snapshot())if(bound&&bound->entity.life==target){
            const bool self=bound->owner==source&&target==source_life;
            if(bound->entity.health<=0 || (self&&cause!=Cause::Grenade) || (!self&&bound->entity.team==team))return true;
            auto& event=result.damage[bound->owner.slot];
            if(event){const float sum=event->amount+damage;if(!Positive(sum))return false;event->amount=sum;}
            else event=DamageEvent{result.action,source,bound->owner,source_life,target,team,cause,damage,self,result.weapon};
            return true;
        }
        return false;
    }
    Effects Explode(const Projectile& projectile,const Backend& backend){
        Effects result;result.status=Status::Committed;result.action=projectile.id;result.explosion_origin=projectile.position;
        const auto targets=bindings_.Snapshot();
        for(const auto& target:targets)if(target&&target->entity.health>0){
            const auto center=Invoke(backend.center,*target);
            if(!center || !Finite(*center)){result.status=Status::BackendFailure;result.damage={};return result;}
            Vec3 delta{};for(size_t i=0;i<3;++i)delta[i]=(*center)[i]-projectile.position[i];
            const float squared=Dot(delta,delta),radius2=projectile.spec.radius*projectile.spec.radius;
            if(!std::isfinite(squared)||!std::isfinite(radius2)){result.status=Status::InvalidContact;result.damage={};return result;}
            if(squared>=radius2)continue;
            const auto clear=Invoke(backend.clear,projectile.position,*center);
            if(!clear){result.status=Status::BackendFailure;result.damage={};return result;}
            if(*clear&&!Add(result,projectile.attacker,projectile.source_life,projectile.source_team,target->entity.life,
                             projectile.spec.damage*(1-squared/radius2),Cause::Grenade)){
                result.status=Status::InvalidContact;result.damage={};return result;
            }
        }
        return result;
    }
    const combat::Bindings& bindings_;
    uint64_t spread_seed_=0,last_clock_=0,next_action_=0;
    bool configured_=false,used_=false,has_clock_=false,busy_=false;
    MeleeSpec melee_;GrenadeSpec grenade_;
    std::array<std::optional<WeaponSpec>,17> specs_{};
    std::array<std::optional<Inventory>,kClientCapacity> inventories_{};
    std::array<std::optional<Projectile>,32> projectiles_{};
};
}
