#include "net/tdm/server_session.h"
#include <cassert>
#include <cstdio>

using namespace net::tdm;
namespace {
ServerRunId Run(){ServerRunId run;run.bytes[0]=1;return run;}
gameplay::Frame Frame(gameplay::Kind kind,std::span<const uint8_t> payload) {
    const auto encoded=gameplay::Encode(kind,payload);assert(encoded);gameplay::Reader reader;
    const auto result=reader.Feed(encoded->Bytes());assert(result.frame);return *result.frame;
}
auto Empty=[](const combat::ShotQuery&)->std::optional<combat::Contact>{return combat::Contact{};};
gameplay::Reply Reply(const ServerSession::Result& result) {
    assert(result.reply&&!result.close);gameplay::Reader reader;const auto frame=reader.Feed(result.reply->Bytes()).frame;
    assert(frame&&frame->kind==gameplay::Kind::ShotReply);const auto reply=gameplay::DecodeReply(frame->Payload());assert(reply);return *reply;
}
struct Fixture {
    ServerSession server{Run()};
    gameplay::Assigned Join(uint64_t transport,uint8_t principal,uint64_t now=0) {
        PrincipalId id;id.bytes[0]=principal;assert(server.Connected(transport,id,now));
        const auto result=server.Receive(transport,Frame(gameplay::Kind::Hello,gameplay::EncodeHello()),now,Empty);
        assert(result.reply&&!result.close);return Assignment(transport);
    }
    gameplay::Assigned Assignment(uint64_t transport){const auto result=server.Assignment(transport);assert(result);return *result;}
    void Equip(uint64_t transport,uint64_t now,float damage=100) {
        const auto assigned=Assignment(transport);
        assert(server.Equip(assigned.owner,{1,1,600000,damage,40},20));
        assert(server.SetAcceptedPose(assigned.owner,{{0,1,0},{0,0,1},now}));
    }
    ServerSession::Result Shot(uint64_t source,combat::LifeRef life,uint64_t sequence,uint64_t target,uint64_t now) {
        const auto victim=Assignment(target).life;
        return server.Receive(source,Frame(gameplay::Kind::Shot,*gameplay::EncodeShot({life,sequence})),now,
            [&](const combat::ShotQuery&)->std::optional<combat::Contact>{return combat::Contact{combat::Impact::Hit,victim,2};});
    }
};
}
int main(){
    {
        Fixture f;assert(f.server.Competitive());assert(f.server.StageRules({600000,2}));
        auto a=f.Join(1,1),b=f.Join(2,2);assert(f.server.MatchSnapshot().phase==match::Phase::Countdown);
        const auto old_a=a.life;assert(f.server.Tick(5000));a=f.Assignment(1);b=f.Assignment(2);
        assert(a.life!=old_a&&a.team==combat::Team::BlackOps&&b.team==combat::Team::SeventhWave);
        assert(f.server.Snapshot().entries[0]->ammo==0&&!f.server.Snapshot().entries[0]->has_pose);
        f.Equip(1,5000);f.Equip(2,5000);
        auto denied=f.Shot(1,a.life,1,2,5000);assert(denied.rule_blocked&&Reply(denied).combat==combat::ShotStatus::Blocked);
        assert(f.server.State(b.owner)->health==100&&Reply(denied).ammo==19);
        denied=f.Shot(1,a.life,2,2,6999);assert(denied.rule_blocked&&f.server.State(b.owner)->health==100);
        const auto killed=Reply(f.Shot(1,a.life,3,2,7000));assert(killed.combat==combat::ShotStatus::Killed);
        assert(f.server.State(b.owner)->health==0&&!f.server.MatchSnapshot().players[1]->alive);
        assert(f.server.MatchSnapshot().score[0]==1&&f.server.MatchSnapshot().players[0]->kills==1);
        assert(f.server.Tick(9999)&&f.server.State(b.owner)->health==0);
        assert(f.server.Tick(10000));const auto respawned=f.Assignment(2);
        assert(respawned.life!=b.life&&f.server.State(b.owner)->health==100);
        assert(!f.server.Snapshot().entries[1]->has_pose&&f.server.Snapshot().entries[1]->ammo==0);
        assert(Reply(f.Shot(2,b.life,1,1,10000)).status==combat::PipelineStatus::StaleLife);
        f.Equip(2,10000);
        const auto source_protected=f.Shot(2,respawned.life,1,1,10000);
        assert(source_protected.rule_blocked&&Reply(source_protected).combat==combat::ShotStatus::Blocked&&f.server.State(a.owner)->health==100);
        assert(Reply(f.Shot(1,a.life,4,2,12000)).combat==combat::ShotStatus::Killed);
        assert(f.server.MatchSnapshot().phase==match::Phase::Finished&&f.server.MatchSnapshot().winner==match::Winner::BlackOps);
        assert(f.server.StageRules({10000,1})&&f.server.MatchSnapshot().active.kill_limit==2);
        assert(f.server.AdminReset(12001));const auto reset_a=f.Assignment(1),reset_b=f.Assignment(2);
        assert(reset_a.life!=a.life&&reset_b.life!=respawned.life&&f.server.State(reset_b.owner)->health==100);
        assert(f.server.MatchSnapshot().active.kill_limit==1&&f.server.MatchSnapshot().score[0]==0);
        assert(Reply(f.Shot(1,a.life,5,2,12001)).status==combat::PipelineStatus::StaleLife);
        assert(f.server.ResetMap());const auto map_a=f.Assignment(1);
        assert(f.server.Snapshot().map_epoch==2&&map_a.life!=reset_a.life&&map_a.owner==reset_a.owner);
        assert(Reply(f.Shot(1,reset_a.life,1,2,12001)).status==combat::PipelineStatus::StaleLife);
        assert(Reply(f.Shot(1,map_a.life,1,2,12001)).status==combat::PipelineStatus::NoWeapon);
    }
    {
        Fixture f;std::array<gameplay::Assigned,4> players;
        for(unsigned i=0;i<4;++i)players[i]=f.Join(i+1,uint8_t(i+1));
        assert(f.server.Tick(5000));for(unsigned i=0;i<4;++i){players[i]=f.Assignment(i+1);f.Equip(i+1,5000,10);}
        const auto friendly=Reply(f.Shot(1,players[0].life,1,3,7000));
        assert(friendly.combat==combat::ShotStatus::FriendlyFire&&f.server.State(players[2].owner)->health==100);
        assert(f.server.MatchSnapshot().score[0]==0);
        assert(f.server.Tick(8000)&&f.server.Disconnected(4)); // Black2 / Wave1.
        assert(f.server.RequestTeam(players[0].owner,combat::Team::SeventhWave,8000));
        assert(f.server.State(players[0].owner)->team==combat::Team::BlackOps);
        // Wave player kills the pending switcher; team changes only at respawn.
        // Re-equip another weapon ID to choose an explicit lethal test profile.
        assert(f.server.Equip(players[1].owner,{2,1,600000,100,40},10));
        assert(Reply(f.Shot(2,players[1].life,1,1,8000)).combat==combat::ShotStatus::Killed);
        assert(f.server.State(players[0].owner)->team==combat::Team::BlackOps);
        assert(f.server.Tick(11000));const auto switched=f.Assignment(1);
        assert(switched.team==combat::Team::SeventhWave&&switched.life!=players[0].life);
        assert(f.server.MatchSnapshot().players[0]->team==switched.team&&f.server.State(switched.owner)->team==switched.team);
        assert(f.server.Snapshot().entries[0]->ammo==0);
    }
    {
        Fixture f;auto a=f.Join(1,1),b=f.Join(2,2);assert(f.server.Tick(5000));a=f.Assignment(1);b=f.Assignment(2);f.Equip(1,5000);f.Equip(2,5000);
        assert(Reply(f.Shot(1,a.life,1,2,7000)).combat==combat::ShotStatus::Killed);
        assert(f.server.Tick(7100)&&f.server.Disconnected(1));
        assert(f.server.MatchSnapshot().phase==match::Phase::Waiting&&f.server.State(b.owner)->health==0);
        assert(f.server.Tick(10000)&&f.server.State(b.owner)->health==100);
        const auto reborn=f.Assignment(2);assert(reborn.life!=b.life);
        auto reconnected=f.Join(3,1,10000);assert(reconnected.owner.slot==a.owner.slot&&reconnected.owner!=a.owner);
        assert(f.server.Tick(15000)&&f.server.MatchSnapshot().phase==match::Phase::Playing);
        assert(f.server.MatchSnapshot().score[0]==0&&f.Assignment(2).life!=reborn.life);
        assert(!f.server.Disconnected(1)&&f.server.State(reconnected.owner));
    }
    {
        Fixture f;auto a=f.Join(1,1),b=f.Join(2,2);f.Equip(1,0);
        const auto countdown=f.Shot(1,a.life,1,2,4000);
        assert(countdown.rule_blocked&&Reply(countdown).combat==combat::ShotStatus::Blocked);
        assert(f.server.State(b.owner)->health==100&&f.server.MatchSnapshot().score[0]==0);
        assert(f.server.Tick(5000));a=f.Assignment(1);b=f.Assignment(2);f.Equip(1,5000);
        const auto result=f.server.Receive(1,Frame(gameplay::Kind::Shot,*gameplay::EncodeShot({a.life,1})),7000,
            [&](const combat::ShotQuery&)->std::optional<combat::Contact>{
                assert(f.server.ResetMap());return combat::Contact{combat::Impact::Hit,b.life,2};
            });
        const auto reply=Reply(result);
        assert(reply.binding==combat::BindingStatus::StaleLife&&!reply.combat);
        assert(f.server.State(b.owner)->health==100&&f.server.MatchSnapshot().score[0]==0);
    }
    std::puts("TDM competitive session: rule-gated damage, HP/life reconciliation, score, respawn, teams and map reset passed");
}
