#pragma once
#include <algorithm>
#include <cmath>
#include <optional>
namespace net::tdm::movement {
struct VerticalProfile {float gravity=0,jump_speed=0,terminal_speed=0;};
struct VerticalState {float velocity=0;bool jump_held=false;};
struct VerticalStep {VerticalState state;float displacement=0;bool took_off=false;};
// Pure server-time integration. Native collision owns support, headroom and
// landing; the caller commits this state only with an accepted root position.
inline std::optional<VerticalStep> IntegrateVertical(VerticalState previous,VerticalProfile profile,
                                                   float dt,bool jump,bool supported){
    if(!std::isfinite(dt)||dt<0||dt>.10001f||!std::isfinite(previous.velocity)||
       !std::isfinite(profile.gravity)||profile.gravity<=0||!std::isfinite(profile.jump_speed)||profile.jump_speed<=0||
       !std::isfinite(profile.terminal_speed)||profile.terminal_speed<=0)return {};
    VerticalStep result;result.state=previous;
    result.took_off=jump&&!previous.jump_held&&supported;
    result.state.jump_held=jump;
    if(supported&&!result.took_off){result.state.velocity=0;return result;}
    const float velocity=result.took_off?profile.jump_speed:previous.velocity;
    result.displacement=velocity*dt-.5f*profile.gravity*dt*dt;
    result.state.velocity=std::max(-profile.terminal_speed,velocity-profile.gravity*dt);
    result.displacement=std::max(result.displacement,-profile.terminal_speed*dt);
    return result;
}
}
