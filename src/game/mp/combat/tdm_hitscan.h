#pragma once

#include <cmath>
#include <optional>
#include <span>
#include <utility>

#include "mp_match_pure.h"
#include "net/tdm/shot_pipeline.h"

namespace game::tdm::hitscan {
namespace combat=net::tdm::combat;
struct TargetRig {
    combat::LifeRef life;
    float health=0;
    float bones[25][3]{};
};
struct Obstruction {
    bool hit=false;
    float distance=0;
};

// Trusted authority scene, built from current bindings and native body rigs.
// Resolves body damage only: a ray with no body candidate is Miss; environment
// effects/destructibles on that ray require a separate presentation path.
// The trace callback checks level/solid objects up to the nearest capsule.
// No valid body candidate may be silently discarded on a technical failure.
template<class Trace>
std::optional<combat::Contact> Resolve(const combat::ShotQuery& query,
                                      std::span<const TargetRig> scene,Trace&& trace) {
    if (!query.source.entity.value || !query.source.generation || !query.sequence || !query.weapon ||
        !std::isfinite(query.max_distance) || query.max_distance<=0 ||
        scene.size()>net::tdm::kClientCapacity) return {};
    float norm=0;
    for (size_t i=0;i<3;++i) {
        if (!std::isfinite(query.origin[i]) || !std::isfinite(query.direction[i])) return {};
        norm+=query.direction[i]*query.direction[i];
    }
    if (!std::isfinite(norm) || std::fabs(norm-1)>.001f) return {};
    float nearest=query.max_distance;
    std::optional<combat::LifeRef> target;
    coop::pvp::HitRegion best_region=coop::pvp::HitRegion::None;
    for (size_t i=0;i<scene.size();++i) {
        const auto& candidate=scene[i];
        if (!candidate.life.entity.value || !candidate.life.generation ||
            !std::isfinite(candidate.health) || candidate.health<0) return {};
        for (size_t j=0;j<i;++j) if (scene[j].life.entity==candidate.life.entity) return {};
        if (candidate.life.entity==query.source.entity) {
            if (candidate.life!=query.source) return {};
            continue;
        }
        if (!candidate.health) continue;
        for (const auto& bone:candidate.bones) for (float value:bone)
            if (!std::isfinite(value)) return {};
        float distance=0;
        const auto region=coop::pvp::RayBones(query.origin.data(),query.direction.data(),
                                              candidate.bones,query.max_distance,&distance);
        if (region==coop::pvp::HitRegion::None) continue;
        if (!std::isfinite(distance) || distance<=0 || distance>query.max_distance) return {};
        if (!target || distance<nearest ||
            (distance==nearest && candidate.life.entity.value<target->entity.value)) {
            nearest=distance;
            target=candidate.life;
            best_region=region;
        }
    }
    if (!target) return combat::Contact{};
    std::optional<Obstruction> obstacle;
    try { obstacle=std::forward<Trace>(trace)(query,nearest); }
    catch (...) { return {}; }
    if (!obstacle || !std::isfinite(obstacle->distance)) return {};
    if (!obstacle->hit) {
        if (obstacle->distance!=0) return {};
        return combat::Contact{combat::Impact::Hit,target,nearest,uint8_t(best_region)};
    }
    if (obstacle->distance<=0 || obstacle->distance>nearest) return {};
    return combat::Contact{combat::Impact::Blocked,{},obstacle->distance};
}
}
