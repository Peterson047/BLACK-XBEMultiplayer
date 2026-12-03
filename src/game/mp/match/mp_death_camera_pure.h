#pragma once
#include <algorithm>
#include <array>
#include <cmath>

namespace game::coop::pvp {
constexpr float kDeathCameraFallSeconds = 0.85f;
// Camera-to-world matrix, frozen at elimination. Fall then hold; never move
// the native protagonist or let a held mouse/trigger steer the dead view.
inline std::array<float,16> DeathCameraPose(const std::array<float,16>& start,
                                           float floor_eye,float seconds) {
    const float t=std::clamp(seconds/kDeathCameraFallSeconds,0.f,1.f);
    const float blend=t*t*(3.f-2.f*t);
    const float roll=1.1f*blend,pitch=0.18f*blend;
    const float cr=std::cos(roll),sr=std::sin(roll),cp=std::cos(pitch),sp=std::sin(pitch);
    auto out=start;
    for(int i=0;i<3;++i){
        const float right=start[i],up=start[4+i]*cp+start[8+i]*sp;
        out[i]=right*cr+up*sr;
        out[4+i]=up*cr-right*sr;
        out[8+i]=start[8+i]*cp-start[4+i]*sp;
    }
    out[13]=start[13]+(std::min(floor_eye,start[13])-start[13])*blend;
    return out;
}
}
