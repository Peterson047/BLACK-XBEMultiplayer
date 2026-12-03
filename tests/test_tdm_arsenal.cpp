#include "net/tdm/arsenal.h"
#include <cassert>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace net::tdm;
using namespace net::tdm::combat;
namespace ar=net::tdm::arsenal;
namespace {
ServerRunId Run(){ServerRunId value;value.bytes[0]=1;return value;}
PrincipalId Principal(uint8_t id){PrincipalId value;value.bytes[0]=id;return value;}
struct Fixture {
    Participants participants{Run()};Bindings bindings{participants};ar::Arsenal arsenal{bindings,12345};
    ParticipantRef a=*participants.AdmitVerified(Principal(1)).ref;
    ParticipantRef b=*participants.AdmitVerified(Principal(2)).ref;
    ParticipantRef c=*participants.AdmitVerified(Principal(3)).ref;
    LifeRef la=*bindings.SpawnBinding(a,Team::BlackOps,100);
    LifeRef lb=*bindings.SpawnBinding(b,Team::SeventhWave,100);
    LifeRef lc=*bindings.SpawnBinding(c,Team::BlackOps,100);
    // Explicit fixture balance values; no claim of native tuning.
    ar::WeaponSpec gun{1,2,3,200,100,1000,20,40,.25f,0,1};
    ar::WeaponSpec shotgun{2,6,12,500,100,1000,5,30,.5f,.1f,4};
    ar::MeleeSpec melee{100,2,100,1000};
    ar::GrenadeSpec grenade{1,0,.5f,5,80,100,100,1000};
    ar::Backend backend;
    Fixture(){
        backend.ray=[](const ar::Ray&)->std::optional<ar::Contact>{return ar::Contact{};};
        backend.sweep=[](const ar::Vec3&,const ar::Vec3&)->std::optional<ar::Sweep>{return ar::Sweep{};};
        backend.center=[](const BoundState&)->std::optional<ar::Vec3>{return ar::Vec3{0,0,0};};
        backend.clear=[](const ar::Vec3&,const ar::Vec3&)->std::optional<bool>{return true;};
    }
    void Ready(uint32_t id=1,uint32_t grenades=2){
        const std::array specs{gun,shotgun};assert(arsenal.Configure(specs,melee,grenade));
        assert(arsenal.GrantLife(a,la,0,5000,grenades));
        assert(arsenal.SetAcceptedPose(a,la,{{0,0,0},{0,0,1},0}));
        assert(arsenal.Select(a,{la,1},id,0)==ar::Status::Committed);
    }
};
size_t Count(const ar::Effects& effects){return std::count_if(effects.damage.begin(),effects.damage.end(),[](const auto& value){return bool(value);});}
}
int main(){
    static_assert(!std::is_copy_constructible_v<ar::Arsenal>);
    static_assert(!std::is_move_constructible_v<ar::Arsenal>);
    assert(std::string(ar::FindIdentity(2)->name)=="SPAS 12");
    assert(std::string(ar::FindIdentity(14)->name)=="Remington 870");
    assert(std::string(ar::FindIdentity(11)->name)=="M249");
    assert(!ar::FindIdentity(240));
    {
        Fixture f;auto invalid=f.gun;invalid.id=7;
        assert(!f.arsenal.Configure(std::span{&invalid,1},f.melee,f.grenade)); // launchers are not bullets
        invalid=f.shotgun;invalid.pellets=1;
        assert(!f.arsenal.Configure(std::span{&invalid,1},f.melee,f.grenade));
        invalid=f.gun;invalid.min_damage_fraction=0;
        assert(!f.arsenal.Configure(std::span{&invalid,1},f.melee,f.grenade));
        f.Ready();assert(!f.arsenal.GrantLife(f.a,f.la,0,5000,9)); // no same-life refill
        assert(!f.arsenal.Configure(std::span{&f.gun,1},f.melee,f.grenade));
        auto spoof=f.a;spoof.connection+=100;
        assert(f.arsenal.Fire(spoof,{f.la,2},0,f.backend).status==ar::Status::InvalidOwner);
        assert(f.arsenal.Fire(f.a,{f.lb,2},0,f.backend).status==ar::Status::StaleLife);
        assert(f.arsenal.Select(f.a,{f.la,2},2,0)==ar::Status::LoadoutClosed);
        assert(f.arsenal.Fire(f.a,{f.la,2},0,f.backend).status==ar::Status::InvalidSequence);
        const auto fire=f.arsenal.Fire(f.a,{f.la,3},0,f.backend);
        assert(fire.status==ar::Status::Committed && fire.action && Count(fire)==0);
        assert(f.arsenal.Inspect(f.a)->magazine==1);
        assert(f.arsenal.Fire(f.a,{f.la,4},99,f.backend).status==ar::Status::Cooldown);
        assert(f.arsenal.Fire(f.a,{f.la,4},100,f.backend).status==ar::Status::InvalidSequence);
        assert(f.arsenal.Reload(f.a,{f.la,5},100)==ar::Status::Committed);
        assert(f.arsenal.Fire(f.a,{f.la,6},299,f.backend).status==ar::Status::Reloading);
        f.arsenal.Tick(300,f.backend);
        assert(f.arsenal.Inspect(f.a)->magazine==2 && f.arsenal.Inspect(f.a)->reserve==2);
        f.backend.ray=[&](const ar::Ray& ray)->std::optional<ar::Contact>{
            assert(ray.range==40 && ray.source==f.la);return ar::Contact{Impact::Hit,f.lb,40};
        };
        const auto hit=f.arsenal.Fire(f.a,{f.la,7},300,f.backend);
        assert(hit.status==ar::Status::Committed && Count(hit)==1);
        assert(hit.damage[f.b.slot]->amount==5); // nonzero damage at maximum range
        assert(f.bindings.Resolve(f.b)->health==100); // proposals are not HP commits
        assert(f.arsenal.Fire(f.a,{f.la,8},299,f.backend).status==ar::Status::ClockRegressed);
        assert(f.arsenal.Inspect(f.a)->last_sequence==7);
    }
    {
        Fixture f;const std::array specs{f.gun,f.shotgun};
        assert(f.arsenal.Configure(specs,f.melee,f.grenade));
        assert(f.arsenal.GrantLife(f.a,f.la,0,10,0));
        assert(f.arsenal.Select(f.a,{f.la,1},240,0)==ar::Status::UnknownWeapon);
        assert(f.arsenal.Select(f.a,{f.la,1},1,0)==ar::Status::InvalidSequence);
        assert(f.arsenal.Select(f.a,{f.la,2},1,11)==ar::Status::LoadoutClosed);
        assert(!f.arsenal.GrantLife(f.a,f.la,11,5000,1));
    }
    {
        Fixture f;f.Ready(2);std::vector<ar::Vec3> directions;
        f.backend.ray=[&](const ar::Ray& query)->std::optional<ar::Contact>{
            directions.push_back(query.direction);assert(query.pellet==directions.size()-1);
            assert(f.arsenal.Reload(f.a,{f.la,999},0)==ar::Status::Busy);
            assert(!f.arsenal.CloseSelection(f.a));
            return ar::Contact{Impact::Hit,f.lb,10};
        };
        const auto hit=f.arsenal.Fire(f.a,{f.la,2},0,f.backend);
        assert(hit.status==ar::Status::Committed && directions.size()==4 && Count(hit)==1);
        assert(f.arsenal.Inspect(f.a)->magazine==5);
        assert(hit.damage[f.b.slot]->cause==ar::Cause::Pellet);
        assert(std::abs(hit.damage[f.b.slot]->amount-4*5*(.5f+.5f*(1-10.f/30)))<.001f);
        Fixture other;other.Ready(2);std::vector<ar::Vec3> repeated;
        other.backend.ray=[&](const ar::Ray& query)->std::optional<ar::Contact>{repeated.push_back(query.direction);return ar::Contact{};};
        assert(other.arsenal.Fire(other.a,{other.la,2},0,other.backend).status==ar::Status::Committed);
        assert(directions==repeated); // deterministic pattern, same server seed/action
        unsigned pellets=0;
        f.backend.ray=[&](const ar::Ray&)->std::optional<ar::Contact>{
            if(++pellets==4)return ar::Contact{Impact::Hit,f.lb,31};
            return ar::Contact{Impact::Hit,f.lb,10};
        };
        const auto invalid=f.arsenal.Fire(f.a,{f.la,3},100,f.backend);
        assert(invalid.status==ar::Status::InvalidContact && Count(invalid)==0);
        assert(f.arsenal.Inspect(f.a)->magazine==4); // no refund, no partial proposals
    }
    {
        Fixture f;f.Ready();
        f.backend.ray=[&](const ar::Ray&)->std::optional<ar::Contact>{
            assert(f.participants.Remove(f.a));f.bindings.SweepDisconnected();
            return ar::Contact{Impact::Hit,f.lb,1};
        };
        const auto changed=f.arsenal.Fire(f.a,{f.la,2},0,f.backend);
        assert(changed.status==ar::Status::StaleLife && Count(changed)==0);
        assert(!f.arsenal.Inspect(f.a));
    }
    {
        Fixture f;f.Ready();
        f.backend.ray=[&](const ar::Ray&)->std::optional<ar::Contact>{return ar::Contact{Impact::Hit,f.lc,1};};
        assert(Count(f.arsenal.Fire(f.a,{f.la,2},0,f.backend))==0); // friendly fire is off
        f.backend.ray=[&](const ar::Ray&)->std::optional<ar::Contact>{return ar::Contact{Impact::Hit,f.la,1};};
        assert(Count(f.arsenal.Melee(f.a,{f.la,3},100,f.backend))==0); // no direct self damage
        f.backend.ray=[&](const ar::Ray& query)->std::optional<ar::Contact>{assert(query.range==2);return ar::Contact{Impact::Hit,f.lb,2};};
        auto melee=f.arsenal.Melee(f.a,{f.la,4},200,f.backend);
        assert(melee.damage[f.b.slot]->amount==100 && melee.damage[f.b.slot]->cause==ar::Cause::Melee);
        f.backend.ray=[](const ar::Ray&)->std::optional<ar::Contact>{throw 1;};
        const auto bad=f.arsenal.Fire(f.a,{f.la,5},300,f.backend);
        assert(bad.status==ar::Status::BackendFailure && Count(bad)==0);
        assert(f.arsenal.Inspect(f.a)->magazine==0);
        assert(f.arsenal.Fire(f.a,{f.la,6},400,f.backend).status==ar::Status::NoAmmo);
    }
    {
        Fixture f;f.Ready();const auto thrown=f.arsenal.Throw(f.a,{f.la,2},0);
        assert(thrown.status==ar::Status::Committed && f.arsenal.Inspect(f.a)->grenades==1);
        assert(f.arsenal.Throw(f.a,{f.la,3},99).status==ar::Status::Cooldown);
        f.arsenal.Tick(99,f.backend);assert(f.arsenal.Projectiles()[0]);
        const auto events=f.arsenal.Tick(100,f.backend);assert(events[0]);
        assert(events[0]->status==ar::Status::Committed && Count(*events[0])==2);
        assert(events[0]->damage[f.a.slot]->self);
        assert(events[0]->damage[f.a.slot]->cause==ar::Cause::Grenade);
        assert(!events[0]->damage[f.c.slot]);
        assert(events[0]->damage[f.b.slot]->action==thrown.action);
        assert(!f.arsenal.Projectiles()[0]);
        const auto twice=f.arsenal.Tick(101,f.backend);assert(!twice[0]);
    }
    {
        Fixture f;f.Ready();assert(f.arsenal.Throw(f.a,{f.la,2},0).status==ar::Status::Committed);
        assert(f.participants.Remove(f.a));assert(f.bindings.SweepDisconnected()==1);
        const auto replacement=*f.participants.AdmitVerified(Principal(9)).ref;
        assert(replacement.slot==f.a.slot && replacement!=f.a);
        const auto new_life=*f.bindings.SpawnBinding(replacement,Team::SeventhWave,100);
        const auto result=f.arsenal.Tick(100,f.backend);assert(result[0]);
        const auto& event=result[0]->damage[replacement.slot];
        assert(event && event->attacker==f.a && event->source_life==f.la);
        assert(event->target==replacement && event->target_life==new_life && !event->self);
        assert(f.arsenal.Fire(replacement,{new_life,1},100,f.backend).status==ar::Status::NoWeapon);
    }
    {
        Fixture f;f.Ready();f.backend.clear=[](const ar::Vec3&,const ar::Vec3&)->std::optional<bool>{return false;};
        assert(f.arsenal.Throw(f.a,{f.la,2},0).status==ar::Status::Committed);
        auto result=f.arsenal.Tick(100,f.backend);assert(result[0] && Count(*result[0])==0);
        assert(f.arsenal.Throw(f.a,{f.la,3},100).status==ar::Status::Committed);
        f.backend.sweep=[](const ar::Vec3&,const ar::Vec3&)->std::optional<ar::Sweep>{return ar::Sweep{.5f,{0,0,0}};};
        result=f.arsenal.Tick(200,f.backend);assert(result[0]->status==ar::Status::BackendFailure);
        assert(f.arsenal.Inspect(f.a)->grenades==0);
    }
    {
        Fixture f;f.Ready();assert(f.arsenal.Throw(f.a,{f.la,2},0).status==ar::Status::Committed);
        unsigned calls=0;
        f.backend.clear=[&](const ar::Vec3&,const ar::Vec3&)->std::optional<bool>{
            assert(!f.arsenal.ResetMap());
            if(++calls==2)return {};return true;
        };
        const auto result=f.arsenal.Tick(100,f.backend);
        assert(result[0]->status==ar::Status::BackendFailure && Count(*result[0])==0);
        assert(f.arsenal.Inspect(f.a)->grenades==1); // failure never refunds spent stock
    }
    {
        Fixture f;f.Ready(1,32);
        for(unsigned i=0;i<32;++i){
            assert(f.arsenal.SetAcceptedPose(f.a,f.la,{{0,0,0},{0,0,1},i*100}));
            assert(f.arsenal.Throw(f.a,{f.la,i+2},i*100).status==ar::Status::Committed);
        }
        assert(f.arsenal.GrantLife(f.b,f.lb,3100,5000,1));
        assert(f.arsenal.SetAcceptedPose(f.b,f.lb,{{0,0,0},{0,0,1},3100}));
        assert(f.arsenal.Select(f.b,{f.lb,1},1,3100)==ar::Status::Committed);
        assert(f.arsenal.Throw(f.b,{f.lb,2},3100).status==ar::Status::ProjectileFull);
        assert(f.arsenal.Inspect(f.b)->grenades==1);
    }
    {
        Fixture f;f.grenade.fuse_ms=5000;f.Ready();assert(f.arsenal.Throw(f.a,{f.la,2},0).status==ar::Status::Committed);
        unsigned steps=0;f.backend.sweep=[&](const ar::Vec3&,const ar::Vec3&)->std::optional<ar::Sweep>{++steps;return ar::Sweep{};};
        auto result=f.arsenal.Tick(5000,f.backend);assert(!result[0] && steps==64);
        assert(f.arsenal.Projectiles()[0]->simulated_ms==1280);
        assert(f.arsenal.ResetMap());assert(!f.arsenal.Projectiles()[0]);
        assert(!f.arsenal.Inspect(f.a));
        assert(!f.arsenal.GrantLife(f.a,f.la,4999,1000,1)); // global clock survives reset
    }
    {
        Fixture f;f.grenade.bounce=0;f.grenade.gravity=9.81f;f.grenade.fuse_ms=1000;f.Ready();
        unsigned sweeps=0;
        f.backend.sweep=[&](const ar::Vec3&,const ar::Vec3&)->std::optional<ar::Sweep>{++sweeps;return ar::Sweep{.5f,{0,1,0}};};
        assert(f.arsenal.Throw(f.a,{f.la,2},0).status==ar::Status::Committed);
        assert(!f.arsenal.Tick(100,f.backend)[0]);
        const auto resting=f.arsenal.Projectiles()[0];assert(resting&&resting->resting&&sweeps==1);
        assert(!f.arsenal.Tick(500,f.backend)[0]);
        assert(f.arsenal.Projectiles()[0]->position==resting->position&&sweeps==1);
        assert(f.arsenal.Tick(1000,f.backend)[0]&&sweeps==1);
    }
    std::puts("tdm_arsenal: identities/loadout/ammo/reload/pellets/melee/grenades passed");
}
