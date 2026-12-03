#include "tdm_shot_probe.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

#include "core/log.h"
#include "mp_puppet.h"
#include "layout.h"
#include "tdm_hitscan.h"
#include "tdm_native_session.h"
#include "net/tdm/shot_pipeline.h"
#include "xdk/hle.h"

namespace game::tdm::shot_probe {
namespace {
namespace combat=net::tdm::combat;
using Vec=std::array<float,3>;
using Clock=std::chrono::steady_clock;
constexpr uint32_t kRequired=4095;
std::atomic<uint32_t> evidence{0},failures{0},pairs{0},native_queries{0},backend_queries{0};
bool failed=false,done=false,initialized=false,have_health=false;
float protagonist_health=0;
uint32_t scratch=0;
unsigned phase=0,restore_ticks=0;
uint64_t last_event=0;
const Clock::time_point started=Clock::now();
net::tdm::ServerRunId FixtureRun() { net::tdm::ServerRunId run;run.bytes[0]=0x53;return run; }
net::tdm::PrincipalId FixturePrincipal(unsigned index) {
    net::tdm::PrincipalId principal;principal.bytes[0]=uint8_t(index+1);return principal;
}
// Diagnostic identities only: no network admission or authentication is proved.
net::tdm::Participants participants(FixtureRun());
combat::Bindings bindings(participants);
combat::ShotPipeline pipeline(bindings);
std::array<net::tdm::ParticipantRef,2> owners;
std::array<combat::LifeRef,2> lives;
bool Enabled() {
    static const bool requested=[] {
        const char* value=std::getenv("BLACK_TDM_PROBE_SHOTS");
        return value && std::strcmp(value,"1")==0;
    }();
    return requested && native_session::Enabled();
}
void Fail(const char* reason) {
    if(failed) return;
    failed=true;++failures;
    LOGE("tdm_shots: result=failed phase=%u reason=%s",phase,reason);
}
struct TraceResult { bool valid=false, hit=false; Vec point{}; float fraction=0; };
TraceResult Trace(const Vec& from, const Vec& to) {
    using namespace kernel;
    TraceResult result;
    ++native_queries;
    for (unsigned i=0;i<3;++i) if (!std::isfinite(from[i]) || !std::isfinite(to[i])) return result;
    const uint32_t world=R32(layout::kWorld);
    if (!world) return result;
    if (!scratch) scratch=mem::AllocSystem(0x100,16);
    if (!scratch) return result;
    const float a[4]={from[0],from[1],from[2],1}, b[4]={to[0],to[1],to[2],1};
    std::memcpy(HostPtr(scratch),a,sizeof a);
    std::memcpy(HostPtr(scratch+16),b,sizeof b);
    std::memset(HostPtr(scratch+32),0,64);
    G<float>(scratch+64)=std::numeric_limits<float>::quiet_NaN();
    auto& context=CurrentContext(); const auto saved=context;
    context.eax=scratch; context.ecx=scratch+16;
    result.hit=(CallGuest(context,0x001DAFF0,{world,3,0,1,scratch+32})&0xff)!=0;
    context=saved;
    // A native miss is a valid clear segment; result storage is unspecified.
    if (!result.hit) { result.valid=true; return result; }
    result.fraction=G<float>(scratch+64);
    std::memcpy(result.point.data(),HostPtr(scratch+32),12);
    result.valid=std::isfinite(result.fraction) && result.fraction>=0 && result.fraction<=1;
    for (float value:result.point) result.valid=result.valid && std::isfinite(value);
    return result;
}
float Distance(const Vec& a,const Vec& b) {
    float sum=0; for (unsigned i=0;i<3;++i) { const float d=a[i]-b[i]; sum+=d*d; }
    return std::sqrt(sum);
}
Vec Bone(const float bones[25][3],unsigned index) {
    return {bones[index][0],bones[index][1],bones[index][2]};
}
Vec Direction(const Vec& from,const Vec& to) {
    const float distance=Distance(from,to);
    if (!std::isfinite(distance) || distance<.001f) return {};
    return {(to[0]-from[0])/distance,(to[1]-from[1])/distance,(to[2]-from[2])/distance};
}
bool Pose(coop::Body& body,const Vec& position,float yaw) {
    coop::Body::NativePose pose;
    std::copy(position.begin(),position.end(),pose.position);
    pose.yaw=yaw; pose.procedural=true;
    return body.TickNativeBody(pose);
}

bool Scene(const Bodies& bodies,std::vector<hitscan::TargetRig>& targets) {
    for(const auto& bound:bindings.Snapshot()) if(bound) {
        unsigned index=2;
        for(unsigned i=0;i<2;++i) if(bound->owner==owners[i] && bound->entity.life==lives[i]) index=i;
        if(index==2 || !bodies[index]) return false;
        coop::Body::NativeSnapshot snapshot;
        hitscan::TargetRig target;
        if(!bodies[index]->SnapshotNativeBody(&snapshot) || !bodies[index]->HitBones(target.bones)) return false;
        target.life=bound->entity.life;target.health=bound->entity.health;
        targets.push_back(target);
    }
    return targets.size()==2;
}
std::optional<combat::Contact> Backend(const combat::ShotQuery& query,const Bodies& bodies,bool inject_failure=false) {
    ++backend_queries;
    std::vector<hitscan::TargetRig> scene;
    if(!Scene(bodies,scene)) return {};
    return hitscan::Resolve(query,scene,[&](const combat::ShotQuery& ray,float limit)->std::optional<hitscan::Obstruction>{
        if(inject_failure) {
            LOGI("tdm_shots: fault=injected_trace_failure native_fault=unproven");
            return {};
        }
        Vec end;for(unsigned i=0;i<3;++i) end[i]=ray.origin[i]+ray.direction[i]*limit;
        const auto result=Trace(ray.origin,end);
        if(!result.valid) return {};
        LOGI("tdm_shots: trace hit=%u fraction=%.6f body_distance=%.6f",result.hit?1u:0u,result.fraction,limit);
        return hitscan::Obstruction{result.hit,result.hit?result.fraction*limit:0};
    });
}
bool SetRay(unsigned index,const Vec& origin,const Vec& direction,uint64_t now) {
    if(!pipeline.SetAcceptedPose(owners[index],lives[index],{origin,direction,now})) {
        Fail("server_pose_rejected");return false;
    }
    return true;
}
bool Fire(unsigned index,uint64_t sequence,uint64_t now,const Bodies& bodies,
          combat::PipelineStatus expected,std::optional<combat::ShotStatus> expected_combat={},bool fault=false) {
    const auto result=pipeline.Fire(owners[index],{lives[index],sequence},now,
        [&](const combat::ShotQuery& query){return Backend(query,bodies,fault);});
    LOGI("tdm_shots: fire source=%u sequence=%llu status=%u expected=%u combat=%d",
         index,static_cast<unsigned long long>(sequence),unsigned(result.status),unsigned(expected),
         result.outcome && result.outcome->combat ? int(*result.outcome->combat):-1);
    if(result.status!=expected ||
        (expected_combat && (!result.outcome || result.outcome->binding!=combat::BindingStatus::Resolved || result.outcome->combat!=expected_combat))) {
        Fail("pipeline_decision");return false;
    }
    return true;
}
bool Health(unsigned index,float expected) {
    const auto state=bindings.Resolve(owners[index]);return state && state->health==expected;
}
}

void Observe(const Bodies& bodies) {
    using namespace kernel;
    if(!Enabled() || failed || !bodies[0] || !bodies[1]) return;
    const uint32_t world=R32(layout::kWorld);if(!world) return;
    const float health=G<float>(world+layout::kWorldPlayer+layout::coop::kActorHealth);
    if(!std::isfinite(health)) {Fail("protagonist_health_invalid");return;}
    if(!have_health) {protagonist_health=health;have_health=true;}
    if(health!=protagonist_health) {Fail("protagonist_health_changed");return;}
    if(done) return;
    Vec feet[2]={{-4.228f,-.271f,52.602f},{-2.428f,-.271f,52.602f}};
    for(auto& position:feet) {
        Vec from=position,to=position;from[1]+=2;to[1]-=4;
        const auto ground=Trace(from,to);
        if(!ground.valid || !ground.hit) return;
        position[1]=ground.point[1]+.08f;
    }
    if(!Pose(*bodies[0],feet[0],0) || !Pose(*bodies[1],feet[1],3.14159265f)) return;
    coop::Body::NativeSnapshot snapshots[2];float bones[2][25][3];
    for(unsigned i=0;i<2;++i)
        if(!bodies[i]->SnapshotNativeBody(&snapshots[i]) || !bodies[i]->HitBones(bones[i])) return;
    const uint64_t bytes=sizeof(snapshots[0].bones);
    if(snapshots[0].actor==snapshots[1].actor || snapshots[0].actor==world+layout::kWorldPlayer ||
       snapshots[1].actor==world+layout::kWorldPlayer || snapshots[0].animation==snapshots[1].animation ||
       snapshots[0].clip==snapshots[1].clip || !(uint64_t(snapshots[0].pose)+bytes<=snapshots[1].pose ||
       uint64_t(snapshots[1].pose)+bytes<=snapshots[0].pose)) {Fail("instance_alias");return;}
    if(++pairs<60) return;
    evidence.fetch_or(2048);
    const uint64_t now=uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-started).count());
    if(!initialized) {
        for(unsigned i=0;i<2;++i) {
            const auto admission=participants.AdmitVerified(FixturePrincipal(i));
            if(!admission.ref) {Fail("fixture_admission");return;}
            owners[i]=*admission.ref;
            const auto life=bindings.SpawnBinding(owners[i],i==0?combat::Team::BlackOps:combat::Team::SeventhWave,100);
            if(!life) {Fail("fixture_binding");return;}
            lives[i]=*life;
            // Values belong to this fixture, not the product weapon catalog.
            if(!pipeline.Equip(owners[i],lives[i],{9101,100,1000,10,40},6)) {Fail("fixture_equipment");return;}
        }
        initialized=true;
        LOGI("tdm_shots: fixture local_principals=2 authenticated_network_clients=0 weapon=9101 ammo=6 damage=10 interval_ms=100");
    }
    const Vec origin=Bone(bones[0],18),target=Bone(bones[1],11),up={0,1,0};
    using combat::PipelineStatus;using combat::ShotStatus;
    if(phase==0) {
        if(!SetRay(0,origin,Direction(origin,target),now) || !Fire(0,1,now,bodies,PipelineStatus::Committed,ShotStatus::Hit) ||
           !Health(0,100) || !Health(1,90)) {Fail("bilateral_a");return;}
        evidence.fetch_or(1);
        const Vec other=Bone(bones[1],18);
        if(!SetRay(1,other,Direction(other,Bone(bones[0],11)),now) || !Fire(1,1,now,bodies,PipelineStatus::Committed,ShotStatus::Hit) ||
           !Health(0,90) || !Health(1,90)) {Fail("bilateral_b");return;}
        evidence.fetch_or(2);
        const auto queries=backend_queries.load();
        if(!Fire(0,1,now,bodies,PipelineStatus::InvalidSequence) || backend_queries!=queries) {Fail("duplicate_backend");return;}
        evidence.fetch_or(16);
        if(!Fire(0,2,now,bodies,PipelineStatus::Cooldown) || backend_queries!=queries) {Fail("cooldown_backend");return;}
        last_event=now;phase=1;return;
    }
    if(phase==3 && ++restore_ticks<30) return;
    if(now-last_event<100) return;
    if(phase==1) {
        const auto queries=backend_queries.load();
        if(!Fire(0,2,now,bodies,PipelineStatus::InvalidSequence) || backend_queries!=queries) {Fail("cooldown_replay_backend");return;}
        evidence.fetch_or(32);
        std::vector<hitscan::TargetRig> scene;if(!Scene(bodies,scene)) {Fail("invalid_ray_scene");return;}
        bool traced=false;
        const combat::ShotQuery invalid{lives[0],3,9101,origin,{0,0,0},40};
        if(hitscan::Resolve(invalid,scene,[&](const auto&,float)->std::optional<hitscan::Obstruction>{traced=true;return hitscan::Obstruction{};}) || traced) {
            Fail("invalid_ray_not_closed");return;
        }
        evidence.fetch_or(256);
        if(!SetRay(0,origin,up,now) || !Fire(0,3,now,bodies,PipelineStatus::Committed,ShotStatus::Miss) || !Health(1,90)) return;
        evidence.fetch_or(4);last_event=now;phase=2;return;
    }
    if(phase==2) {
        const Vec torso=Bone(bones[1],11);Vec offset;
        for(unsigned i=0;i<3;++i) offset[i]=torso[i]-feet[1][i];
        bool found=false;
        for(unsigned step=0;step<32 && !found;++step) {
            const float angle=float(step)*6.2831853f/32;const Vec direction={std::cos(angle),0,std::sin(angle)};
            Vec end;for(unsigned i=0;i<3;++i) end[i]=origin[i]+direction[i]*24;
            const auto wall=Trace(origin,end);
            if(!wall.valid) {Fail("wall_search_invalid");return;}
            if(!wall.hit || Distance(origin,wall.point)<1 || Distance(origin,wall.point)>22) continue;
            Vec behind;for(unsigned i=0;i<3;++i) behind[i]=wall.point[i]+direction[i]*1.5f-offset[i];
            if(!Pose(*bodies[1],behind,3.14159265f) || !bodies[1]->SnapshotNativeBody(&snapshots[1]) || !bodies[1]->HitBones(bones[1])) continue;
            if(!SetRay(0,origin,Direction(origin,Bone(bones[1],11)),now)) return;
            // Inspect the same real-body scene before spending an intent.
            const auto contact=Backend({lives[0],4,9101,origin,Direction(origin,Bone(bones[1],11)),40},bodies);
            found=contact && contact->impact==combat::Impact::Blocked;
        }
        if(!found) {Fail("native_occlusion_not_found");return;}
        if(!Fire(0,4,now,bodies,PipelineStatus::Committed,ShotStatus::Blocked) || !Health(1,90)) return;
        evidence.fetch_or(8);last_event=now;phase=3;return;
    }
    if(phase==3) {
        if(!SetRay(0,origin,Direction(origin,target),now) || !Fire(0,5,now,bodies,PipelineStatus::Committed,ShotStatus::Hit) || !Health(1,80)) return;
        evidence.fetch_or(512);last_event=now;phase=4;return;
    }
    if(phase==4) {
        if(!SetRay(0,origin,Direction(origin,target),now) || !Fire(0,6,now,bodies,PipelineStatus::BackendFailure,{},true) ||
           !Health(1,80) || pipeline.Inspect(owners[0])->ammo!=1) {Fail("fault_resource_accounting");return;}
        evidence.fetch_or(128);last_event=now;phase=5;return;
    }
    if(phase==5) {
        if(!SetRay(0,origin,up,now) || !Fire(0,7,now,bodies,PipelineStatus::Committed,ShotStatus::Miss)) return;
        last_event=now;phase=6;return;
    }
    if(phase==6) {
        const auto queries=backend_queries.load();
        if(!SetRay(0,origin,up,now) || !Fire(0,8,now,bodies,PipelineStatus::NoAmmo) || backend_queries!=queries ||
           pipeline.Inspect(owners[0])->ammo!=0 || !Health(0,90) || !Health(1,80)) {Fail("ammo_backend");return;}
        evidence.fetch_or(64|1024);done=true;
        LOGI("tdm_shots: result=passed evidence=%u required=%u pairs=%u protagonist_hp=%.3f native_participants=0 local_fixture_entities=2",
             evidence.load(),kRequired,pairs.load(),protagonist_health);
    }
}
void Summary() {
    if(!Enabled()) return;
    LOGI("tdm_shots: summary evidence=%u required=%u pairs=%u failures=%u native_queries=%u backend_queries=%u",
         evidence.load(),kRequired,pairs.load(),failures.load(),native_queries.load(),backend_queries.load());
}
}
