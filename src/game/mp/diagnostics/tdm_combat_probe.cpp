#include "tdm_combat_probe.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "core/log.h"
#include "mp_puppet.h"
#include "mp_match_pure.h"
#include "layout.h"
#include "tdm_native_session.h"
#include "net/tdm/combat_authority.h"
#include "xdk/hle.h"

namespace game::tdm::combat_probe {
namespace {
namespace combat = net::tdm::combat;
using Vec = std::array<float,3>;
constexpr uint32_t kRequired = 2047;
std::atomic<uint32_t> evidence{0}, failures{0}, pairs{0}, wall_queries{0};
bool done=false, failed=false, have_health=false;
float protagonist_health=0;
uint32_t scratch=0;
combat::Authority authority;
std::optional<combat::LifeRef> life_a,life_b;
unsigned phase=0,restore_frames=0;

bool Enabled() {
    static const bool requested=[] {
        const char* value=std::getenv("BLACK_TDM_PROBE_COMBAT");
        return value && std::strcmp(value,"1")==0;
    }();
    return requested && native_session::Enabled();
}
void Fail(const char* why) {
    if (failed) return;
    ++failures;
    failed=true; done=true;
    LOGE("tdm_combat: result=failed reason=%s",why);
}
struct TraceResult { bool valid=false, hit=false; Vec point{}; float fraction=0; };
TraceResult Trace(const Vec& from, const Vec& to) {
    using namespace kernel;
    TraceResult result;
    ++wall_queries;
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
bool Unchanged(combat::EntityId entity,float hp) {
    const auto state=authority.Inspect(entity);
    return state && state->health==hp;
}
bool Expect(const combat::ResolvedShot& shot,combat::ShotStatus expected,const char* label) {
    const auto status=authority.ApplyResolvedShot(shot);
    LOGI("tdm_combat: case=%s result=%u expected=%u",label,unsigned(status),unsigned(expected));
    if (status!=expected) { Fail(label); return false; }
    return true;
}
// Return a native geometric result from the rendered target bones. The ray is
// explicitly aimed for the fixture, not produced by an equipped weapon.
combat::Impact Resolve(const Vec& origin,const Vec& direction,const float bones[25][3],bool* valid) {
    *valid=false;
    float norm=0;
    for (unsigned i=0;i<3;++i) {
        if (!std::isfinite(origin[i]) || !std::isfinite(direction[i])) {
            LOGE("tdm_combat: resolve=invalid reason=nonfinite_ray");
            return combat::Impact::Blocked;
        }
        norm+=direction[i]*direction[i];
    }
    if (!std::isfinite(norm) || std::fabs(norm-1)>.001f) {
        LOGE("tdm_combat: resolve=invalid reason=direction_norm norm=%.6f",norm);
        return combat::Impact::Blocked;
    }
    for (unsigned bone=0;bone<25;++bone) for (float value: std::array<float,3>{bones[bone][0],bones[bone][1],bones[bone][2]})
        if (!std::isfinite(value)) {
            LOGE("tdm_combat: resolve=invalid reason=nonfinite_bone");
            return combat::Impact::Blocked;
        }
    float range=0;
    const auto region=coop::pvp::RayBones(origin.data(),direction.data(),bones,40,&range);
    if (region==coop::pvp::HitRegion::None) {
        *valid=true;
        LOGI("tdm_combat: resolve=miss region=none range=none wall=not_queried");
        return combat::Impact::Miss;
    }
    if (!std::isfinite(range) || range<=.001f || range>40) {
        LOGE("tdm_combat: resolve=invalid reason=hit_range range=%.6f",range);
        return combat::Impact::Blocked;
    }
    Vec impact; for(unsigned i=0;i<3;++i) impact[i]=origin[i]+direction[i]*range;
    const auto wall=Trace(origin,impact);
    *valid=wall.valid;
    const float wall_distance=wall.hit?Distance(origin,wall.point):-1;
    const bool blocked=wall.valid && wall.hit && wall_distance+.05f<range;
    LOGI("tdm_combat: resolve=%s region=%s range=%.6f wall_valid=%u wall_hit=%u wall_distance=%.6f wall_fraction=%.6f "
         "origin=%.3f,%.3f,%.3f direction=%.3f,%.3f,%.3f",
         !wall.valid?"invalid":blocked?"blocked":"hit",coop::pvp::RegionName(region),range,
         wall.valid?1u:0u,wall.hit?1u:0u,wall_distance,wall.fraction,
         origin[0],origin[1],origin[2],direction[0],direction[1],direction[2]);
    if (!wall.valid || blocked) return combat::Impact::Blocked;
    return combat::Impact::Hit;
}
}

void Observe(const Bodies& bodies) {
    using namespace kernel;
    if (!Enabled() || failed || !bodies[0] || !bodies[1]) return;
    const uint32_t world=R32(layout::kWorld);
    if (!world) return;
    const float health=G<float>(world+layout::kWorldPlayer+layout::coop::kActorHealth);
    if (!std::isfinite(health)) { Fail("protagonist_health_not_finite"); return; }
    if (!have_health) { protagonist_health=health; have_health=true; }
    if (health!=protagonist_health) { Fail("protagonist_health_changed"); return; }
    if (done) return;
    // Constant Veblensk fixture from the audited native geometry hit. Ground
    // projection uses geometry only, never the protagonist's transform.
    Vec feet[2]={{-4.228f,-.271f,52.602f},{-2.428f,-.271f,52.602f}};
    for (auto& position:feet) {
        Vec from=position,to=position; from[1]+=2; to[1]-=4;
        const auto ground=Trace(from,to);
        if (!ground.valid || !ground.hit) return;
        position[1]=ground.point[1]+.08f;
    }
    if (!Pose(*bodies[0],feet[0],0) || !Pose(*bodies[1],feet[1],3.14159265f)) return;
    coop::Body::NativeSnapshot snapshot[2];
    float bones[2][25][3];
    for (unsigned i=0;i<2;++i)
        if (!bodies[i]->SnapshotNativeBody(&snapshot[i]) || !bodies[i]->HitBones(bones[i])) return;
    const uint64_t bytes=sizeof(snapshot[0].bones);
    if (snapshot[0].actor==snapshot[1].actor ||
        snapshot[0].actor==world+layout::kWorldPlayer || snapshot[1].actor==world+layout::kWorldPlayer ||
        snapshot[0].animation==snapshot[1].animation || snapshot[0].clip==snapshot[1].clip ||
        !(uint64_t(snapshot[0].pose)+bytes<=snapshot[1].pose ||
          uint64_t(snapshot[1].pose)+bytes<=snapshot[0].pose)) {
        Fail("body_identity_or_pose_storage_alias"); return;
    }
    const auto pair=++pairs;
    if (pair<60) return;
    const Vec origin_a=Bone(bones[0],18),origin_b=Bone(bones[1],18);
    bool valid=false;
    const auto& a=life_a;
    const auto& b=life_b;
    using combat::Impact; using combat::ShotStatus;
    if (phase==0) {
        const auto ab=Resolve(origin_a,Direction(origin_a,Bone(bones[1],11)),bones[1],&valid);
        if (!valid || ab!=combat::Impact::Hit) { Fail("fixture_ab_not_clear_hit"); return; }
        const auto ba=Resolve(origin_b,Direction(origin_b,Bone(bones[0],11)),bones[0],&valid);
        if (!valid || ba!=combat::Impact::Hit) { Fail("fixture_ba_not_clear_hit"); return; }
        const Vec up={0,1,0};
        if (Resolve(origin_a,up,bones[1],&valid)!=combat::Impact::Miss || !valid) {
            Fail("fixture_up_ray_not_miss"); return;
        }
        life_a=authority.Spawn(combat::Team::BlackOps,100);
        life_b=authority.Spawn(combat::Team::SeventhWave,100);
        if (!a || !b) { Fail("authority_spawn"); return; }
        if (!Expect({*a,1,ab,*b,10},ShotStatus::Hit,"a_to_b") ||
            !Unchanged(a->entity,100) || !Unchanged(b->entity,90)) { Fail("a_to_b_health"); return; }
        evidence.fetch_or(1);
        if (!Expect({*b,1,ba,*a,10},ShotStatus::Hit,"b_to_a") ||
            !Unchanged(a->entity,90) || !Unchanged(b->entity,90)) { Fail("b_to_a_health"); return; }
        evidence.fetch_or(2);
        if (!Expect({*a,2,Impact::Miss,std::nullopt,0},ShotStatus::Miss,"miss") ||
            !Unchanged(a->entity,90) || !Unchanged(b->entity,90)) { Fail("miss_health"); return; }
        evidence.fetch_or(4);
        // Find an actual obstacle, then position the target's real actor beyond it.
        // The placement is deliberately not a valid movement or respawn location.
        const Vec initial_torso=Bone(bones[1],11);
        Vec torso_offset;
        for (unsigned i=0;i<3;++i) torso_offset[i]=initial_torso[i]-feet[1][i];
        bool occluded=false;
        for (unsigned step=0;step<32 && !occluded;++step) {
            const float angle=float(step)*6.2831853f/32;
            const Vec direction={std::cos(angle),0,std::sin(angle)};
            Vec end; for(unsigned i=0;i<3;++i) end[i]=origin_a[i]+direction[i]*24;
            const auto wall=Trace(origin_a,end);
            if (!wall.valid) { Fail("wall_query_invalid"); return; }
            if (!wall.hit || Distance(origin_a,wall.point)<1 || Distance(origin_a,wall.point)>22) continue;
            Vec behind;
            for(unsigned i=0;i<3;++i)
                behind[i]=wall.point[i]+direction[i]*1.5f-torso_offset[i];
            if (!Pose(*bodies[1],behind,3.14159265f) ||
                !bodies[1]->SnapshotNativeBody(&snapshot[1]) || !bodies[1]->HitBones(bones[1])) continue;
            const auto result=Resolve(origin_a,Direction(origin_a,Bone(bones[1],11)),bones[1],&valid);
            occluded=valid && result==combat::Impact::Blocked;
            if (occluded) LOGI("tdm_combat: wall=observed fraction=%.4f at=%.3f,%.3f,%.3f target=%.3f,%.3f,%.3f",
                wall.fraction,wall.point[0],wall.point[1],wall.point[2],behind[0],behind[1],behind[2]);
        }
        if (!occluded) { Fail("no_native_wall_fixture"); return; }
        if (!Expect({*a,3,Impact::Blocked,std::nullopt,0},ShotStatus::Blocked,"native_wall") ||
            !Unchanged(a->entity,90) || !Unchanged(b->entity,90)) { Fail("blocked_health"); return; }
        evidence.fetch_or(8);
        // Deliberately proposed hits below test admission rejection, not collision.
        if (!Expect({*a,3,Impact::Hit,*b,10},ShotStatus::InvalidSequence,"duplicate") ||
            !Unchanged(b->entity,90)) { Fail("duplicate_health"); return; }
        evidence.fetch_or(16);
        phase=1;
        LOGI("tdm_combat: phase=restore_wait ticks_required=30");
        return;
    }
    // Thirty ordinary world ticks restore both real actors before the next
    // resolution. Never reuse a ray or a native animation result from the warp.
    if (++restore_frames<30) return;
    LOGI("tdm_combat: phase=restored ticks=%u origin_a=%.3f,%.3f,%.3f target_b=%.3f,%.3f,%.3f",
         restore_frames,origin_a[0],origin_a[1],origin_a[2],bones[1][11][0],bones[1][11][1],bones[1][11][2]);
    const auto lethal=Resolve(origin_a,Direction(origin_a,Bone(bones[1],11)),bones[1],&valid);
    if (!valid || lethal!=Impact::Hit) { Fail("lethal_current_ray_not_clear_hit"); return; }
    if (!Expect({*a,4,lethal,*b,100},ShotStatus::Killed,"lethal") ||
        !Unchanged(b->entity,0) || !Unchanged(a->entity,90)) { Fail("lethal_health"); return; }
    evidence.fetch_or(32);
    if (!Expect({*b,2,Impact::Hit,*a,10},ShotStatus::DeadShooter,"dead_fire") ||
        !Unchanged(a->entity,90)) { Fail("dead_fire_health"); return; }
    evidence.fetch_or(64);
    const auto reborn=authority.Respawn(*b);
    if (!reborn || reborn->generation!=b->generation+1 || !Unchanged(b->entity,100)) {
        Fail("respawn"); return;
    }
    evidence.fetch_or(128);
    if (!Expect({*b,2,Impact::Hit,*a,10},ShotStatus::StaleShooter,"stale_shooter") ||
        !Unchanged(a->entity,90)) { Fail("stale_shooter_health"); return; }
    evidence.fetch_or(256);
    if (!Expect({*a,5,Impact::Hit,*b,10},ShotStatus::StaleTarget,"stale_target") ||
        !Unchanged(b->entity,100)) { Fail("stale_target_health"); return; }
    evidence.fetch_or(512);
    if (G<float>(world+layout::kWorldPlayer+layout::coop::kActorHealth)!=protagonist_health) {
        Fail("protagonist_health_changed_after_combat"); return;
    }
    evidence.fetch_or(1024);
    done=true;
    LOGI("tdm_combat: result=passed evidence=%u required=%u pairs=%u protagonist_hp=%.3f actor_a=%08X actor_b=%08X network_participants=0",
         evidence.load(),kRequired,pairs.load(),protagonist_health,bodies[0]->Actor(),bodies[1]->Actor());
}
void Summary() {
    if (!Enabled()) return;
    LOGI("tdm_combat: summary evidence=%u required=%u pairs=%u failures=%u wall_queries=%u",
         evidence.load(),kRequired,pairs.load(),failures.load(),wall_queries.load());
}
}
