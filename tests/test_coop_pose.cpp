// Build: c++ -std=c++20 -Isrc tests/test_coop_pose.cpp -o /tmp/test_coop_pose
#include "mp_puppet_pose_pure.h"
#include <cassert>
#include <cmath>
#include <cstdio>

using namespace game::coop::pose;

static bool Near(float a, float b) { return std::fabs(a - b) < 1.0e-4f; }

static Mat4 At(float x, float y, float z) {
    Mat4 m = Identity();
    m.m[3][0] = x; m.m[3][1] = y; m.m[3][2] = z;
    return m;
}

int main() {
    // root(0) -> spine(1) -> arm(2) -> hand(3); leg(4) under the root
    const int parents[5] = {-1, 0, 1, 2, 0};
    Mat4 pose[5] = {At(0, 0, 0), At(0, 1, 0), At(1, 1.5f, 0), At(2, 1.5f, 0), At(0, -1, 0)};
    const float up[3] = {0, 1, 0};

    assert(InSubtree(parents, 5, 3, 1));
    assert(!InSubtree(parents, 5, 4, 1));
    const int loop[2] = {1, 0};
    assert(!InSubtree(loop, 2, 0, 5));

    // A quarter turn of the spine about the up axis: the arm and the hand
    // swing around the spine's place, the spine stays where it is, the leg
    // and the root do not move.
    const int moved = TurnSubtree(pose, parents, 5, 1, up, 1.5707963f);
    assert(moved == 3);
    assert(Near(pose[1].m[3][0], 0) && Near(pose[1].m[3][1], 1) && Near(pose[1].m[3][2], 0));
    // (1,1.5,0) about up through (0,1,0) by +90 degrees (right handed): x -> -z
    assert(Near(pose[2].m[3][0], 0) && Near(pose[2].m[3][1], 1.5f) && Near(pose[2].m[3][2], -1));
    assert(Near(pose[3].m[3][0], 0) && Near(pose[3].m[3][2], -2));
    assert(Near(pose[4].m[3][1], -1) && Near(pose[0].m[3][0], 0));
    // the axes of a moved bone turn too, and stay unit length
    assert(Near(pose[2].m[0][0], 0) && Near(pose[2].m[0][2], -1));

    // A turn and its opposite give back the pose.
    TurnSubtree(pose, parents, 5, 1, up, -1.5707963f);
    assert(Near(pose[3].m[3][0], 2) && Near(pose[3].m[3][2], 0) && Near(pose[2].m[0][0], 1));

    // Out of range does nothing.
    assert(TurnSubtree(pose, parents, 5, 9, up, 1.0f) == 0);
    std::puts("test_coop_pose: ok");
    return 0;
}
