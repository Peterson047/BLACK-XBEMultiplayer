#include <initializer_list>
#include "mp_air_momentum.h"
#include <cassert>
#include <cmath>
#include <limits>
using game::coop::jump::AirMomentum;
int main() {
    for (float dt : {1.f/30, 1.f/60, 1.f/144}) {
        AirMomentum state;
        state.Capture(8.5f*dt, 0, dt); // sprint takeoff
        float x,z;
        state.Missing(0,0,dt,x,z);
        assert(std::abs(x/dt-8.5f)<.001f && z==0); // native stops in air
        state.Missing(8.5f*dt,0,dt,x,z);
        assert(std::abs(x)<.00001f); // native already integrates: no doubled speed
        state.Missing(5.f*dt,0,dt,x,z);
        assert(std::abs((x+5.f*dt)/dt-8.5f)<.001f);
        state.Capture(3.f*dt,4.f*dt,dt);
        state.Missing(0,0,dt,x,z);
        assert(std::abs(x/dt-3)<.001f && std::abs(z/dt-4)<.001f);
        state.Reset(); state.Missing(0,0,dt,x,z); assert(x==0 && z==0);
        state.Capture(100,0,dt); state.Missing(0,0,dt,x,z); assert(x==0 && z==0); // teleport
        state.Capture(std::numeric_limits<float>::quiet_NaN(),0,dt);
        state.Missing(0,0,dt,x,z); assert(x==0 && z==0);

        // CS:GO 1:1 horizontal velocity preservation on takeoff and mid-air speed preservation across damped native ticks
        state.Capture(7.0f*dt, 0.0f, dt);
        state.OnTakeoff(7.0f*dt, 0.0f, dt, true);
        const float takeoff_speed = std::hypot(state.x, state.z);
        assert(std::abs(takeoff_speed - 7.0f) < 0.01f);
        // Native damped airborne step (e.g. 2.5 m/s forward) must NOT decay takeoff momentum
        state.BlendAirControl(2.5f*dt, 0.0f, dt, true);
        assert(std::abs(std::hypot(state.x, state.z) - takeoff_speed) < 0.01f);
    }
}
