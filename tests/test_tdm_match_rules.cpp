#include "net/tdm/match_rules.h"
#include <cassert>
#include <cstdio>
#include <type_traits>
using namespace net::tdm;
namespace rules=net::tdm::match;
using Team=net::tdm::combat::Team;
namespace {
ServerRunId Run(){ServerRunId value;value.bytes[0]=1;return value;}
struct Fixture {
    Participants registry{Run()};rules::Match match{registry};
    ParticipantRef Add(uint8_t principal,std::optional<Team> desired,uint64_t now) {
        PrincipalId id;id.bytes[0]=principal;auto admitted=registry.AdmitVerified(id);assert(admitted.ref);
        assert(match.Join(*admitted.ref,desired,now));return *admitted.ref;
    }
    rules::LifeToken Token(ParticipantRef ref){return *match.Token(ref);}
    void Kill(ParticipantRef a,ParticipantRef b,uint64_t now){assert(match.Death(Token(b),Token(a),now)==rules::DeathStatus::Recorded);}
};
}
int main(){
    static_assert(!std::is_copy_constructible_v<rules::Match>);
    static_assert(!std::is_constructible_v<rules::Match,Participants&&>);
    {
        Fixture f;auto a=f.Add(1,Team::BlackOps,0);assert(f.match.Snapshot().phase==rules::Phase::Waiting);
        auto b=f.Add(2,Team::BlackOps,10); // Preference cannot stack the larger side.
        assert(f.match.Resolve(b)->team==Team::SeventhWave&&f.match.Snapshot().phase==rules::Phase::Countdown);
        assert(f.match.Tick(5009)&&f.match.Snapshot().phase==rules::Phase::Countdown);
        assert(f.match.Tick(5010)&&f.match.Snapshot().phase==rules::Phase::Playing);
        assert(!f.match.CanDamage(f.Token(a),f.Token(b),7009));
        assert(f.match.CanDamage(f.Token(a),f.Token(b),7010));
        const auto old_b=f.Token(b);f.Kill(a,b,7010);
        assert(f.match.Snapshot().score[0]==1&&f.match.Resolve(a)->kills==1&&f.match.Resolve(b)->deaths==1);
        assert(f.match.Death(old_b,f.Token(a),7011)==rules::DeathStatus::AlreadyDead);
        assert(f.match.Tick(10009)&&!f.match.Resolve(b)->alive);
        assert(f.match.Tick(10010)&&f.match.Resolve(b)->alive&&f.Token(b).generation==old_b.generation+1);
        assert(f.match.Death(old_b,f.Token(a),10010)==rules::DeathStatus::StaleLife);
        assert(!f.match.CanDamage(f.Token(a),f.Token(b),12009));
        assert(f.match.CanDamage(f.Token(a),f.Token(b),12010));
        assert(f.match.Tick(12010)&&!f.match.Tick(12009));
        const auto score=f.match.Snapshot().score;
        assert(f.match.Death(f.Token(b),{},12010)==rules::DeathStatus::Recorded);
        assert(f.match.Snapshot().score==score);
        assert(f.match.Tick(15010));
        assert(f.match.Death(f.Token(b),f.Token(b),15010)==rules::DeathStatus::Recorded);
        assert(f.match.Snapshot().score==score);
    }
    {
        Fixture f;auto a=f.Add(1,Team::BlackOps,0),b=f.Add(2,Team::SeventhWave,0);
        assert(!f.match.StageRules({0,1})&&!f.match.StageRules({1,0}));
        assert(f.match.StageRules({10000,2}));assert(f.match.Tick(5000));
        assert((f.match.Snapshot().active==rules::Rules{10000,2}));
        assert(f.match.StageRules({20000,1}));assert(f.match.Snapshot().active.kill_limit==2);
        f.Kill(a,b,7000);assert(f.match.Snapshot().phase==rules::Phase::Playing);
        assert(f.match.Tick(10000));
        f.Kill(a,b,12000);assert(f.match.Snapshot().phase==rules::Phase::Finished&&f.match.Snapshot().winner==rules::Winner::BlackOps);
        const auto previous=f.Token(a);assert(f.match.AdminReset(12001));
        assert(f.match.Snapshot().phase==rules::Phase::Playing&&f.match.Snapshot().started_ms==12001&&f.match.Snapshot().score[0]==0);
        assert(f.match.Snapshot().active.kill_limit==1&&f.Token(a).epoch!=previous.epoch);
        assert(f.match.Death(f.Token(b),previous,14001)==rules::DeathStatus::InvalidShooter);
        assert(f.match.Death(f.Token(b),f.Token(a),32001)==rules::DeathStatus::NotPlaying);
        assert(f.match.Snapshot().winner==rules::Winner::Draw&&f.match.Snapshot().reason==rules::EndReason::Time);
    }
    {
        Fixture f;auto a=f.Add(1,Team::BlackOps,0),b=f.Add(2,Team::SeventhWave,0);
        assert(f.match.Tick(5000));auto old=f.Token(a);
        assert(f.registry.Remove(b));assert(f.match.Leave(b,6000));
        assert(f.match.Snapshot().phase==rules::Phase::Waiting&&f.Token(a).epoch!=old.epoch);
        assert(!f.match.CanDamage(f.Token(a),f.Token(a),8000));
        auto replacement=f.Add(2,Team::SeventhWave,7000);assert(replacement.slot==b.slot&&replacement!=b);
        assert(!f.match.Leave(b,7000)&&f.match.Resolve(replacement));
        assert(f.match.Tick(11999)&&f.match.Snapshot().phase==rules::Phase::Countdown);
        assert(f.match.Tick(12000)&&f.match.Snapshot().phase==rules::Phase::Playing);
        assert(f.match.Snapshot().score[0]==0&&f.match.Snapshot().started_ms==12000);
        assert(f.registry.Remove(replacement));assert(f.match.Tick(13000)&&f.match.Snapshot().phase==rules::Phase::Waiting);
        assert(f.match.AdminReset(14000)&&f.match.Snapshot().phase==rules::Phase::Waiting);
        auto c=f.Add(3,Team::SeventhWave,15000);assert(f.match.Snapshot().phase==rules::Phase::Countdown);
        assert(f.match.Leave(c,16000)&&f.match.Snapshot().phase==rules::Phase::Waiting);
    }
    {
        Fixture f;std::array<ParticipantRef,8> p;
        for(uint8_t i=0;i<8;++i)p[i]=f.Add(i+1,Team::BlackOps,0);
        unsigned black=0;for(const auto& entry:f.match.Snapshot().players)if(entry&&entry->team==Team::BlackOps)++black;
        assert(black==4&&f.match.Tick(5000));
        assert(!f.match.RequestTeam(p[0],Team::SeventhWave,7000)); // 4->5 is full.
        assert(f.registry.Remove(p[7]));assert(f.match.Leave(p[7],7000)); // 4 Black / 3 Wave.
        assert(f.match.RequestTeam(p[0],Team::SeventhWave,7000));
        assert(f.match.Resolve(p[0])->team==Team::BlackOps&&f.match.Resolve(p[0])->alive);
        assert(f.match.Death(f.Token(p[0]),{},7000)==rules::DeathStatus::Recorded);
        assert(f.match.Tick(9999)&&f.match.Resolve(p[0])->team==Team::BlackOps);
        // A replacement takes the destination slot before respawn: revalidation refuses the switch.
        auto newcomer=f.Add(20,Team::SeventhWave,9999);assert(f.match.Resolve(newcomer)->team==Team::SeventhWave);
        assert(f.match.Tick(10000)&&f.match.Resolve(p[0])->team==Team::BlackOps&&!f.match.Resolve(p[0])->requested_team);
        assert(f.registry.Remove(newcomer));assert(f.match.Leave(newcomer,11000));
        assert(f.match.RequestTeam(p[0],Team::SeventhWave,12000));
        assert(f.match.Death(f.Token(p[0]),{},12000)==rules::DeathStatus::Recorded);
        assert(f.match.Tick(15000)&&f.match.Resolve(p[0])->team==Team::SeventhWave);
    }
    {
        Fixture f;
        auto a=f.Add(40,Team::BlackOps,0),x=f.Add(2,Team::SeventhWave,0),b=f.Add(10,Team::BlackOps,0),y=f.Add(3,Team::SeventhWave,0);
        assert(f.match.Tick(5000));f.Kill(a,x,7000);assert(f.match.Tick(10000));
        assert(f.registry.Remove(y));assert(f.match.Leave(y,11000)); // Black2 / Wave1, Wave losing.
        assert(f.match.Tick(131000)&&!f.match.Snapshot().balance_candidate); // Strictly more than 120 s.
        assert(f.match.Tick(131001)&&f.match.Snapshot().balance_candidate==a);
        assert(f.match.Resolve(a)->team==Team::BlackOps); // Alive candidate is not moved.
        assert(f.match.Death(f.Token(a),{},132000)==rules::DeathStatus::Recorded);
        assert(f.match.Tick(134999)&&f.match.Resolve(a)->team==Team::BlackOps);
        assert(f.match.Tick(135000)&&f.match.Resolve(a)->team==Team::SeventhWave);
        assert(!f.match.Snapshot().balance_candidate&&f.match.Resolve(b)->team==Team::BlackOps);
    }
    {
        Fixture f;auto a=f.Add(20,Team::BlackOps,0),x=f.Add(2,Team::SeventhWave,0),b=f.Add(10,Team::BlackOps,0),y=f.Add(3,Team::SeventhWave,0);
        assert(f.match.Tick(5000));f.Kill(a,x,7000);assert(f.match.Tick(10000));f.Kill(b,x,12000);assert(f.match.Tick(15000));
        assert(f.registry.Remove(y));assert(f.match.Leave(y,16000));
        assert(f.match.Tick(136001)&&f.match.Snapshot().balance_candidate==b); // Equal kills/deaths: principal 10 before 20, independent of join order.
        auto replacement=f.Add(8,Team::SeventhWave,136001);assert(replacement.slot==y.slot);
        assert(!f.match.Snapshot().balance_candidate);
    }
    {
        Fixture f;auto a=f.Add(1,Team::BlackOps,0),b=f.Add(2,Team::SeventhWave,0);
        assert(f.match.StageRules({2000,50}));assert(f.match.Tick(5000));
        assert(f.match.Death(f.Token(b),f.Token(a),7000)==rules::DeathStatus::NotPlaying); // Deadline wins at exact timestamp.
        assert(f.match.Snapshot().score[0]==0&&f.match.Snapshot().winner==rules::Winner::Draw);
    }
    {
        Fixture f;auto a=f.Add(10,Team::BlackOps,0),x=f.Add(2,Team::SeventhWave,0),b=f.Add(50,Team::BlackOps,0),y=f.Add(3,Team::SeventhWave,0);
        assert(f.match.Tick(5000));
        assert(f.match.Death(f.Token(a),f.Token(b),7000)==rules::DeathStatus::FriendlyFire);
        assert(f.match.Resolve(a)->alive&&f.match.Resolve(a)->deaths==0);
        f.Kill(a,x,7000);assert(f.match.Tick(10000));f.Kill(b,x,12000);assert(f.match.Tick(15000));
        assert(f.match.Death(f.Token(a),{},15000)==rules::DeathStatus::Recorded);assert(f.match.Tick(18000));
        assert(f.match.Resolve(a)->kills==f.match.Resolve(b)->kills&&f.match.Resolve(a)->deaths>f.match.Resolve(b)->deaths);
        assert(f.registry.Remove(y)&&f.match.Leave(y,19000));
        assert(f.match.Tick(139001)&&f.match.Snapshot().balance_candidate==b); // Fewer deaths beats smaller principal.
    }
    {
        Fixture f;auto a=f.Add(1,Team::BlackOps,0),x=f.Add(2,Team::SeventhWave,0),b=f.Add(3,Team::BlackOps,0),y=f.Add(4,Team::SeventhWave,0);
        assert(f.match.Tick(5000));f.Kill(x,a,7000);assert(f.match.Tick(10000));
        assert(!f.match.CanDamage(f.Token(a),f.Token(x),11999)); // Protected source cannot cause damage either.
        assert(f.registry.Remove(y)&&f.match.Leave(y,12000));
        assert(f.match.Tick(132001)&&!f.match.Snapshot().balance_candidate); // Smaller team is winning.
        f.Kill(a,x,132001);assert(f.match.Snapshot().score[0]==f.match.Snapshot().score[1]);
        assert(!f.match.Snapshot().balance_candidate); // Tie never transfers.
        assert(f.match.Tick(135001));f.Kill(b,x,137001);
        assert(f.match.Snapshot().balance_candidate); // Larger team now leads.
        assert(f.match.Tick(140001));f.Kill(x,b,142001);
        assert(!f.match.Snapshot().balance_candidate); // Score tie cancels pending transfer.
    }
    {
        Fixture f;std::array<ParticipantRef,8> p;
        for(uint8_t i=0;i<8;++i)p[i]=f.Add(i+1,{},0);
        assert(f.match.Tick(5000));f.Kill(p[0],p[1],7000);assert(f.match.Tick(10000));
        for(unsigned index:{3u,5u,7u}){assert(f.registry.Remove(p[index]));assert(f.match.Leave(p[index],11000));}
        // A partial replacement that leaves a two-player gap restarts the wait.
        auto replacement=f.Add(20,Team::SeventhWave,130000);assert(f.match.Resolve(replacement)->team==Team::SeventhWave);
        assert(f.match.Tick(131001)&&!f.match.Snapshot().balance_candidate);
        assert(f.match.Tick(250000)&&!f.match.Snapshot().balance_candidate);
        assert(f.match.Tick(250001)&&f.match.Snapshot().balance_candidate==p[0]);
    }
    {
        Fixture f;auto a=f.Add(1,Team::BlackOps,0);
        assert(f.match.Death(f.Token(a),{},0)==rules::DeathStatus::Recorded);
        assert(f.match.Tick(3000)&&f.match.Resolve(a)->alive&&f.match.Resolve(a)->deaths==0);
        assert(f.match.Snapshot().phase==rules::Phase::Waiting&&f.match.Snapshot().score[0]==0);
        assert(f.match.Tick(std::numeric_limits<uint64_t>::max()));
        assert(!f.match.Tick(0)); // Clock never wraps back to a fresh domain.
    }
    std::puts("TDM rules: team admission, clock/score limits, lifecycle, protection, pending rules and deferred balancing passed");
}
