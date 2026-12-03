#pragma once
// Local hit pose over gait/bind, optionally calibrated with a neutral native
// soldier torso captured by this process. The remote body keeps its native
// animation; gait uses synchronized pose flags, reload timing may still differ.

#include <cstdint>

#include "mp_puppet_anim.h"
#include "mp_puppet_stance_pure.h"

namespace game::coop::pvp::rig {

struct Input {
    anim::MotionInput gait;
    float pitch = 0.0f;
    bool crouch = false, reload = false;
    uint32_t shots = 0, generation = 0;
};

struct State {
    anim::Locomotion loco;
    stance::State stance;
    uint32_t generation = 0;
};

// Which base the pose was built on.
enum class Base : uint8_t { Clips = 0, Gait = 1, Bind = 2, Native = 3 };
constexpr int kNativeUpperBones[] = {2, 5, 8, 11, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24};

// Actor-local matrices before stance/root scale, stored relative to the pelvis.
// No client-provided skeleton is trusted. A reference must be invalidated on load.
struct NativeUpper {
    bool valid = false;
    pose::Mat4 relative[anim::kBones]{};
    bool Capture(const pose::Mat4 bones[anim::kBones]) {
        valid = false;
        for (int i = 0; i < anim::kBones; ++i)
            for (const auto& row : bones[i].m)
                for (float value : row)
                    if (!std::isfinite(value)) return false;
        for (int bone : kNativeUpperBones) {
            relative[bone] = bones[bone];
            for (int axis = 0; axis < 3; ++axis)
                relative[bone].m[3][axis] -= bones[1].m[3][axis];
        }
        valid = true;
        return true;
    }
    void Apply(pose::Mat4 bones[anim::kBones]) const {
        if (!valid) return;
        for (int bone : kNativeUpperBones) {
            bones[bone] = relative[bone];
            for (int axis = 0; axis < 3; ++axis)
                bones[bone].m[3][axis] += bones[1].m[3][axis];
        }
    }
};

inline const char* BaseName(Base base) {
    return base == Base::Native ? "native_reference" : base == Base::Clips ? "clips" : base == Base::Gait ? "gait" : "bind";
}

// `lib` may be null. A new life (`generation`) starts from a fresh state.
// False only when a bone comes out not finite.
inline bool Build(const anim::Library* lib, const anim::Bind& bind, const int* parents, const Input& motion, State& d,
                  pose::Mat4 out[anim::kBones], const stance::Tuning& tuning = {}, Base* base = nullptr, const NativeUpper* native = nullptr) {
    if (d.generation != motion.generation) {
        d = {};
        d.generation = motion.generation;
    }
    const float dt = std::isfinite(motion.gait.dt) && motion.gait.dt >= 0.0f && motion.gait.dt <= 0.1f ? motion.gait.dt : 0.0f;
    anim::MotionInput gait = motion.gait;
    gait.dt = dt;
    const float hips = bind.place[1].y;

    Base used = Base::Bind;
    if (lib && !lib->clips.empty()) {
        anim::Frame frame = anim::Locomote(*lib, d.loco, gait, hips, nullptr);
        if (const anim::Clip* upper = lib->Find("rifle_hold")) {
            frame = anim::LayerUpper(frame, anim::Sample(*upper, 0.0f), 1.0f);
            used = Base::Clips;
        } else {
            used = Base::Gait;
        }
        anim::BuildPose(bind, parents, lib->rest, frame, out);
    } else {
        for (int i = 0; i < anim::kBones; ++i) out[i] = anim::ToRows(bind.turn[i], bind.place[i]);
    }
    if (native && native->valid) {
        native->Apply(out);
        used = Base::Native;
    }
    if (base) *base = used;

    stance::Input in;
    in.pitch = motion.pitch;
    in.crouch = motion.crouch;
    in.reload = motion.reload;
    in.shots = motion.shots;
    stance::Apply(out, parents, hips, in, dt, tuning, d.stance);

    for (int i = 0; i < anim::kBones; ++i)
        for (const auto& row : out[i].m)
            for (float v : row)
                if (!std::isfinite(v)) return false;
    return true;
}

}  // namespace game::coop::pvp::rig
