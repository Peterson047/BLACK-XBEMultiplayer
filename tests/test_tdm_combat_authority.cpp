#include "net/tdm/combat_authority.h"

#include <cassert>
#include <cstdio>
#include <limits>
#include <type_traits>

using namespace net::tdm::combat;

int main() {
    static_assert(!std::is_copy_constructible_v<Authority>);
    static_assert(!std::is_move_constructible_v<Authority>);
    Authority authority;
    assert(!authority.Spawn(Team::BlackOps,0));
    assert(!authority.Spawn(Team::BlackOps,-1));
    assert(!authority.Spawn(Team::BlackOps,std::numeric_limits<float>::infinity()));
    assert(!authority.Spawn(Team::BlackOps,std::numeric_limits<float>::quiet_NaN()));
    assert(!authority.Spawn(static_cast<Team>(255),100));
    auto a=*authority.Spawn(Team::BlackOps,100);
    auto b=*authority.Spawn(Team::SeventhWave,80);
    auto friendly=*authority.Spawn(Team::BlackOps,100);
    assert(a.entity!=b.entity && a.generation==1);
    assert(!authority.Respawn(a));

    auto hit=[&](LifeRef source,uint64_t seq,LifeRef target,float damage) {
        return authority.ApplyResolvedShot({source,seq,Impact::Hit,target,damage});
    };
    auto unchanged=[&](auto operation, ShotStatus expected) {
        auto sa=authority.Inspect(a.entity), sb=authority.Inspect(b.entity);
        assert(operation()==expected);
        assert(authority.Inspect(a.entity)==sa && authority.Inspect(b.entity)==sb);
    };
    unchanged([&]{return hit({EntityId{999},1},1,b,20);},ShotStatus::InvalidShooter);
    unchanged([&]{return hit({a.entity,2},1,b,20);},ShotStatus::StaleShooter);
    unchanged([&]{return hit(a,0,b,20);},ShotStatus::InvalidSequence);
    for (float damage:{0.f,-1.f,std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()})
        unchanged([&]{return hit(a,1,b,damage);},ShotStatus::InvalidResolution);
    unchanged([&]{return hit(a,1,{EntityId{999},1},20);},ShotStatus::UnknownTarget);
    unchanged([&]{return hit(a,1,{b.entity,2},20);},ShotStatus::StaleTarget);
    unchanged([&]{return hit(a,1,a,20);},ShotStatus::SelfHit);
    unchanged([&]{return authority.ApplyResolvedShot({a,1,Impact::Miss,b,0});},ShotStatus::InvalidResolution);
    unchanged([&]{return authority.ApplyResolvedShot({a,1,static_cast<Impact>(255),b,20});},ShotStatus::InvalidResolution);

    assert(hit(a,1,b,20)==ShotStatus::Hit);
    assert(authority.Inspect(b.entity)->health==60 && authority.Inspect(a.entity)->health==100);
    unchanged([&]{return hit(a,1,b,20);},ShotStatus::InvalidSequence);
    assert(hit(b,1,a,30)==ShotStatus::Hit); // independent sequences and health
    assert(authority.Inspect(a.entity)->health==70);
    assert(authority.ApplyResolvedShot({a,2,Impact::Miss,{},0})==ShotStatus::Miss);
    assert(authority.ApplyResolvedShot({a,3,Impact::Blocked,{},0})==ShotStatus::Blocked);
    unchanged([&]{return hit(a,2,b,20);},ShotStatus::InvalidSequence);
    assert(hit(a,4,friendly,90)==ShotStatus::FriendlyFire);
    assert(authority.Inspect(friendly.entity)->health==100);
    unchanged([&]{return hit(a,4,b,20);},ShotStatus::InvalidSequence);
    assert(hit(a,5,b,100)==ShotStatus::Killed);
    assert(authority.Inspect(b.entity)->health==0);
    unchanged([&]{return hit(b,2,a,10);},ShotStatus::DeadShooter);
    unchanged([&]{return hit(a,6,b,10);},ShotStatus::DeadTarget);

    const auto old_b=b;
    b=*authority.Respawn(b);
    assert(b.entity==old_b.entity && b.generation==old_b.generation+1);
    assert(authority.Inspect(b.entity)->health==80 && authority.Inspect(b.entity)->last_sequence==0);
    unchanged([&]{return hit(old_b,2,a,10);},ShotStatus::StaleShooter);
    unchanged([&]{return hit(a,6,old_b,10);},ShotStatus::StaleTarget);
    assert(!authority.Respawn(old_b) && !authority.Remove(old_b));
    assert(hit(b,1,a,100)==ShotStatus::Killed);
    a=*authority.Respawn(a);
    assert(authority.ApplyResolvedShot({a,std::numeric_limits<uint64_t>::max(),Impact::Miss,{},0})==ShotStatus::Miss);
    unchanged([&]{return hit(a,1,b,1);},ShotStatus::InvalidSequence);
    assert(authority.Remove(friendly));
    auto replacement=*authority.Spawn(Team::BlackOps,100);
    assert(replacement.entity!=friendly.entity && !authority.Inspect(friendly.entity));
    assert(!authority.Remove(friendly));
    for (unsigned i=3;i<net::tdm::kClientCapacity;++i) assert(authority.Spawn(Team::BlackOps,100));
    assert(!authority.Spawn(Team::SeventhWave,100));
    std::puts("TDM combat authority: isolated entities, life generations, sequences, friendly fire and damage passed");
}
