#include "net/tdm/vertical_motion.h"
#include <cassert>
#include <iostream>
using namespace net::tdm::movement;
int main(){
    const VerticalProfile profile{9.81f,5,5};
    auto step=IntegrateVertical({},profile,.05f,true,true);assert(step&&step->took_off&&step->displacement>0);
    auto next=IntegrateVertical(step->state,profile,.05f,true,true);assert(next&&!next->took_off&&next->displacement==0);
    // No repeated launch when jump is held across landing.
    auto release=IntegrateVertical(next->state,profile,.05f,false,true);assert(release);
    assert(IntegrateVertical(release->state,profile,.05f,true,true)->took_off);
    float height=0,peak=0;VerticalState state{};
    for(unsigned i=0;i<60;++i){auto value=IntegrateVertical(state,profile,.05f,i==0,i==0);assert(value);
        height+=value->displacement;peak=std::max(peak,height);state=value->state;
        assert(value->displacement>=-.25001f&&state.velocity>=-5);}
    assert(peak>1.1f&&peak<1.4f&&height<0);
    assert(!IntegrateVertical({},profile,.2f,false,false));
    assert(!IntegrateVertical({},profile,-.1f,false,false));
    std::cout<<"TDM vertical motion: server-time jump edge, gravity, landing latch and fall speed passed\n";
}
