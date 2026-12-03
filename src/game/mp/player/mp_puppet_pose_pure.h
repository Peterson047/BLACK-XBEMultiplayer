#pragma once
// The math of the pose layer, with no engine memory in it, so it can be
// tested on its own (tests/test_coop_pose.cpp).
//
// The engine's pose (`sub_00097410`) is one 4x4 matrix per bone in the frame
// of the actor, already multiplied by its parents: row vectors (a point is
// x * M), the rows 0..2 the axes and the row 3 the place. Turning one bone
// therefore means turning it and every bone under it about the bone's place.

#include <cmath>

namespace game {
namespace coop {
namespace pose {

struct Mat4 {
    float m[4][4];
};

inline Mat4 Identity() {
    Mat4 r{};
    for (int i = 0; i < 4; ++i) r.m[i][i] = 1.0f;
    return r;
}

inline Mat4 Multiply(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 4; ++k) {
            float v = 0.0f;
            for (int j = 0; j < 4; ++j) v += a.m[i][j] * b.m[j][k];
            r.m[i][k] = v;
        }
    return r;
}

// A turn of `angle` radians about the axis through `pivot`, both in the frame
// of the actor, as a row vector matrix.
inline Mat4 TurnAbout(const float axis[3], float angle, const float pivot[3]) {
    float x = axis[0], y = axis[1], z = axis[2];
    const float n = std::sqrt(x * x + y * y + z * z);
    if (!(n > 1.0e-6f)) return Identity();
    x /= n; y /= n; z /= n;
    const float c = std::cos(angle), s = std::sin(angle), t = 1.0f - c;
    // the column vector rotation, transposed for row vectors
    const float r[3][3] = {
        {t * x * x + c,     t * x * y + s * z, t * x * z - s * y},
        {t * x * y - s * z, t * y * y + c,     t * y * z + s * x},
        {t * x * z + s * y, t * y * z - s * x, t * z * z + c},
    };
    Mat4 out = Identity();
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) out.m[i][j] = r[i][j];
    // p' = (p - pivot) * R + pivot
    for (int j = 0; j < 3; ++j) {
        float v = pivot[j];
        for (int i = 0; i < 3; ++i) v -= pivot[i] * r[i][j];
        out.m[3][j] = v;
    }
    return out;
}

// Whether `bone` is `root` or under it. The parents are the skeleton's;
// a parent out of range or a loop ends the walk.
inline bool InSubtree(const int* parents, int count, int bone, int root) {
    for (int steps = 0; bone >= 0 && bone < count && steps <= count; ++steps) {
        if (bone == root) return true;
        const int parent = parents[bone];
        if (parent == bone) return false;
        bone = parent;
    }
    return false;
}

// Turns `root` and every bone under it by `angle` about `axis` (the frame of
// the actor), through the place of `root`. Returns how many bones moved.
inline int TurnSubtree(Mat4* pose, const int* parents, int count, int root, const float axis[3], float angle) {
    if (!pose || !parents || root < 0 || root >= count) return 0;
    const float pivot[3] = {pose[root].m[3][0], pose[root].m[3][1], pose[root].m[3][2]};
    const Mat4 turn = TurnAbout(axis, angle, pivot);
    int moved = 0;
    for (int j = 0; j < count; ++j) {
        if (!InSubtree(parents, count, j, root)) continue;
        pose[j] = Multiply(pose[j], turn);
        ++moved;
    }
    return moved;
}

}  // namespace pose
}  // namespace coop
}  // namespace game
