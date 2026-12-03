#include "net/tdm/shot_pipeline.h"

#include <cassert>
#include <cstdio>
#include <limits>
#include <type_traits>

using namespace net::tdm;
using namespace net::tdm::combat;
namespace {
ServerRunId Run() { ServerRunId value;value.bytes[0]=1;return value; }
PrincipalId Principal(uint8_t id) { PrincipalId value;value.bytes[0]=id;return value; }
struct Fixture {
    Participants participants{Run()};
    Bindings bindings{participants};
    ShotPipeline pipeline{bindings};
    ParticipantRef a=*participants.AdmitVerified(Principal(1)).ref;
    ParticipantRef b=*participants.AdmitVerified(Principal(2)).ref;
    LifeRef la=*bindings.SpawnBinding(a,Team::BlackOps,100);
    LifeRef lb=*bindings.SpawnBinding(b,Team::SeventhWave,100);
    WeaponProfile profile{11,100,1000,10,40};
    AcceptedPose pose{{1,2,3},{0,0,1},0};
    void Ready(uint32_t ammo=3) {
        assert(pipeline.Equip(a,la,profile,ammo));
        assert(pipeline.SetAcceptedPose(a,la,pose));
    }
};
auto Miss=[](const ShotQuery&)->std::optional<Contact> { return Contact{}; };
void Status(const PipelineResult& result,PipelineStatus expected) {
    assert(result.status==expected);
    if(expected!=PipelineStatus::Committed) assert(!result.outcome);
}
void Combat(const PipelineResult& result,ShotStatus expected) {
    Status(result,PipelineStatus::Committed);
    assert(result.outcome && result.outcome->binding==BindingStatus::Resolved && result.outcome->combat==expected);
}
}
int main() {
    static_assert(!std::is_copy_constructible_v<ShotPipeline>);
    static_assert(!std::is_move_constructible_v<ShotPipeline>);
    static_assert(!std::is_constructible_v<ShotPipeline,Bindings&&>);
    {
        Fixture f;
        for(unsigned field=0;field<5;++field) {
            auto invalid=f.profile;
            if(field==0) invalid.weapon=0;
            if(field==1) invalid.interval_ms=0;
            if(field==2) invalid.damage=0;
            if(field==3) invalid.max_distance=0;
            if(field==4) invalid.damage=std::numeric_limits<float>::infinity();
            assert(!f.pipeline.Equip(f.a,f.la,invalid,3));
        }
        f.Ready();
        unsigned queries=0;
        auto backend=[&](const ShotQuery& query)->std::optional<Contact> {
            ++queries;
            assert(query.source==f.la && query.sequence==1 && query.weapon==11);
            assert(query.origin==f.pose.origin && query.direction==f.pose.direction && query.max_distance==40);
            return Contact{Impact::Hit,f.lb,2};
        };
        auto wrong=f.a;wrong.connection+=100;
        Status(f.pipeline.Fire(wrong,{f.la,1},0,backend),PipelineStatus::InvalidParticipant);
        Status(f.pipeline.Fire(f.a,{f.lb,1},0,backend),PipelineStatus::StaleLife);
        Status(f.pipeline.Fire(f.a,{f.la,0},0,backend),PipelineStatus::InvalidSequence);
        assert(queries==0 && f.pipeline.Inspect(f.a)->ammo==3);
        Combat(f.pipeline.Fire(f.a,{f.la,1},0,backend),ShotStatus::Hit);
        assert(queries==1 && f.bindings.Resolve(f.b)->health==90);
        assert(f.pipeline.Inspect(f.a)->ammo==2 && f.pipeline.Inspect(f.a)->has_fired);
        Status(f.pipeline.Fire(f.a,{f.la,2},99,Miss),PipelineStatus::Cooldown);
        assert(f.pipeline.Inspect(f.a)->last_attempt==2 && f.pipeline.Inspect(f.a)->ammo==2);
        Status(f.pipeline.Fire(f.a,{f.la,2},100,Miss),PipelineStatus::InvalidSequence);
        Combat(f.pipeline.Fire(f.a,{f.la,3},100,[](const ShotQuery&)->std::optional<Contact>{return Contact{Impact::Blocked,{},5};}),ShotStatus::Blocked);
        assert(f.pipeline.Inspect(f.a)->ammo==1);
        Status(f.pipeline.Fire(f.a,{f.la,4},200,[](const ShotQuery&)->std::optional<Contact>{return {};}),PipelineStatus::BackendFailure);
        assert(f.pipeline.Inspect(f.a)->ammo==0 && f.pipeline.Inspect(f.a)->last_fire_ms==200);
        Status(f.pipeline.Fire(f.a,{f.la,4},300,Miss),PipelineStatus::InvalidSequence);
        Status(f.pipeline.Fire(f.a,{f.la,5},300,Miss),PipelineStatus::NoAmmo);
        (void)f.pipeline.Equip(f.a,f.la,f.profile,50); // Duplicate profile cannot refill ammunition.
        assert(f.pipeline.Inspect(f.a)->ammo==0);
        auto changed=f.profile;changed.weapon=12;changed.damage=7;
        assert(f.pipeline.Equip(f.a,f.la,changed,2));
        assert(f.pipeline.Inspect(f.a)->last_attempt==5 && f.pipeline.Inspect(f.a)->last_fire_ms==200);
        Status(f.pipeline.Fire(f.a,{f.la,5},300,Miss),PipelineStatus::InvalidSequence);
        Combat(f.pipeline.Fire(f.a,{f.la,6},300,[&](const ShotQuery& q)->std::optional<Contact>{assert(q.weapon==12);return Contact{Impact::Hit,f.lb,2};}),ShotStatus::Hit);
        assert(f.bindings.Resolve(f.b)->health==83); // Damage comes from the server profile.
    }
    {
        Fixture f;
        unsigned queries=0;
        auto backend=[&](const ShotQuery&)->std::optional<Contact>{++queries;return Contact{};};
        Status(f.pipeline.Fire(f.a,{f.la,1},0,backend),PipelineStatus::NoWeapon);
        assert(f.pipeline.Equip(f.a,f.la,f.profile,3));
        Status(f.pipeline.Fire(f.a,{f.la,1},0,backend),PipelineStatus::InvalidSequence);
        Status(f.pipeline.Fire(f.a,{f.la,2},0,backend),PipelineStatus::InvalidPose);
        auto invalid=f.pose;invalid.direction={0,0,0};assert(!f.pipeline.SetAcceptedPose(f.a,f.la,invalid));
        invalid=f.pose;invalid.origin[0]=std::numeric_limits<float>::quiet_NaN();assert(!f.pipeline.SetAcceptedPose(f.a,f.la,invalid));
        assert(f.pipeline.SetAcceptedPose(f.a,f.la,f.pose));
        Status(f.pipeline.Fire(f.a,{f.la,2},0,backend),PipelineStatus::InvalidSequence);
        Status(f.pipeline.Fire(f.a,{f.la,3},1001,backend),PipelineStatus::StalePose);
        auto fresh=f.pose;fresh.accepted_ms=1001;assert(f.pipeline.SetAcceptedPose(f.a,f.la,fresh));
        Status(f.pipeline.Fire(f.a,{f.la,3},1001,backend),PipelineStatus::InvalidSequence);
        Combat(f.pipeline.Fire(f.a,{f.la,4},1001,backend),ShotStatus::Miss);
        const auto state=*f.pipeline.Inspect(f.a);
        Status(f.pipeline.Fire(f.a,{f.la,5},1000,backend),PipelineStatus::ClockRegressed);
        assert(f.pipeline.Inspect(f.a)->last_attempt==state.last_attempt && f.pipeline.Inspect(f.a)->ammo==state.ammo);
        Status(f.pipeline.Fire(f.a,{f.la,5},1001,backend),PipelineStatus::Cooldown);
        assert(queries==1);
    }
    {
        Fixture f;f.Ready(10);
        auto fast=f.profile;fast.weapon=13;fast.interval_ms=1;assert(f.pipeline.Equip(f.a,f.la,fast,10));
        const Contact invalids[]={
            {Impact::Miss,f.lb,0},{Impact::Miss,{},1},{Impact::Blocked,{},0},
            {Impact::Blocked,{},std::numeric_limits<float>::quiet_NaN()},
            {Impact::Hit,{},2},{Impact::Hit,f.lb,41},{static_cast<Impact>(255),{},0}
        };
        uint64_t sequence=0;
        for(const auto& contact:invalids) {
            ++sequence;
            Status(f.pipeline.Fire(f.a,{f.la,sequence},sequence,[&](const ShotQuery&)->std::optional<Contact>{return contact;}),PipelineStatus::InvalidContact);
            assert(f.pipeline.Inspect(f.a)->ammo==10-sequence && f.bindings.Resolve(f.b)->health==100);
            Status(f.pipeline.Fire(f.a,{f.la,sequence},sequence+1,Miss),PipelineStatus::InvalidSequence);
        }
        Status(f.pipeline.Fire(f.a,{f.la,8},9,[](const ShotQuery&)->std::optional<Contact>{throw 1;}),PipelineStatus::BackendFailure);
        assert(f.pipeline.Inspect(f.a)->ammo==2);
        Combat(f.pipeline.Fire(f.a,{f.la,9},10,[&](const ShotQuery&)->std::optional<Contact>{
            Status(f.pipeline.Fire(f.a,{f.la,10},10,Miss),PipelineStatus::Busy);
            assert(!f.pipeline.Equip(f.a,f.la,fast,100));
            assert(!f.pipeline.SetAcceptedPose(f.a,f.la,f.pose));
            return Contact{};
        }),ShotStatus::Miss);
        assert(f.pipeline.Inspect(f.a)->last_attempt==9 && f.pipeline.Inspect(f.a)->ammo==1);
    }
    {
        Fixture f;f.Ready();
        // Trusted test setup kills the source without using the firing pipeline.
        assert(f.bindings.ApplyResolvedShot(f.b,{f.lb,1,Impact::Hit,f.la,100}).combat==ShotStatus::Killed);
        Status(f.pipeline.Fire(f.a,{f.la,1},0,Miss),PipelineStatus::Dead);
        assert(f.pipeline.Inspect(f.a)->last_attempt==1 && f.pipeline.Inspect(f.a)->ammo==3);
        const auto old=f.la;f.la=*f.bindings.Respawn(f.a,f.la);
        assert(!f.pipeline.Inspect(f.a));
        assert(!f.pipeline.Equip(f.a,old,f.profile,3));
        f.Ready();
        Status(f.pipeline.Fire(f.a,{old,1},1,Miss),PipelineStatus::StaleLife);
        Combat(f.pipeline.Fire(f.a,{f.la,1},1,Miss),ShotStatus::Miss);
        assert(f.bindings.ResetMap()==2 && !f.pipeline.Inspect(f.a));
        const auto new_life=*f.bindings.SpawnBinding(f.a,Team::BlackOps,100);
        Status(f.pipeline.Fire(f.a,{f.la,2},2,Miss),PipelineStatus::StaleLife);
        assert(f.pipeline.Equip(f.a,new_life,f.profile,3));
        assert(f.pipeline.Inspect(f.a)->last_attempt==0 && f.pipeline.Inspect(f.a)->ammo==3);
        assert(f.participants.Remove(f.a));
        assert(!f.pipeline.Inspect(f.a));
        Status(f.pipeline.Fire(f.a,{new_life,1},2,Miss),PipelineStatus::InvalidParticipant);
    }
    {
        Fixture f;f.Ready();
        const auto result=f.pipeline.Fire(f.a,{f.la,1},0,[&](const ShotQuery&)->std::optional<Contact>{
            assert(f.participants.Remove(f.a));
            return Contact{Impact::Hit,f.lb,2};
        });
        Status(result,PipelineStatus::Committed);
        assert(result.outcome && result.outcome->binding==BindingStatus::InvalidParticipant && !result.outcome->combat);
        assert(f.bindings.Resolve(f.b)->health==100); // Commit revalidates channel ownership.
    }
    {
        Fixture f;f.Ready(5);
        Combat(f.pipeline.Fire(f.a,{f.la,1},0,Miss),ShotStatus::Miss);
        auto fast=f.profile;fast.weapon=99;fast.interval_ms=1;
        assert(f.pipeline.Equip(f.a,f.la,fast,5));
        assert(f.pipeline.Inspect(f.a)->cooldown_ms==100);
        Status(f.pipeline.Fire(f.a,{f.la,2},1,Miss),PipelineStatus::Cooldown);
        Status(f.pipeline.Fire(f.a,{f.la,3},99,Miss),PipelineStatus::Cooldown);
        Combat(f.pipeline.Fire(f.a,{f.la,4},100,Miss),ShotStatus::Miss);
        assert(f.pipeline.Inspect(f.a)->cooldown_ms==1 && f.pipeline.Inspect(f.a)->ammo==4);
    }
    {
        Fixture f;f.Ready();
        auto future=f.pose;future.accepted_ms=10;
        assert(f.pipeline.SetAcceptedPose(f.a,f.la,future));
        Status(f.pipeline.Fire(f.a,{f.la,1},9,Miss),PipelineStatus::InvalidPose);
        Status(f.pipeline.Fire(f.a,{f.la,1},10,Miss),PipelineStatus::InvalidSequence);
        Combat(f.pipeline.Fire(f.a,{f.la,2},10,Miss),ShotStatus::Miss);
        // Exact age boundary is inclusive; the next millisecond is stale.
        Combat(f.pipeline.Fire(f.a,{f.la,3},1010,Miss),ShotStatus::Miss);
        Status(f.pipeline.Fire(f.a,{f.la,4},1011,Miss),PipelineStatus::StalePose);
        assert(f.pipeline.Inspect(f.a)->last_attempt==4 && f.pipeline.Inspect(f.a)->ammo==1);
    }
    {
        Fixture f;f.Ready(5);
        constexpr auto maximum=std::numeric_limits<uint64_t>::max();
        auto near_end=f.pose;near_end.accepted_ms=maximum-100;
        assert(f.pipeline.SetAcceptedPose(f.a,f.la,near_end));
        Combat(f.pipeline.Fire(f.a,{f.la,maximum-2},maximum-100,Miss),ShotStatus::Miss);
        Status(f.pipeline.Fire(f.a,{f.la,maximum-1},maximum-1,Miss),PipelineStatus::Cooldown);
        Combat(f.pipeline.Fire(f.a,{f.la,maximum},maximum,Miss),ShotStatus::Miss);
        const auto final=*f.pipeline.Inspect(f.a);
        assert(final.ammo==3 && final.last_attempt==maximum && final.last_fire_ms==maximum);
        Status(f.pipeline.Fire(f.a,{f.la,maximum},maximum,Miss),PipelineStatus::InvalidSequence);
        Status(f.pipeline.Fire(f.a,{f.la,1},maximum,Miss),PipelineStatus::InvalidSequence);
        Status(f.pipeline.Fire(f.a,{f.la,1},0,Miss),PipelineStatus::ClockRegressed);
        assert(*f.pipeline.Inspect(f.a)==final);
    }
    std::puts("TDM shot pipeline: server-owned pose/profile, replay/cadence/ammo, backend failures and lifecycle passed");
}
