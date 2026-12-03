#include "net/tdm/server_session.h"
#include <cassert>
#include <iostream>
using namespace net::tdm;
namespace {
struct Fixture {
    ServerRunId run=[] {ServerRunId value;value.bytes[0]=1;return value;}();
    ServerSession session{run};
    gameplay::Assigned a,b;
    arsenal::Backend backend;
    Fixture(){
        const arsenal::WeaponSpec spec{1,10,20,100,100,1000,25,50,.5f,0,1};
        assert(session.ConfigureArsenal(std::span{&spec,1},{200,2,100,1000},{1,0,0,5,1000,100,100,1000}));
        for(uint64_t channel=1;channel<=2;++channel){
            PrincipalId principal;principal.bytes[0]=uint8_t(channel);assert(session.Connected(channel,principal,0));
            const auto encoded=gameplay::Encode(gameplay::Kind::Hello,gameplay::EncodeHello());
            gameplay::Reader reader;const auto frame=reader.Feed(encoded->Bytes()).frame;assert(frame);
            const auto result=session.Receive(channel,*frame,0,[](const combat::ShotQuery&)->std::optional<combat::Contact>{return combat::Contact{};});assert(!result.close);
        }
        assert(session.Tick(5000));a=*session.Assignment(1);b=*session.Assignment(2);
        assert(session.GrantArsenal(a.owner,5000,30000,2));
        assert(session.GrantArsenal(b.owner,5000,30000,2));
        assert(session.SetArsenalPose(a.owner,{{0,0,0},{0,0,1},5000}));
        assert(session.Act(a.owner,{a.life,1},ServerSession::ArsenalAction::Select,1,5000,backend).status==arsenal::Status::Committed);
        backend.ray=[this](const arsenal::Ray&)->std::optional<arsenal::Contact>{return arsenal::Contact{combat::Impact::Hit,b.life,1};};
        backend.center=[](const combat::BoundState&)->std::optional<arsenal::Vec3>{return arsenal::Vec3{0,0,0};};
        backend.clear=[](const arsenal::Vec3&,const arsenal::Vec3&)->std::optional<bool>{return true;};
        backend.sweep=[](const arsenal::Vec3&,const arsenal::Vec3&)->std::optional<arsenal::Sweep>{return arsenal::Sweep{};};
    }
    void Aim(uint64_t now){assert(session.SetArsenalPose(a.owner,{{0,0,0},{0,0,1},now}));}
};
}
int main(){
    {
        Fixture f;
        assert(f.session.Act(f.a.owner,{f.a.life,2},ServerSession::ArsenalAction::Fire,0,5000,f.backend).status==arsenal::Status::RuleBlocked);
        assert(f.session.State(f.b.owner)->health==100);
        f.Aim(7000);
        auto result=f.session.Act(f.a.owner,{f.a.life,2},ServerSession::ArsenalAction::Fire,0,7000,f.backend);
        assert(result.status==arsenal::Status::Committed&&f.session.State(f.b.owner)->health<100);
        const auto health=f.session.State(f.b.owner)->health;
        assert(f.session.Act(f.a.owner,{f.a.life,2},ServerSession::ArsenalAction::Fire,0,7100,f.backend).status==arsenal::Status::InvalidSequence);
        assert(f.session.State(f.b.owner)->health==health);
        assert(f.session.Act(f.a.owner,{f.a.life,3},ServerSession::ArsenalAction::Melee,0,7100,f.backend).status==arsenal::Status::Committed);
        assert(f.session.State(f.b.owner)->health==0);
        assert(f.session.MatchSnapshot().score[0]==1&&f.session.MatchSnapshot().players[0]->kills==1);
    }
    {
        Fixture f;f.Aim(7000);
        assert(f.session.Act(f.a.owner,{f.a.life,2},ServerSession::ArsenalAction::Throw,0,7000,f.backend).status==arsenal::Status::Committed);
        assert(f.session.TickArsenal(7100,f.backend));
        assert(f.session.State(f.a.owner)->health==0&&f.session.State(f.b.owner)->health==0);
        const auto view=f.session.MatchSnapshot();
        assert(view.score[0]==1&&view.score[1]==0&&view.players[0]->kills==1&&view.players[0]->deaths==1);
        assert(f.session.TickArsenal(7200,f.backend));assert(f.session.MatchSnapshot().score==view.score);
    }
    {
        Fixture f;f.Aim(7000);
        assert(f.session.Act(f.a.owner,{f.a.life,2},ServerSession::ArsenalAction::Throw,0,7000,f.backend).status==arsenal::Status::Committed);
        assert(f.session.AdminReset(7050));
        assert(f.session.TickArsenal(7200,f.backend));
        assert(f.session.State(f.a.owner)->health==100&&f.session.State(f.b.owner)->health==100);
        assert(!f.session.Inventory(f.a.owner));
    }
    {
        Fixture f;f.Aim(7000);
        assert(f.session.Act(f.a.owner,{f.a.life,2},ServerSession::ArsenalAction::Throw,0,7000,f.backend).status==arsenal::Status::Committed);
        assert(f.session.Disconnected(1));
        // Empty opposing team suspends competition, so delayed damage is blocked.
        assert(f.session.TickArsenal(7100,f.backend));assert(f.session.State(f.b.owner)->health==100);
    }
    std::cout<<"TDM arsenal session: trusted HP/scoring, protection, melee, grenade self damage, replay and reset passed\n";
}
