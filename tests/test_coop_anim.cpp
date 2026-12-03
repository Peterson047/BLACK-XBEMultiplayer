// Build: c++ -std=c++20 -Isrc tests/test_coop_anim.cpp -o /tmp/test_coop_anim
#include "mp_puppet_anim_pure.h"
#include <cassert>
#include <cmath>
#include <cstdio>

using namespace game::coop;
using namespace game::coop::anim;

static bool Near(float a, float b, float e = 1.0e-3f) { return std::fabs(a - b) < e; }
static bool Near(Vec3 a, Vec3 b, float e = 1.0e-3f) { return Near(a.x, b.x, e) && Near(a.y, b.y, e) && Near(a.z, b.z, e); }

// The topology of the soldier's skeleton, with made up places: an A pose
// figure standing at the origin, the front +z, the right on -x.
constexpr int kParents[kBones] = {-1, 0, 1, 1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 14, 14, 14, 15, 16, 17, 19, 20, 21, 22};
static const Vec3 kPlaces[kBones] = {
    {0, 0, 0},       {0, 1.0f, 0},    {0, 1.0f, 0},    {-0.1f, 0.9f, 0}, {0.1f, 0.9f, 0},  {0, 1.1f, 0},
    {-0.1f, 0.5f, 0}, {0.1f, 0.5f, 0}, {0, 1.2f, 0},    {-0.1f, 0.1f, 0}, {0.1f, 0.1f, 0},  {0, 1.3f, 0},
    {-0.1f, 0.0f, 0.1f}, {0.1f, 0.0f, 0.1f}, {0, 1.45f, 0}, {0, 1.5f, 0}, {-0.02f, 1.45f, 0}, {0.02f, 1.45f, 0},
    {0, 1.65f, 0},   {-0.15f, 1.45f, 0}, {0.15f, 1.45f, 0}, {-0.33f, 1.2f, 0}, {0.33f, 1.2f, 0},
    {-0.48f, 1.0f, 0}, {0.48f, 1.0f, 0},
};

// An inverse bind with the bones turned by `turn` at rest (the engine's
// bones are not axis aligned; the retarget must not care).
static void MakeInverse(Quat turn, pose::Mat4* inverse) {
    for (int i = 0; i < kBones; ++i) {
        const pose::Mat4 bind = ToRows(turn, kPlaces[i]);
        pose::Mat4 inv = pose::Identity();
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) inv.m[r][c] = bind.m[c][r];
        for (int c = 0; c < 3; ++c)
            inv.m[3][c] = -(bind.m[3][0] * inv.m[0][c] + bind.m[3][1] * inv.m[1][c] + bind.m[3][2] * inv.m[2][c]);
        inverse[i] = inv;
    }
}

int main() {
    const Quat odd = Normalized(Quat{0.2f, -0.5f, 0.1f, 0.8f});
    pose::Mat4 inverse[kBones];
    MakeInverse(odd, inverse);
    const Bind bind = BindFromInverse(inverse);
    for (int i = 0; i < kBones; ++i) assert(Near(bind.place[i], kPlaces[i]));
    assert(Near(Rotate(bind.turn[5], {1, 0, 0}), Rotate(odd, {1, 0, 0})));

    // FromTo and Rotate agree.
    const Quat q = FromTo({1, 0, 0}, {0, 0, 1});
    assert(Near(Rotate(q, {1, 0, 0}), Vec3{0, 0, 1}));
    assert(Near(Rotate(FromTo({0, 1, 0}, {0, -1, 0}), {0, 1, 0}), Vec3{0, -1, 0}));

    // A source whose rest is the soldier's bind and a frame with no turn
    // gives the bind pose back.
    SourceRest rest;
    for (int b = 1; b < kBones; ++b) {
        rest.mapped[b] = true;
        if (kDirChild[b] >= 0) {
            rest.has_dir[b] = true;
            rest.dir[b] = kPlaces[kDirChild[b]] - kPlaces[b];
        }
    }
    Frame still;
    pose::Mat4 out[kBones];
    BuildPose(bind, kParents, rest, still, out);
    for (int b = 0; b < kBones; ++b) assert(Near(PlaceOf(out[b]), kPlaces[b]));
    assert(Near(Rotate(FromRows(out[21]), {1, 0, 0}), Rotate(odd, {1, 0, 0})));

    // A T pose source: its arms are level at rest. With no turn the
    // soldier's arms come up level too, at their own length.
    SourceRest tpose = rest;
    tpose.dir[19] = {-1, 0, 0};
    tpose.dir[21] = {-1, 0, 0};
    tpose.dir[20] = {1, 0, 0};
    tpose.dir[22] = {1, 0, 0};
    BuildPose(bind, kParents, tpose, still, out);
    const float upper = Length(kPlaces[21] - kPlaces[19]);
    const float fore = Length(kPlaces[23] - kPlaces[21]);
    assert(Near(PlaceOf(out[21]), Vec3{kPlaces[19].x - upper, kPlaces[19].y, 0}));
    assert(Near(PlaceOf(out[23]), Vec3{kPlaces[19].x - upper - fore, kPlaces[19].y, 0}));
    assert(Near(PlaceOf(out[24]).y, kPlaces[20].y));

    // The right thigh swung forward by 90 degrees about x: the knee goes to
    // the front at the thigh's length, the foot and the toe follow, the
    // other leg does not move.
    Frame swing;
    swing.delta[3] = FromTo({0, -1, 0}, {0, 0, 1});
    swing.delta[6] = swing.delta[3];
    swing.delta[9] = swing.delta[3];
    swing.delta[12] = swing.delta[3];
    BuildPose(bind, kParents, rest, swing, out);
    const float thigh = Length(kPlaces[6] - kPlaces[3]);
    assert(Near(PlaceOf(out[6]), Vec3{-0.1f, 0.9f, thigh}));
    assert(Near(Length(PlaceOf(out[9]) - PlaceOf(out[6])), Length(kPlaces[9] - kPlaces[6])));
    assert(Near(PlaceOf(out[7]), kPlaces[7]));

    // The hips go down with the clip.
    Frame low;
    low.hip_ratio = 0.9f;
    BuildPose(bind, kParents, rest, low, out);
    assert(Near(PlaceOf(out[1]).y, 0.9f) && Near(PlaceOf(out[14]).y, kPlaces[14].y - 0.1f));

    // Nlerp halfway between no turn and a quarter turn is an eighth.
    const Quat half = Nlerp(Quat{}, FromTo({1, 0, 0}, {0, 1, 0}), 0.5f);
    assert(Near(Rotate(half, {1, 0, 0}), Normalized(Vec3{1, 1, 0})));
    // The weights of the directions: pure, diagonal, behind, and wrapping.
    float w[4];
    DirectionWeights(0.0f, w);
    assert(Near(w[kForward], 1) && Near(w[kLeft], 0));
    DirectionWeights(0.7853982f, w);  // forward left
    assert(Near(w[kForward], 0.5f) && Near(w[kLeft], 0.5f) && Near(w[kBack], 0));
    DirectionWeights(3.14159265f, w);
    assert(Near(w[kBack], 1));
    DirectionWeights(-0.7853982f, w);  // forward right
    assert(Near(w[kRight], 0.5f) && Near(w[kForward], 0.5f));
    float sum = 0;
    DirectionWeights(2.2f, w);
    for (float v : w) sum += v;
    assert(Near(sum, 1));
    assert(Near(RunWeight(1.0f, 1.4f, 4.0f), 0) && Near(RunWeight(2.7f, 1.4f, 4.0f), 0.5f) &&
           Near(RunWeight(9.0f, 1.4f, 4.0f), 1));
    assert(Near(MoveWeight(0.55f, 0.3f, 0.8f), 0.5f));
    // An angle followed the short way across +-pi.
    const float followed = FollowAngle(3.0f, -3.0f, 1000.0f, 1.0f);
    assert(Near(std::fabs(followed), 3.0f, 0.01f) || std::fabs(followed) > 3.0f);
    assert(FollowAngle(3.0f, -3.0f, 1.0f, 0.1f) > 3.0f);
    // The crouch: the body goes down 0.25, the leg IK puts the foot back
    // where it was, the bones keep their lengths, the knee goes forward and
    // the foot keeps its turn.
    {
        BuildPose(bind, kParents, rest, still, out);
        const Vec3 foot = PlaceOf(out[9]);
        const Quat foot_turn = FromRows(out[9]);
        const float thigh_len = Length(PlaceOf(out[6]) - PlaceOf(out[3]));
        const float shin_len = Length(PlaceOf(out[9]) - PlaceOf(out[6]));
        // a knee a little forward, as the clips have it
        TurnSubtreeBy(out, kParents, kBones, 6, FromTo({0, -1, 0}, Normalized(Vec3{0, -1, -0.05f})));
        TurnSubtreeBy(out, kParents, kBones, 3, FromTo({0, -1, 0}, Normalized(Vec3{0, -1, 0.05f})));
        ShiftSubtree(out, kParents, kBones, 1, {0, -0.25f, 0});
        assert(Near(PlaceOf(out[14]).y, kPlaces[14].y - 0.25f));
        TwoBoneIK(out, kParents, kBones, 3, 6, 9, foot);
        assert(Near(PlaceOf(out[9]), foot, 2.0e-3f));
        assert(Near(Length(PlaceOf(out[6]) - PlaceOf(out[3])), thigh_len, 2.0e-3f));
        assert(Near(Length(PlaceOf(out[9]) - PlaceOf(out[6])), shin_len, 2.0e-3f));
        assert(PlaceOf(out[6]).z > 0.1f);  // the knee went forward
        const Quat after = FromRows(out[9]);
        assert(Near(Rotate(after, {1, 0, 0}), Rotate(foot_turn, {1, 0, 0}), 2.0e-3f));
        // out of reach: as far as the leg goes, towards the target
        TwoBoneIK(out, kParents, kBones, 3, 6, 9, PlaceOf(out[3]) + Vec3{0, -5, 0});
        assert(Near(Length(PlaceOf(out[9]) - PlaceOf(out[3])), thigh_len + shin_len, 5.0e-3f));
    }
    std::puts("test_coop_anim: ok");
    return 0;
}
