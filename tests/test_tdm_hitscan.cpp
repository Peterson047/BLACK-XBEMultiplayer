#include "tdm_hitscan.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <limits>

namespace hit=game::tdm::hitscan;
namespace combat=net::tdm::combat;
using combat::Impact;
// Simple explicit test skeletons, not evidence about native models. Every bone
// is at this location, giving overlapping capsules with a known positive range.
hit::TargetRig Rig(uint64_t id,float z,float health=100) {
    hit::TargetRig rig;
    rig.life={{id},1};rig.health=health;
    for(auto& bone:rig.bones) { bone[0]=0;bone[1]=0;bone[2]=z; }
    return rig;
}
int main() {
    combat::ShotQuery query{{{1},1},1,11,{0,0,0},{0,0,1},40};
    auto clear=[](const combat::ShotQuery&,float)->std::optional<hit::Obstruction>{return hit::Obstruction{};};
    std::array scene{Rig(1,0),Rig(2,12),Rig(3,5),Rig(4,2,0)};
    unsigned calls=0;
    const auto traced=[&](const combat::ShotQuery& ray,float maximum)->std::optional<hit::Obstruction>{
        ++calls;assert(ray.origin==query.origin && ray.direction==query.direction);
        assert(maximum>4 && maximum<5);return hit::Obstruction{};
    };
    auto contact=hit::Resolve(query,scene,traced);
    assert(contact && contact->impact==Impact::Hit && contact->target==scene[2].life && calls==1);
    std::reverse(scene.begin(),scene.end());
    contact=hit::Resolve(query,scene,traced);
    assert(contact && contact->target==combat::LifeRef({{3},1}) && calls==2);
    // Exact distance ties use identity order, not enumeration/packet order.
    std::array tied{Rig(9,5),Rig(2,5)};
    assert(hit::Resolve(query,tied,clear)->target==tied[1].life);
    std::reverse(tied.begin(),tied.end());
    assert(hit::Resolve(query,tied,clear)->target==tied[0].life);
    const auto wall=[](const combat::ShotQuery&,float)->std::optional<hit::Obstruction>{return hit::Obstruction{true,2};};
    contact=hit::Resolve(query,scene,wall);
    assert(contact && contact->impact==Impact::Blocked && !contact->target && contact->distance==2);
    contact=hit::Resolve(query,scene,[](const combat::ShotQuery&,float distance)->std::optional<hit::Obstruction>{return hit::Obstruction{true,distance};});
    assert(contact && contact->impact==Impact::Blocked); // coincident wall wins
    assert(!hit::Resolve(query,scene,[](const combat::ShotQuery&,float)->std::optional<hit::Obstruction>{return {};}));
    assert(!hit::Resolve(query,scene,[](const combat::ShotQuery&,float)->std::optional<hit::Obstruction>{throw 1;}));
    for(const auto bad:{hit::Obstruction{true,0},hit::Obstruction{true,-1},hit::Obstruction{true,50},
                        hit::Obstruction{false,1},hit::Obstruction{true,std::numeric_limits<float>::quiet_NaN()}})
        assert(!hit::Resolve(query,scene,[&](const combat::ShotQuery&,float)->std::optional<hit::Obstruction>{return bad;}));
    auto invalid=query;invalid.direction={0,0,0};assert(!hit::Resolve(invalid,scene,clear));
    invalid=query;invalid.origin[0]=std::numeric_limits<float>::infinity();assert(!hit::Resolve(invalid,scene,clear));
    invalid=query;invalid.max_distance=-1;assert(!hit::Resolve(invalid,scene,clear));
    auto broken=scene;broken[0].life=broken[1].life;assert(!hit::Resolve(query,broken,clear));
    broken=scene;broken[0].health=std::numeric_limits<float>::quiet_NaN();assert(!hit::Resolve(query,broken,clear));
    broken=scene;broken[2].bones[0][0]=std::numeric_limits<float>::quiet_NaN();
    // The nearest candidate cannot hide a malformed farther live rig.
    broken[2].health=100;assert(!hit::Resolve(query,broken,clear));
    std::array stale_source{Rig(1,0)};stale_source[0].life.generation=2;
    assert(!hit::Resolve(query,stale_source,clear));
    std::array overlapping{Rig(2,0)};assert(!hit::Resolve(query,overlapping,clear));
    std::array dead{Rig(2,2,0)};
    dead[0].bones[0][0]=std::numeric_limits<float>::quiet_NaN();
    calls=0;
    auto miss=hit::Resolve(query,dead,[&](const combat::ShotQuery&,float)->std::optional<hit::Obstruction>{++calls;return {};});
    assert(miss && miss->impact==Impact::Miss && calls==0);
    invalid=query;invalid.direction={0,1,0};
    miss=hit::Resolve(invalid,scene,clear);assert(miss && miss->impact==Impact::Miss);
    std::array<hit::TargetRig,9> excessive{};assert(!hit::Resolve(query,excessive,clear));
    std::puts("TDM hitscan: nearest live body, order independence, obstruction and technical failures passed");
}
