#include "mp_match_rig.h"
#include <cassert>
#include <cmath>
#include <cstdio>
// The fixture never loads Default(); provide its platform path dependency.
namespace app { std::string ExeDir(){return ".";} }
using namespace game::coop;
using namespace game::coop::anim;
constexpr int kParents[kBones] = {-1, 0, 1, 1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 14, 14, 14, 15, 16, 17, 19, 20, 21, 22};
static const Vec3 kPlaces[kBones] = {
    {0, 0, 0},       {0, 1.0f, 0},    {0, 1.0f, 0},    {-0.1f, 0.9f, 0}, {0.1f, 0.9f, 0},  {0, 1.1f, 0},
    {-0.1f, 0.5f, 0}, {0.1f, 0.5f, 0}, {0, 1.2f, 0},    {-0.1f, 0.1f, 0}, {0.1f, 0.1f, 0},  {0, 1.3f, 0},
    {-0.1f, 0.0f, 0.1f}, {0.1f, 0.0f, 0.1f}, {0, 1.45f, 0}, {0, 1.5f, 0}, {-0.02f, 1.45f, 0}, {0.02f, 1.45f, 0},
    {0, 1.65f, 0},   {-0.15f, 1.45f, 0}, {0.15f, 1.45f, 0}, {-0.33f, 1.2f, 0}, {0.33f, 1.2f, 0},
    {-0.48f, 1.0f, 0}, {0.48f, 1.0f, 0},
};

// An inverse bind with the bones turned by `turn` at rest (the engine's
// bones are not axis aligned; the retarget must not care).
static void MakeInverse(Quat turn, pose::Mat4* inverse) {
    for (int i = 0; i < kBones; ++i) {
        const pose::Mat4 bind = ToRows(turn, kPlaces[i]);
        pose::Mat4 inv = pose::Identity();
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) inv.m[r][c] = bind.m[c][r];
        for (int c = 0; c < 3; ++c)
            inv.m[3][c] = -(bind.m[3][0] * inv.m[0][c] + bind.m[3][1] * inv.m[1][c] + bind.m[3][2] * inv.m[2][c]);
        inverse[i] = inv;
    }
}

int main(){
    // Receiver timing/history must not alter a synchronized moving frame.
    {
        Locomotion sent;sent.started=true;sent.phase=.9998f;sent.speed=3.7f;sent.angle=-.8f;
        const uint32_t flags=PackGait(sent);
        assert((flags & 31)==0);
        Locomotion received;assert(UnpackGait(flags|31,received));
        assert(std::abs(received.phase-sent.phase)<1.f/1024);
        assert(std::abs(received.speed-sent.speed)<.02f);
        assert(std::abs(std::remainder(received.angle-sent.angle,6.2831853f))<.025f);
        assert(!UnpackGait(31,received));
        sent.phase=NAN;assert(PackGait(sent)==0);
        Library gait;
        Clip walk;walk.name="walk_fwd";walk.duration=1;walk.stride_ratio=1;
        walk.frames={Frame{},Frame{}};walk.frames[1].delta[6]={.3f,0,0,.9539392f};gait.clips.push_back(walk);
        Locomotion a,b;b.phase=.3f;b.speed=9;b.angle=2;b.started=true;
        MotionInput first;first.dt=.01f;first.synchronized=flags;
        MotionInput second=first;second.dt=.08f;second.speed=8;
        const auto x=Locomote(gait,a,first,1,nullptr), y=Locomote(gait,b,second,1,nullptr);
        assert(a.phase==b.phase&&a.speed==b.speed&&a.angle==b.angle);
        assert(std::abs(x.delta[6].x-y.delta[6].x)<1e-6f);
        assert(std::abs(x.delta[6].w-y.delta[6].w)<1e-6f);
    }

    pose::Mat4 inverse[kBones];MakeInverse(Quat{},inverse);
    const Bind bind=BindFromInverse(inverse);
    Library lib;
    for(int b=1;b<kBones;++b){lib.rest.mapped[b]=true;if(kDirChild[b]>=0){lib.rest.has_dir[b]=true;lib.rest.dir[b]=kPlaces[kDirChild[b]]-kPlaces[b];}}
    Clip hold;hold.name="rifle_hold";hold.duration=1;hold.frames={Frame{},Frame{}};lib.clips.push_back(hold);
    pvp::rig::Input input;input.generation=1;input.gait.dt=.02f;
    pvp::rig::State state;pose::Mat4 standing[kBones],crouched[kBones],aimed[kBones];
    assert(pvp::rig::Build(&lib,bind,kParents,input,state,standing));
    input.crouch=true;
    for(int i=0;i<100;++i)assert(pvp::rig::Build(&lib,bind,kParents,input,state,crouched));
    assert(PlaceOf(standing[1]).y-PlaceOf(crouched[1]).y>.31f);
    for(int foot:{9,10})assert(Length(PlaceOf(crouched[foot])-PlaceOf(standing[foot]))<.002f);
    assert(PlaceOf(crouched[15]).y<PlaceOf(standing[15]).y-.2f);
    input.crouch=false;input.pitch=.7f;
    for(int i=0;i<150;++i)assert(pvp::rig::Build(&lib,bind,kParents,input,state,aimed));
    // Aim rotates both arms as one assembly about the shared shoulder pivot.
    assert(std::abs(Length(PlaceOf(aimed[23])-PlaceOf(aimed[24]))-
                    Length(PlaceOf(standing[23])-PlaceOf(standing[24])))<.002f);
    input.shots=1;assert(pvp::rig::Build(&lib,bind,kParents,input,state,aimed));assert(state.stance.recoil>0);
    input.reload=true;
    for(int i=0;i<30;++i)assert(pvp::rig::Build(&lib,bind,kParents,input,state,aimed));
    assert(state.stance.reload>.9f&&state.stance.reload_time>.5f);
    // Brief packet jitter dropping reload for 2 frames must NOT restart reload_time to 0.
    const float reload_before_jitter = state.stance.reload_time;
    input.reload=false;
    for(int i=0;i<2;++i)assert(pvp::rig::Build(&lib,bind,kParents,input,state,aimed));
    assert(state.stance.reload_time >= reload_before_jitter);
    input.reload=true;
    assert(pvp::rig::Build(&lib,bind,kParents,input,state,aimed));
    assert(state.stance.reload_time >= reload_before_jitter);
    // Fresh stance must not tick a phantom grenade throw.
    assert(stance::State{}.throw_time >= 0.85f);
    input.generation=2;input.gait.dt=0;input.reload=false;input.pitch=0;
    assert(pvp::rig::Build(&lib,bind,kParents,input,state,aimed));
    assert(state.stance.recoil==0&&state.stance.reload==0&&state.stance.crouch==0&&state.stance.pitch==0);
    for(int i=0;i<kBones;++i)assert(Length(PlaceOf(aimed[i])-PlaceOf(standing[i]))<.002f);
    // Without the clips file (or without its clips) the base is the
    // skeleton's own bind pose and the stance still applies: the host's hit
    // rig must never be missing.
    {
        Library missing;
        pvp::rig::Base base = pvp::rig::Base::Clips;
        pvp::rig::State bare;
        pose::Mat4 a[kBones], b[kBones], c[kBones];
        pvp::rig::Input still;still.generation=1;still.gait.dt=.02f;
        assert(pvp::rig::Build(&missing,bind,kParents,still,bare,a,{},&base)&&base==pvp::rig::Base::Bind);
        for(int i=0;i<kBones;++i)assert(Length(PlaceOf(a[i])-kPlaces[i])<.002f);
        pvp::rig::State none;
        assert(pvp::rig::Build(nullptr,bind,kParents,still,none,b,{},&base)&&base==pvp::rig::Base::Bind);
        still.crouch=true;
        for(int i=0;i<100;++i)assert(pvp::rig::Build(nullptr,bind,kParents,still,none,b,{},&base));
        for(int foot:{9,10})assert(Length(PlaceOf(b[foot])-kPlaces[foot])<.002f);
        assert(PlaceOf(b[1]).y<kPlaces[1].y-.3f);
        // The rig's stance is the shared one: the same input on the same base
        // gives the same bones as stance::Apply (what the co-op body uses).
        for(int i=0;i<kBones;++i)c[i]=ToRows(bind.turn[i],bind.place[i]);
        stance::State shared;stance::Input in;in.crouch=true;
        for(int i=0;i<100;++i){
            for(int j=0;j<kBones;++j)c[j]=ToRows(bind.turn[j],bind.place[j]);
            stance::Apply(c,kParents,bind.place[1].y,in,.02f,{},shared);
        }
        for(int i=0;i<kBones;++i)assert(Length(PlaceOf(b[i])-PlaceOf(c[i]))<1e-4f);
        // The shares of the aim come from the caller (BLACK_COOP_ANIM_AIM).
        stance::Tuning flat;flat.aim_spine=0;flat.aim_arms=0;flat.aim_head=0;
        pvp::rig::State level;pvp::rig::Input up;up.generation=1;up.gait.dt=.02f;up.pitch=.8f;
        for(int i=0;i<200;++i)assert(pvp::rig::Build(nullptr,bind,kParents,up,level,c,flat));
        for(int i=0;i<kBones;++i)assert(Length(PlaceOf(c[i])-kPlaces[i])<.002f);
    }
    {
        pose::Mat4 native[kBones],out[kBones];
        for(int i=0;i<kBones;++i)native[i]=standing[i];
        // Distinct native head/hand offsets, not those of the package's hold.
        native[15].m[3][2]+=.18f;native[23].m[3][0]-=.2f;
        pvp::rig::NativeUpper reference;assert(reference.Capture(native));
        pvp::rig::State calibrated;pvp::rig::Input still;still.generation=1;
        pvp::rig::Base base;
        assert(pvp::rig::Build(&lib,bind,kParents,still,calibrated,out,{},&base,&reference));
        assert(base==pvp::rig::Base::Native);
        assert(Length(PlaceOf(out[15])-PlaceOf(native[15]))<1e-4f);
        assert(Length(PlaceOf(out[23])-PlaceOf(native[23]))<1e-4f);
        // Translation of the sampled actor must not become an offset in the proxy.
        for(auto& bone:native)for(int k=0;k<3;++k)bone.m[3][k]+=10.f;
        assert(reference.Capture(native));
        calibrated={};assert(pvp::rig::Build(nullptr,bind,kParents,still,calibrated,out,{},&base,&reference));
        assert(Length(PlaceOf(out[15])-PlaceOf(standing[15])-Vec3{0,0,.18f})<1e-4f);
        for(int foot:{9,10})assert(Length(PlaceOf(out[foot])-PlaceOf(standing[foot]))<1e-4f);
        native[15].m[3][0]=NAN;assert(!reference.Capture(native)&&!reference.valid);
        calibrated={};assert(pvp::rig::Build(nullptr,bind,kParents,still,calibrated,out,{},&base,&reference));
        assert(base==pvp::rig::Base::Bind); // invalid sample cannot poison the fallback
    }
    std::puts("canonical pvp rig: foot support, aim, recoil, reload, life reset, bind base and shared stance passed");
}
