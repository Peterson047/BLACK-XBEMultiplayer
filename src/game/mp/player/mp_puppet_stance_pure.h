#pragma once
// The stance of the partner's body over a base pose: the crouch, the aim, the
// shot's recoil and the reload. One source for the co-op's body (the pose
// layer, coop_pose.cpp) and for the PvP's canonical rig (coop_pvp_rig.h), so
// the body drawn and the bones hit move by the same numbers. No engine memory
// in here (tests/test_coop_anim.cpp, tests/test_coop_pvp_rig.cpp).
//
// Everything is in the frame of the actor (front +z, up +y, the body's left
// +x) on the soldier's 25 bones; `parents` are the skeleton's. The order is
// the one the layer always had: crouch, aim, recoil, reload.

#include <cmath>
#include <cstdint>

#include "mp_puppet_anim_pure.h"
#include "mp_puppet_pose_pure.h"

namespace game {
namespace coop {
namespace stance {

// The aim, as the CS models do it: the spine bends a little (three bones,
// `spine` each, about 25 degrees at the limit), the arms turn at the
// shoulders by `arms`, about the line through both shoulders so the rifle
// turns with both hands on it, and the head turns by `head` more. Measured in
// pictures from the side at -68 degrees: the whole pitch on the spine laid
// the engine's torso (already leaning, turned 40 degrees) flat; turning the
// neck with the clavicles stretched the top of the chest. The shares are the
// layer's (BLACK_COOP_ANIM_AIM), handed in by the caller.
struct Tuning {
    float aim_spine = 0.12f;
    float aim_arms = 0.64f;
    float aim_head = 0.4f;
};
constexpr int kAimSpine[3] = {5, 8, 11};
constexpr float kAimLimit = 1.2f;  // radians, about 70 degrees
constexpr float kAimRate = 20.0f;  // 1/s, the pitch followed

// The crouch: the whole body goes down from the hips and leans a little, and
// the legs bend by the two bone IK so the feet stay where the gait put them.
constexpr float kCrouchDrop = 0.32f;  // how far the hips go down, over their height at rest
constexpr float kCrouchLean = 0.26f;  // radians, about 15 degrees forward
constexpr float kCrouchRate = 8.0f;   // 1/s, the crouch followed
// A player whose eye is less than this over the feet crouches
// (multiplayer.cpp sends the flag by it; the PvP's local rig reads it too).
constexpr float kCrouchEyeHeight = 1.35f;

// The recoil of a shot: each shot kicks, the kick decays (about half in 70
// ms) and a burst piles up to kRecoilMax. One unit of kick bends the torso
// back from the middle of the spine and lets it come back, lifts the muzzle
// a little and pushes the arms back - all about the torso's own axes (the
// line through its shoulders and the front across it). The engine's torso
// stands turned about 40 degrees to the body's front for the rifle, and a
// kick about the body's own side axis rolled it sideways (seen in play: a
// lateral sway after each shot).
constexpr float kRecoilDecay = 10.0f;   // 1/s
constexpr float kRecoilMax = 1.6f;
constexpr float kRecoilBack = 0.105f;   // radians a unit, about 6 degrees, the torso back
constexpr float kRecoilClimb = 0.035f;  // radians a unit, about 2 degrees, the muzzle up
constexpr float kRecoilPush = 0.015f;   // metres a unit, the arms back

// The reload, the same for every weapon for now (to be made a table per
// weapon): the rifle rolls and dips a little in the right hand, and the left
// hand, by the two bone IK (20, 22, 24), leaves the foregrip, goes to the
// magazine, pulls it down, goes to the belt for a new one, puts it in and
// goes back to the foregrip. The path is in kReloadKeys, over kReloadSeconds;
// the flag holds the hand at the magazine while the reload lasts longer, and
// its end brings the hand back (the weight, kReloadRate).
constexpr float kReloadSeconds = 2.0f;
constexpr float kReloadRate = 8.0f;   // 1/s, the weight in and out
constexpr float kReloadRoll = 0.35f;  // radians, about 20 degrees, the rifle rolled
constexpr float kReloadDip = 0.17f;   // radians, about 10 degrees, the muzzle down
// The keys of the left hand's path: the time (0..1 of the path) and the
// target, as a blend from the foregrip (0) to the magazine (1) plus a drop
// (metres, down the body) and a pull (metres, back towards the chest).
struct ReloadKey {
    float t, to_mag, drop, pull;
};
constexpr ReloadKey kReloadKeys[] = {
    {0.00f, 0.0f, 0.00f, 0.00f},  // on the foregrip
    {0.15f, 1.0f, 0.00f, 0.00f},  // on the magazine
    {0.28f, 1.0f, 0.16f, 0.00f},  // the magazine pulled down
    {0.45f, 0.6f, 0.32f, 0.12f},  // at the belt: away with it, a new one
    {0.62f, 1.0f, 0.14f, 0.00f},  // the new one under the well
    {0.74f, 1.0f, 0.00f, 0.00f},  // in
    {0.90f, 0.3f, 0.00f, 0.00f},  // a slap on the way back
    {1.00f, 0.0f, 0.00f, 0.00f},  // on the foregrip
};
constexpr float kReloadHoldAt = 0.74f;  // where the path waits while the reload lasts

// What the stance is told each frame.
struct Input {
    float pitch = 0.0f;   // radians, up positive
    bool crouch = false;
    bool reload = false;
    uint32_t shots = 0;   // the shots shown so far: each new one kicks
    bool throw_grenade = false;
};

// What it follows between frames. A new life starts from a fresh one.
struct State {
    float crouch = 0.0f;       // followed, 0 standing .. 1 crouched
    float pitch = 0.0f;        // followed
    float recoil = 0.0f;       // the shots' kick, decaying
    uint32_t shots = 0;        // the last count of shots seen
    bool has_shots = false;
    float reload = 0.0f;       // the reload's weight, followed (0 none .. 1 full)
    float reload_time = 0.0f;  // seconds into the reload's path
    bool reloading = false;
    float throw_weight = 0.0f;
    float throw_time = 1.0f;   // starts completed so fresh bodies never tick a phantom throw
    bool throwing = false;
};

// Where the reload's left hand went, for a log (BLACK_COOP_ANIM_LOG_HANDS).
struct ReloadReport {
    bool active = false;
    float t = 0.0f, weight = 0.0f, to_mag = 0.0f, drop = 0.0f;
    anim::Vec3 grip, target;
};

namespace detail {
inline bool InArms(const int* parents, int j) {
    return pose::InSubtree(parents, anim::kBones, j, 19) || pose::InSubtree(parents, anim::kBones, j, 20);
}
inline void ShoulderPivot(const pose::Mat4* out, float pivot[3]) {
    for (int k = 0; k < 3; ++k) pivot[k] = (out[19].m[3][k] + out[20].m[3][k]) * 0.5f;
}
// The torso's axes: the line through the shoulders (19 -> 20, the body's
// left), level, and the front across it (axis x up). False when the
// shoulders stand on top of each other.
inline bool TorsoAxes(const pose::Mat4* out, float axis[3], float front[3]) {
    axis[0] = out[20].m[3][0] - out[19].m[3][0];
    axis[1] = 0.0f;
    axis[2] = out[20].m[3][2] - out[19].m[3][2];
    const float n = std::sqrt(axis[0] * axis[0] + axis[2] * axis[2]);
    if (!(n > 1.0e-4f)) return false;
    axis[0] /= n;
    axis[2] /= n;
    front[0] = -axis[2];
    front[1] = 0.0f;
    front[2] = axis[0];
    return true;
}
}  // namespace detail

// The crouch, by `amount` (0..1), on a pose whose hips rest `hips` high.
inline void Crouch(pose::Mat4* out, const int* parents, float hips, float amount) {
    if (!(amount > 1.0e-3f)) return;
    const anim::Vec3 feet[2] = {anim::PlaceOf(out[9]), anim::PlaceOf(out[10])};
    anim::ShiftSubtree(out, parents, anim::kBones, 1, {0.0f, -kCrouchDrop * hips * amount, 0.0f});
    anim::TwoBoneIK(out, parents, anim::kBones, 3, 6, 9, feet[0]);
    anim::TwoBoneIK(out, parents, anim::kBones, 4, 7, 10, feet[1]);
    const float side[3] = {1.0f, 0.0f, 0.0f};  // +: the top of the spine to the front
    pose::TurnSubtree(out, parents, anim::kBones, 5, side, kCrouchLean * amount);
}

// The aim, by `pitch` (radians, up positive, already limited).
inline void Aim(pose::Mat4* out, const int* parents, float pitch, const Tuning& tuning) {
    const float side[3] = {1.0f, 0.0f, 0.0f};  // the body's left: a turn about it by -pitch looks up
    for (int b : kAimSpine) pose::TurnSubtree(out, parents, anim::kBones, b, side, -pitch * tuning.aim_spine);
    float pivot[3];
    detail::ShoulderPivot(out, pivot);
    const pose::Mat4 turn = pose::TurnAbout(side, -pitch * tuning.aim_arms, pivot);
    for (int j = 0; j < anim::kBones; ++j)
        if (detail::InArms(parents, j)) out[j] = pose::Multiply(out[j], turn);
    pose::TurnSubtree(out, parents, anim::kBones, 15, side, -pitch * tuning.aim_head);
}

// The recoil, by `kick` units.
inline void Recoil(pose::Mat4* out, const int* parents, float kick) {
    if (!(kick > 1.0e-3f)) return;
    float axis[3], front[3];
    if (!detail::TorsoAxes(out, axis, front)) return;
    // a negative turn about the left takes the top back and the front up
    pose::TurnSubtree(out, parents, anim::kBones, 8, axis, -kRecoilBack * kick);
    float pivot[3];
    detail::ShoulderPivot(out, pivot);
    const pose::Mat4 climb = pose::TurnAbout(axis, -kRecoilClimb * kick, pivot);
    for (int j = 0; j < anim::kBones; ++j)
        if (detail::InArms(parents, j)) {
            out[j] = pose::Multiply(out[j], climb);
            for (int k = 0; k < 3; ++k) out[j].m[3][k] -= front[k] * kRecoilPush * kick;
        }
}

// The reload's left hand at `t` (0..1 of the path) with the weight `weight`.
inline void Reload(pose::Mat4* out, const int* parents, float t, float weight, ReloadReport* report = nullptr) {
    if (!(weight > 1.0e-3f)) return;
    // the key the path is at, blended with the next
    ReloadKey k = kReloadKeys[0];
    for (size_t i = 0; i + 1 < sizeof(kReloadKeys) / sizeof(kReloadKeys[0]); ++i) {
        const ReloadKey& a = kReloadKeys[i];
        const ReloadKey& b = kReloadKeys[i + 1];
        if (t > b.t) continue;
        float u = b.t > a.t ? (t - a.t) / (b.t - a.t) : 1.0f;
        u = u * u * (3.0f - 2.0f * u);  // ease in and out
        k = {t, a.to_mag + (b.to_mag - a.to_mag) * u, a.drop + (b.drop - a.drop) * u, a.pull + (b.pull - a.pull) * u};
        break;
    }
    float axis[3], front[3];
    if (!detail::TorsoAxes(out, axis, front)) return;
    // where the left hand holds the rifle, before the rifle moves (relative to
    // the right hand, so it moves with the rifle)
    const anim::Vec3 grip_rel = anim::PlaceOf(out[24]) - anim::PlaceOf(out[23]);
    // the rifle rolls and dips in the right hand: both arms about the
    // shoulders, so the right hand carries it
    float pivot[3];
    detail::ShoulderPivot(out, pivot);
    const pose::Mat4 roll =
        pose::Multiply(pose::TurnAbout(front, kReloadRoll * weight, pivot), pose::TurnAbout(axis, kReloadDip * weight, pivot));
    for (int j = 0; j < anim::kBones; ++j)
        if (detail::InArms(parents, j)) out[j] = pose::Multiply(out[j], roll);
    // the foregrip and the magazine, carried by the right hand: the magazine
    // is a third of the way from the right hand to the foregrip, 6 cm under
    // the line between them
    const anim::Vec3 right = anim::PlaceOf(out[23]);
    const anim::Vec3 grip = right + grip_rel;
    const anim::Vec3 well = right + (grip - right) * 0.33f + anim::Vec3{0.0f, -0.06f, 0.0f};
    const anim::Vec3 back{-front[0], 0.0f, -front[2]};
    anim::Vec3 target = grip + (well - grip) * k.to_mag + anim::Vec3{0.0f, -k.drop, 0.0f} + back * k.pull;
    // the weight takes it from where the left hand is
    const anim::Vec3 now = anim::PlaceOf(out[24]);
    target = now + (target - now) * weight;
    anim::TwoBoneIK(out, parents, anim::kBones, 20, 22, 24, target);
    if (report) *report = {true, t, weight, k.to_mag, k.drop, grip, target};
}

// Grenade throw gesture: the left arm reaches to the tactical vest, winds up,
// and swings forward into a powerful throw arc over ~0.85s, then returns to the foregrip.
struct ThrowKey {
    float t;
    float reach_fwd;
    float reach_up;
    float reach_out;
};

constexpr ThrowKey kThrowKeys[] = {
    {0.00f,  0.00f,  0.00f,  0.00f},  // resting on foregrip
    {0.18f, -0.12f, -0.15f, -0.05f},  // grab grenade at vest
    {0.38f, -0.30f,  0.28f,  0.22f},  // cocked arm behind shoulder (windup)
    {0.55f,  0.48f,  0.18f,  0.08f},  // release forward thrust
    {0.75f,  0.25f, -0.10f,  0.02f},  // follow-through
    {1.00f,  0.00f,  0.00f,  0.00f},  // back to foregrip
};

inline void Throw(pose::Mat4* out, const int* parents, float t, float weight) {
    if (!(weight > 1.0e-3f)) return;
    ThrowKey k = kThrowKeys[0];
    for (size_t i = 0; i + 1 < sizeof(kThrowKeys) / sizeof(kThrowKeys[0]); ++i) {
        const ThrowKey& a = kThrowKeys[i];
        const ThrowKey& b = kThrowKeys[i + 1];
        if (t > b.t) continue;
        float u = b.t > a.t ? (t - a.t) / (b.t - a.t) : 1.0f;
        u = u * u * (3.0f - 2.0f * u);
        k = {t, a.reach_fwd + (b.reach_fwd - a.reach_fwd) * u,
                a.reach_up + (b.reach_up - a.reach_up) * u,
                a.reach_out + (b.reach_out - a.reach_out) * u};
        break;
    }
    float axis[3], front[3];
    if (!detail::TorsoAxes(out, axis, front)) return;
    const anim::Vec3 fwd_dir{front[0], front[1], front[2]};
    const anim::Vec3 side_dir{axis[0], axis[1], axis[2]};
    const anim::Vec3 up_dir = anim::Cross(side_dir, fwd_dir);

    const anim::Vec3 left_hand_rest = anim::PlaceOf(out[24]);
    anim::Vec3 target = left_hand_rest + fwd_dir * k.reach_fwd + up_dir * k.reach_up + side_dir * k.reach_out;
    target = left_hand_rest + (target - left_hand_rest) * weight;

    // Bone 20 = Left Clavicle, 22 = Left Forearm, 24 = Left Hand
    anim::TwoBoneIK(out, parents, anim::kBones, 20, 22, 24, target);
}

// The four, followed over `dt` seconds: the crouch over about an eighth of a
// second, the aim over a twentieth, the recoil kicked by each new shot and
// decaying, the reload's weight following the flag while its path advances
// (and waits at the magazine while the flag lasts).
inline void Apply(pose::Mat4* out, const int* parents, float hips, const Input& in, float dt, const Tuning& tuning,
                  State& s, ReloadReport* report = nullptr) {
    if (!std::isfinite(dt) || dt < 0.0f) dt = 0.0f;
    s.crouch += ((in.crouch ? 1.0f : 0.0f) - s.crouch) * (1.0f - std::exp(-kCrouchRate * dt));
    Crouch(out, parents, hips, s.crouch);

    const float pitch = std::isfinite(in.pitch) ? std::fmax(-kAimLimit, std::fmin(kAimLimit, in.pitch)) : 0.0f;
    s.pitch += (pitch - s.pitch) * (1.0f - std::exp(-kAimRate * dt));
    Aim(out, parents, s.pitch, tuning);

    if (!s.has_shots) {
        s.shots = in.shots;
        s.has_shots = true;
    }
    if (in.shots != s.shots) {
        const uint32_t fresh = in.shots - s.shots;
        s.recoil = std::fmin(kRecoilMax, s.recoil + static_cast<float>(fresh < 4 ? fresh : 4));
        s.shots = in.shots;
    }
    s.recoil *= std::exp(-kRecoilDecay * dt);
    Recoil(out, parents, s.recoil);

    // Only start a fresh reload from t=0 once the previous reload has blended out,
    // so brief packet jitter dropping in.reload for 1-3 frames never restarts the animation.
    if (in.reload && !s.reloading && s.reload < 0.25f) s.reload_time = 0.0f;
    s.reloading = in.reload;
    s.reload += ((in.reload ? 1.0f : 0.0f) - s.reload) * (1.0f - std::exp(-kReloadRate * dt));
    if (in.reload) {
        s.reload_time += dt;
    } else if (s.reload > 1.0e-3f) {
        // Advance through the return-to-foregrip segment while blending out.
        s.reload_time = std::fmin(s.reload_time + dt, kReloadSeconds);
    }
    if (s.reload > 1.0e-3f) {
        float t = s.reload_time / kReloadSeconds;
        if (in.reload) t = std::fmin(t, kReloadHoldAt);  // the magazine in, until the flag ends
        Reload(out, parents, std::fmin(t, 1.0f), s.reload, report);
    }

    constexpr float kThrowSeconds = 0.85f;
    constexpr float kThrowRate = 12.0f;
    if (in.throw_grenade && !s.throwing && s.throw_time >= kThrowSeconds) s.throw_time = 0.0f;
    s.throwing = in.throw_grenade;
    s.throw_weight += ((in.throw_grenade ? 1.0f : 0.0f) - s.throw_weight) * (1.0f - std::exp(-kThrowRate * dt));
    if (in.throw_grenade || s.throw_time < kThrowSeconds) s.throw_time = std::fmin(s.throw_time + dt, kThrowSeconds);
    if (s.throw_weight > 1.0e-3f && s.throw_time < kThrowSeconds) {
        float t = s.throw_time / kThrowSeconds;
        float w = (t < 0.8f) ? s.throw_weight : s.throw_weight * (1.0f - (t - 0.8f) / 0.2f);
        Throw(out, parents, t, w);
    }
}

}  // namespace stance
}  // namespace coop
}  // namespace game
