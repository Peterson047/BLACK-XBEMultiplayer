#pragma once
// The clips of the pose layer: the file tools/anim/gltf_to_bca.py writes
// (BCA1), loaded once and sampled into frames for the retarget
// (coop_anim_pure.h). No engine memory in here.

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "mp_puppet_anim_pure.h"

namespace game {
namespace coop {
namespace anim {

struct Clip {
    std::string name;
    float duration = 0.0f;
    float stride_ratio = 0.0f;  // the hips' travel over the clip, over their height at rest
    bool loop = true;
    std::vector<Frame> frames;  // evenly spaced over the duration, the last at the end
};

struct Library {
    SourceRest rest;
    std::vector<Clip> clips;
    const Clip* Find(const std::string& name) const;
};

// Reads a BCA1 file. False (and a line in the log) when it is not one.
bool Load(const std::string& path, Library* out);

// The frame at `time` seconds into the clip (wrapped when it loops, held at
// the ends when it does not), blended between the two nearest frames.
Frame Sample(const Clip& clip, float time);

// The blend of two frames: `t` of the way from a to b.
Frame Blend(const Frame& a, const Frame& b, float t);

// The blend of several frames with weights (the zero ones skipped).
Frame BlendMany(const Frame* frames, const float* weights, int count);

// The locomotion (step 3): the stand, and the walk and the run in four
// directions, blended by the speed and the direction of the movement in the
// frame of the body. All the moving clips share one phase, which advances by
// the distance covered over the blended stride, so the feet keep up with the
// body whatever the mix. A clip that is missing falls back to the forward
// one of its gait, then to the walk forward.
struct Locomotion {
    float phase = 0.0f;      // 0..1 of the moving cycle
    float idle_time = 0.0f;  // seconds into the idle
    float speed = 0.0f;      // followed
    float angle = 0.0f;      // followed, radians, 0 forward, +pi/2 left
    bool started = false;
};
// Bits 0..4 remain gameplay flags. No pose matrices are sent or trusted.
// 10-bit phase, 8-bit speed (0..10 m/s), 8-bit heading, valid bit.
constexpr uint32_t kGaitValid = 1u << 31;
inline uint32_t PackGait(const Locomotion& state) {
    if (!state.started || !std::isfinite(state.phase) || !std::isfinite(state.speed) || !std::isfinite(state.angle)) return 0;
    constexpr float pi = 3.14159265358979323846f;
    const float phase = state.phase - std::floor(state.phase);
    const float angle = state.angle / (2 * pi) - std::floor(state.angle / (2 * pi));
    const uint32_t p = uint32_t(phase * 1024) & 1023;
    const uint32_t v = uint32_t(std::clamp(state.speed, 0.0f, 10.0f) * 25.5f + .5f);
    const uint32_t a = uint32_t(angle * 256) & 255;
    return kGaitValid | (p << 5) | (v << 15) | (a << 23);
}
inline bool UnpackGait(uint32_t flags, Locomotion& state) {
    if (!(flags & kGaitValid)) return false;
    state.phase = float((flags >> 5) & 1023) / 1024;
    state.speed = float((flags >> 15) & 255) / 25.5f;
    state.angle = float((flags >> 23) & 255) * (6.283185307179586f / 256);
    state.started = true;
    return true;
}
struct MotionInput {
    float speed = 0.0f;    // units a second
    float local_x = 0.0f;  // the direction of the movement in the frame of the body (+x its left)
    float local_z = 1.0f;  //   (+z its front)
    bool has_dir = false;
    float dt = 0.0f;
    uint32_t synchronized = 0;  // optional PvP gait packed in pose flags
};
struct LocomotionReport {
    float move = 0.0f, run = 0.0f, stride = 0.0f;
    float dirs[4] = {};
};
// `hips`: the height of the soldier's hips at rest, which scales the strides.
Frame Locomote(const Library& lib, Locomotion& state, const MotionInput& in, float hips, LocomotionReport* report);

// The upper body of `upper` over the legs of `base` (the CS scheme: the
// legs walk, the torso holds the weapon). The masked bones take `upper`'s
// turns re-based on `base`'s hips, so the torso follows the gait's sway and
// turn; `weight` fades the layer in.
Frame LayerUpper(const Frame& base, const Frame& upper, float weight);

// The library the game uses: BLACK_COOP_ANIM_FILE, or assets/anim/body.bca
// beside the executable or in a folder above it. Loaded on the first call;
// null when there is no file.
const Library* Default();

}  // namespace anim
}  // namespace coop
}  // namespace game
