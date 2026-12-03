#pragma once
// The retarget of the pose layer: a clip made for another skeleton, turned
// into the 25 bones of the soldier's skeleton. No engine memory in here
// (tests/test_coop_anim.cpp).
//
// The soldier's skeleton (measured, coop_pose.h, BLACK_COOP_POSE_DUMP):
// the bind pose is an A pose, the front +z, the up +y, the right hand on -x
// (the gun hand, 23), 1.62 tall. The engine keeps the inverse of the bind of
// each bone at `skeleton+8` (0x40 a bone, row vectors); the pose it draws is
// the bone's own matrix in the frame of the actor, not multiplied by that.
//
// The retarget works in the frame of the actor with rotations in the column
// convention (quaternions): a clip gives, for each bone of the soldier it
// drives, the turn of its source bone away from the source's rest pose, in
// the world (`delta`). The soldier's bone is its bind turned by `align` (the
// shortest turn from the soldier's bind direction to the source's rest
// direction, so a T pose source drives an A pose skeleton) and then by
// `delta`. The places are the soldier's own: each bone hangs from its parent
// at its bind offset, so the proportions never change.

#include <cmath>
#include <cstdint>

#include "mp_puppet_pose_pure.h"

namespace game {
namespace coop {
namespace anim {

constexpr int kBones = 25;

// The bone each one points at, for the direction of the bone: -1 for the
// ones with no child to point at (the ends) or a child in the same place.
// Shared with tools/anim/gltf_to_bca.py (kDirChild).
constexpr int kDirChild[kBones] = {
    -1,  // 0 root
    5,   // 1 pelvis
    5,   // 2 spine base
    6,   // 3 thigh (right, -x)
    7,   // 4 thigh (left, +x)
    8,   // 5 spine 1
    9,   // 6 calf R
    10,  // 7 calf L
    11,  // 8 spine 2
    12,  // 9 foot R
    13,  // 10 foot L
    14,  // 11 chest
    -1,  // 12 toe R
    -1,  // 13 toe L
    15,  // 14 neck
    18,  // 15 head
    19,  // 16 clavicle R
    20,  // 17 clavicle L
    -1,  // 18 head end
    21,  // 19 upper arm R
    22,  // 20 upper arm L
    23,  // 21 forearm R
    24,  // 22 forearm L
    -1,  // 23 hand R (the gun)
    -1,  // 24 hand L
};

struct Vec3 {
    float x = 0, y = 0, z = 0;
};
inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float Length(Vec3 a) { return std::sqrt(Dot(a, a)); }
inline Vec3 Normalized(Vec3 a) {
    const float n = Length(a);
    return n > 1.0e-8f ? a * (1.0f / n) : Vec3{};
}

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
};
inline Quat operator*(Quat a, Quat b) {  // a after b
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline Quat Conj(Quat q) { return {-q.x, -q.y, -q.z, q.w}; }
inline Quat Normalized(Quat q) {
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(n > 1.0e-8f)) return {};
    return {q.x / n, q.y / n, q.z / n, q.w / n};
}
inline Vec3 Rotate(Quat q, Vec3 v) {
    const Vec3 u{q.x, q.y, q.z};
    const Vec3 t = Cross(u, v) * 2.0f;
    return v + t * q.w + Cross(u, t);
}
// The shortest turn that takes the direction a to the direction b.
inline Quat FromTo(Vec3 a, Vec3 b) {
    a = Normalized(a);
    b = Normalized(b);
    const float d = Dot(a, b);
    if (d > 0.999999f) return {};
    if (d < -0.999999f) {  // opposite: any axis across a
        Vec3 axis = Cross(Vec3{1, 0, 0}, a);
        if (Length(axis) < 1.0e-4f) axis = Cross(Vec3{0, 1, 0}, a);
        axis = Normalized(axis);
        return {axis.x, axis.y, axis.z, 0.0f};
    }
    const Vec3 c = Cross(a, b);
    return Normalized(Quat{c.x, c.y, c.z, 1.0f + d});
}
// The blend of two turns (the short way), normalised.
inline Quat Nlerp(Quat a, Quat b, float t) {
    if (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0.0f) b = {-b.x, -b.y, -b.z, -b.w};
    return Normalized({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t});
}

// A row vector matrix (the rows 0..2 the axes) to the turn in the column
// convention, and back.
inline Quat FromRows(const pose::Mat4& m) {
    // column convention R[i][j] = m[j][i]
    const float r00 = m.m[0][0], r11 = m.m[1][1], r22 = m.m[2][2];
    const float r01 = m.m[1][0], r10 = m.m[0][1], r02 = m.m[2][0], r20 = m.m[0][2], r12 = m.m[2][1], r21 = m.m[1][2];
    Quat q;
    const float trace = r00 + r11 + r22;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q = {(r21 - r12) / s, (r02 - r20) / s, (r10 - r01) / s, 0.25f * s};
    } else if (r00 > r11 && r00 > r22) {
        const float s = std::sqrt(1.0f + r00 - r11 - r22) * 2.0f;
        q = {0.25f * s, (r01 + r10) / s, (r02 + r20) / s, (r21 - r12) / s};
    } else if (r11 > r22) {
        const float s = std::sqrt(1.0f + r11 - r00 - r22) * 2.0f;
        q = {(r01 + r10) / s, 0.25f * s, (r12 + r21) / s, (r02 - r20) / s};
    } else {
        const float s = std::sqrt(1.0f + r22 - r00 - r11) * 2.0f;
        q = {(r02 + r20) / s, (r12 + r21) / s, 0.25f * s, (r10 - r01) / s};
    }
    return Normalized(q);
}
inline pose::Mat4 ToRows(Quat q, Vec3 place) {
    pose::Mat4 m = pose::Identity();
    const Vec3 axes[3] = {Rotate(q, {1, 0, 0}), Rotate(q, {0, 1, 0}), Rotate(q, {0, 0, 1})};
    for (int i = 0; i < 3; ++i) {
        m.m[i][0] = axes[i].x;
        m.m[i][1] = axes[i].y;
        m.m[i][2] = axes[i].z;
    }
    m.m[3][0] = place.x;
    m.m[3][1] = place.y;
    m.m[3][2] = place.z;
    return m;
}

// The bind pose of the soldier's skeleton, out of the inverse binds the
// engine keeps (rigid: the inverse is the transpose and the turned place).
struct Bind {
    Quat turn[kBones];
    Vec3 place[kBones];
};
inline Bind BindFromInverse(const pose::Mat4* inverse) {
    Bind b;
    for (int i = 0; i < kBones; ++i) {
        const pose::Mat4& m = inverse[i];
        pose::Mat4 bind = pose::Identity();
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) bind.m[r][c] = m.m[c][r];
        Vec3 p{};
        for (int c = 0; c < 3; ++c) {
            const float v = -(m.m[3][0] * bind.m[0][c] + m.m[3][1] * bind.m[1][c] + m.m[3][2] * bind.m[2][c]);
            (c == 0 ? p.x : c == 1 ? p.y : p.z) = v;
        }
        b.turn[i] = FromRows(bind);
        b.place[i] = p;
    }
    return b;
}

// What a source skeleton gives, once (its rest pose) and per frame.
struct SourceRest {
    bool mapped[kBones] = {};
    bool has_dir[kBones] = {};
    Vec3 dir[kBones];  // the direction of the source bone at rest, the frame of the actor
};
struct Frame {
    Quat delta[kBones];      // the source bone's turn away from its rest, in the world
    float hip_ratio = 1.0f;  // the height of the hips over their height at rest
};

// The soldier's pose for a frame of a source clip: one row vector matrix per
// bone, the frame of the actor. `parents` are the engine's (a parent always
// comes before its child, measured). The root (0) stays the identity.
inline void BuildPose(const Bind& bind, const int* parents, const SourceRest& rest, const Frame& frame,
                      pose::Mat4* out) {
    Quat world[kBones];
    Vec3 place[kBones];
    world[0] = bind.turn[0];
    place[0] = bind.place[0];
    for (int b = 1; b < kBones; ++b) {
        const int p = parents[b] >= 0 && parents[b] < b ? parents[b] : 0;
        // the parent's turn away from its own bind, applied to the bind offset
        const Quat carried = world[p] * Conj(bind.turn[p]);
        if (rest.mapped[b]) {
            Quat align{};
            const int child = kDirChild[b];
            if (rest.has_dir[b] && child >= 0) {
                const Vec3 bind_dir = bind.place[child] - bind.place[b];
                if (Length(bind_dir) > 1.0e-4f) align = FromTo(bind_dir, rest.dir[b]);
            }
            world[b] = Normalized(frame.delta[b] * align * bind.turn[b]);
        } else {
            world[b] = Normalized(carried * bind.turn[b]);
        }
        if (b == 1) {
            // the hips: their own height, scaled by the clip, in place
            place[b] = {bind.place[b].x, bind.place[b].y * frame.hip_ratio, bind.place[b].z};
        } else {
            place[b] = place[p] + Rotate(carried, bind.place[b] - bind.place[p]);
        }
    }
    for (int b = 0; b < kBones; ++b) out[b] = ToRows(world[b], place[b]);
}

// The place of a bone of a pose (row vectors, the row 3).
inline Vec3 PlaceOf(const pose::Mat4& m) { return {m.m[3][0], m.m[3][1], m.m[3][2]}; }

// Turns `root` and every bone under it by the turn q (column convention,
// the frame of the actor) about the place of `root`.
inline void TurnSubtreeBy(pose::Mat4* pose, const int* parents, int count, int root, Quat q) {
    q = Normalized(q);
    if (q.w < 0.0f) q = {-q.x, -q.y, -q.z, -q.w};
    const float s = std::sqrt(std::fmax(0.0f, 1.0f - q.w * q.w));
    if (s < 1.0e-6f) return;
    const float axis[3] = {q.x / s, q.y / s, q.z / s};
    pose::TurnSubtree(pose, parents, count, root, axis, 2.0f * std::acos(std::fmin(1.0f, q.w)));
}

// Moves `root` and every bone under it by d.
inline void ShiftSubtree(pose::Mat4* pose, const int* parents, int count, int root, Vec3 d) {
    for (int j = 0; j < count; ++j) {
        if (!pose::InSubtree(parents, count, j, root)) continue;
        pose[j].m[3][0] += d.x;
        pose[j].m[3][1] += d.y;
        pose[j].m[3][2] += d.z;
    }
}

// The two bone IK: turns `upper` and `lower` (a thigh and its shin, an upper
// arm and its forearm) so that `end` reaches `target`, the bones keeping their
// lengths and the joint bending on the side it already bends to. The end
// keeps the turn it had (a foot stays flat). A target out of reach is
// reached as far as the limb goes.
inline void TwoBoneIK(pose::Mat4* pose, const int* parents, int count, int upper, int lower, int end, Vec3 target) {
    const Quat end_turn = FromRows(pose[end]);
    const Vec3 a_at = PlaceOf(pose[upper]), b_at = PlaceOf(pose[lower]), c_at = PlaceOf(pose[end]);
    const float a = Length(b_at - a_at), b = Length(c_at - b_at);
    if (a < 1.0e-4f || b < 1.0e-4f) return;
    Vec3 to = target - a_at;
    float d = Length(to);
    if (d < 1.0e-5f) return;
    const Vec3 u = to * (1.0f / d);
    d = std::fmax(std::fabs(a - b) + 1.0e-3f, std::fmin(d, a + b - 1.0e-3f));
    // the side of the bend: where the joint is now, across the line to the target
    Vec3 pole = (b_at - a_at) - u * Dot(b_at - a_at, u);
    if (Length(pole) < 1.0e-4f) pole = Vec3{0, 0, 1} - u * u.z;  // straight: bend to the front
    const Vec3 v = Normalized(pole);
    const float cos_a = std::fmax(-1.0f, std::fmin(1.0f, (a * a + d * d - b * b) / (2.0f * a * d)));
    const float sin_a = std::sqrt(1.0f - cos_a * cos_a);
    const Vec3 knee = a_at + (u * cos_a + v * sin_a) * a;
    TurnSubtreeBy(pose, parents, count, upper, FromTo(b_at - a_at, knee - a_at));
    const Vec3 c_now = PlaceOf(pose[end]), b_now = PlaceOf(pose[lower]);
    const Vec3 reach = a_at + u * d;
    TurnSubtreeBy(pose, parents, count, lower, FromTo(c_now - b_now, reach - b_now));
    TurnSubtreeBy(pose, parents, count, end, end_turn * Conj(FromRows(pose[end])));
}

// The locomotion's blend by direction: four directions, `angle` the
// direction of the movement in the frame of the body (radians, 0 forward,
// +pi/2 to the body's left, +x), the weight of each of forward, left, back
// and right. A diagonal is half of each of its two neighbours.
enum Direction { kForward = 0, kLeft = 1, kBack = 2, kRight = 3 };
inline void DirectionWeights(float angle, float out[4]) {
    constexpr float kQuarter = 1.57079633f;
    if (!std::isfinite(angle)) angle = 0.0f;
    float a = std::fmod(angle, 4.0f * kQuarter);
    if (a < 0.0f) a += 4.0f * kQuarter;
    const float sector = a / kQuarter;
    int i = static_cast<int>(sector);
    if (i > 3) i = 3;
    const float t = sector - static_cast<float>(i);
    for (int k = 0; k < 4; ++k) out[k] = 0.0f;
    out[i] = 1.0f - t;
    out[(i + 1) % 4] += t;
}

// How much of the run, 0 (the walk) .. 1 (the run), for a speed between the
// walk's own speed and the run's.
inline float RunWeight(float speed, float walk_speed, float run_speed) {
    if (!(run_speed > walk_speed)) return 0.0f;
    const float t = (speed - walk_speed) / (run_speed - walk_speed);
    return t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
}

// How much of the movement over the stand, 0 .. 1, for a speed.
inline float MoveWeight(float speed, float start, float full) {
    if (!(full > start)) return speed > start ? 1.0f : 0.0f;
    const float t = (speed - start) / (full - start);
    return t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
}

// An angle followed at `rate` (1/s) the short way round.
inline float FollowAngle(float current, float target, float rate, float dt) {
    constexpr float kPi = 3.14159265f;
    float d = target - current;
    while (d > kPi) d -= 2.0f * kPi;
    while (d < -kPi) d += 2.0f * kPi;
    const float k = 1.0f - std::exp(-rate * dt);
    return current + d * k;
}

}  // namespace anim
}  // namespace coop
}  // namespace game
