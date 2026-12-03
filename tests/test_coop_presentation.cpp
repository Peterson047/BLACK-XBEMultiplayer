// Build: c++ -std=c++20 -Isrc tests/test_coop_presentation.cpp -o /tmp/test_coop_presentation
#include "mp_puppet_presentation.h"
#include <cassert>
#include <cmath>
#include <cstdio>

using namespace game::coop::presentation;

int main() {
    assert(!DeathPoseActive(0,true)); // Not spawned yet, HP defaults to zero.
    assert(DeathPoseActive(1,true));  // Confirmed elimination of a real life.
    assert(!DeathPoseActive(2,false)); // Respawn clears the corpse pose.
    assert(FirePoseActive(true,true,0)); // between native burst bullets / while reloading
    assert(!FirePoseActive(false,true,0)); // coop keeps its existing shot semantics
    assert(FirePoseActive(false,false,.12f));
    assert(!FirePoseActive(true,false,0));
    float hold=CombatAimHold(0,.016f,true,true,true,false,false);
    for(int i=0;i<600;++i)hold=CombatAimHold(hold,.016f,true,false,true,false,false);
    assert(hold>0); // keep shoulders raised across long moving gaps
    for(int i=0;i<120;++i)hold=CombatAimHold(hold,.016f,true,false,false,false,false);
    assert(hold>0); // In PvP TDM, never lower weapon after stopping without firing
    assert(CombatAimHold(0,.016f,true,false,true,false,false)==1.0f); // In PvP TDM, always combat aim
    assert(CombatAimHold(0,.016f,true,false,false,false,false)==1.0f); // In PvP TDM, standing maintains aim
    assert(CombatAimHold(1,.016f,true,true,true,true,true)==0.0f); // death clears immediately
    assert(CombatAimHold(.5f,.016f,true,false,false,true,false)==1.0f); // reload gap
    assert(CombatAimHold(.5f,.6f,false,false,true,true,false)==0.0f); // coop does not latch
    assert(CombatAimHold(0,.016f,false,false,false,false,false)==0.0f); // coop lowers when idle
    Pose start;
    start.position[0] = 100.0f;
    start.yaw = 3.12f;
    Smoother smooth;
    assert(smooth.Update(start, 1.0f / 60.0f).position[0] == 100.0f);
    Pose next = start;
    next.position[0] = 101.0f;
    next.yaw = -3.12f;
    next.speed = 6.0f;
    auto moving = smooth.Update(next, 1.0f / 60.0f);
    assert(moving.position[0] > 100.0f && moving.position[0] < 101.0f);
    assert(std::abs(WrappedAngle(moving.yaw - start.yaw)) < 0.03f);
    assert(moving.speed > 0.0f && moving.speed < 6.0f);
    // The exponential filter gives equivalent results at different frame
    // rates for a stationary target; a low FPS must not add extra latency.
    Smoother low, high;
    low.Update(start, 0.0f);
    high.Update(start, 0.0f);
    for (int i = 0; i < 30; ++i) low.Update(next, 1.0f / 30.0f);
    for (int i = 0; i < 120; ++i) high.Update(next, 1.0f / 120.0f);
    assert(std::abs(low.Update(next, 0.0f).position[0] - high.Update(next, 0.0f).position[0]) < 0.0001f);
    next.speed = 0.0f;
    for (int i = 0; i < 90; ++i) smooth.Update(next, 1.0f / 60.0f);
    assert(smooth.Update(next, 0.0f).speed == 0.0f);
    next.position[0] = 120.0f;
    next.speed = 8.0f;
    const auto teleport = smooth.Update(next, 1.0f / 60.0f);
    assert(teleport.position[0] == 120.0f && teleport.speed == 0.0f);
    smooth.Reset();
    assert(!smooth.Initialized());
    assert(smooth.Update(start, 1.0f / 60.0f).position[0] == 100.0f);
    std::puts("coop presentation: passed");
}
