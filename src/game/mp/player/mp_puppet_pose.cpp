// The pose layer of the partner's body (coop_pose.h): step 1, the hook point.

#include "mp_puppet_pose.h"

#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "core/log.h"
#include "mp_puppet_anim.h"
#include "coop_anim_probe.h"
#include "mp_puppet_anim_pure.h"
#include "mp_puppet.h"
#include "mp_match.h"
#include "mp_match_rig.h"
#include "mp_puppet_pose_pure.h"
#include "mp_puppet_stance_pure.h"
#include "mp_puppet_presentation.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"

using namespace kernel;

namespace game {
namespace coop {
namespace pose_layer {
namespace {

constexpr uint32_t kAnimClip = 0x54;       // the clip of the controller
constexpr uint32_t kClipSkeletons = 0x04;  // [clip+4]+0x1C: the skeletons
constexpr uint32_t kClipSkeleton = 0x08;   // short: which one
constexpr uint32_t kClipPose = 0x50;       // the buffer the last evaluation wrote
constexpr uint32_t kClipPoseBase = 0x54;   // the start of the two buffers
constexpr uint32_t kClipBones = 0x5E;      // short: the bones of a buffer
constexpr uint32_t kWorld = 0x002D45D4;    // [world+0x20]: the engine's time
constexpr int kMaxBones = 128;

struct Settings {
    bool dump = false;
    int test_bone = -1;
    float axis[3] = {0.0f, 1.0f, 0.0f};
    float fixed_degrees = NAN;  // NaN: the swing
    bool drive = true;          // the whole body from the clips; BLACK_COOP_ANIM=0 turns it off
    std::string clip;           // BLACK_COOP_ANIM_CLIP: always this clip
    // BLACK_COOP_ANIM_UPPER: what the torso and the arms play over the legs:
    // "native" (default) the pose the engine's tick just made for the soldier,
    // so the weapons of the game sit in its hands as they were made to; a clip
    // name for that clip; "none" for the whole body from the gait.
    std::string upper = "native";
    // BLACK_COOP_ANIM_TEST=speed,degrees[,pitch]: the movement and the aim
    // the clips see, whatever the partner does (a picture of a case: the
    // direction in the frame of the body, 0 forward, 90 its left).
    bool test = false;
    float test_speed = 0.0f, test_angle = 0.0f, test_pitch = 0.0f;
    bool test_crouch = false;  // a fourth value of 1 in BLACK_COOP_ANIM_TEST
    float test_turn = 0.0f;    // a fifth: the whole body turned (degrees), to look at it from the side
    // BLACK_COOP_ANIM_AIM=spine,arms,head: the shares of the pitch on each of
    // the three spine bones, on the arms at the shoulders, on the head
    float aim_spine = 0.12f, aim_arms = 0.64f, aim_head = 0.4f;
};

const Settings& Config() {
    static const Settings settings = [] {
        Settings s;
        const char* dump = std::getenv("BLACK_COOP_POSE_DUMP");
        s.dump = dump && dump[0] == '1';
        const char* drive = std::getenv("BLACK_COOP_ANIM");
        s.drive = !drive || drive[0] != '0';  // on unless BLACK_COOP_ANIM=0
        if (const char* clip = std::getenv("BLACK_COOP_ANIM_CLIP"); clip) s.clip = clip;
        if (const char* upper = std::getenv("BLACK_COOP_ANIM_UPPER"); upper) s.upper = upper;
        if (const char* aim = std::getenv("BLACK_COOP_ANIM_AIM"); aim && *aim)
            std::sscanf(aim, "%f,%f,%f", &s.aim_spine, &s.aim_arms, &s.aim_head);
        if (const char* test = dev::Env("BLACK_COOP_ANIM_TEST"); test && *test) {
            float v[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
            const int n = std::sscanf(test, "%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4]);
            if (n >= 2) {
                s.test = true;
                s.test_speed = v[0];
                s.test_angle = v[1] * 0.0174532925f;
                s.test_pitch = v[2] * 0.0174532925f;
                s.test_crouch = v[3] > 0.5f;
                s.test_turn = v[4];
            }
        }
        if (const char* test = dev::Env("BLACK_COOP_POSE_TEST"); test && *test) {
            char* end = nullptr;
            const long bone = std::strtol(test, &end, 10);
            if (end != test && bone >= 0 && bone < kMaxBones) s.test_bone = static_cast<int>(bone);
            if (end && *end == ':') {
                const char a = end[1];
                if (a == 'x' || a == 'y' || a == 'z') {
                    s.axis[0] = a == 'x' ? 1.0f : 0.0f;
                    s.axis[1] = a == 'y' ? 1.0f : 0.0f;
                    s.axis[2] = a == 'z' ? 1.0f : 0.0f;
                    // a fixed angle in degrees, for a picture: <n>:<axis>:<degrees>
                    if (end[2] == ':') s.fixed_degrees = std::strtof(end + 3, nullptr);
                }
            }
        }
        return s;
    }();
    return settings;
}

// The skeleton of a clip, the way sub_000978E0 finds it.
uint32_t SkeletonOf(uint32_t clip) {
    const uint32_t set = R32(clip + kClipSkeletons);
    const uint32_t table = set ? R32(set + 0x1C) : 0;
    const int16_t index = G<int16_t>(clip + kClipSkeleton);
    if (!table || index == -1) return 0;
    return table + static_cast<uint32_t>(index) * 0x10;
}

// Each controller owns its caches, counters and timelines. Registry links are
// installed only by the engine thread, before its first native evaluation.
struct Driver {
    uint32_t skeleton = 0;
    anim::Bind bind;
    int parents[anim::kBones] = {};
    anim::Locomotion loco;
    float forced_time = 0.0f;
    float upper_time = 0.0f;
    pose::Mat4 native[anim::kBones];  // the last pose the engine's tick made
    uint32_t native_writes = 0, native_at = 0;
    bool has_native = false;
    stance::State stance;  // the crouch, the aim, the recoil and the reload followed (coop_stance_pure.h)
    float torso_yaw = 0.0f;  // the engine's torso's turn about the vertical, followed
    bool has_torso_yaw = false;
    float last_now = -1.0f;
    uint32_t last_generation = 0;
    uint32_t written = 0;
};
struct NativeReference {
    pvp::rig::NativeUpper upper;
    uint32_t skeleton=0,epoch=0;
    float stable=0;
};
struct DeathDriver {
    uint32_t actor=0, generation=0;
    bool active=false, held=false;
    float started=0;
    pose::Mat4 root=pose::Identity();
};

}  // namespace
struct Context::State {
    State* next = nullptr;
    bool registered = false, own_tick = false;
    uint32_t controller = 0;
    std::atomic<uint32_t> own_writes{0}, foreign_writes{0}, foreign_after_layer{0};
    std::atomic<bool> layer_written{false}, restored{false};
    uint32_t dumped_skeleton=0, frames=0, flips=0, last_pose=0, turned=0;
    pose::Mat4 clean[kMaxBones]{};
    uint32_t clean_at=0, clean_count=0, clean_writes=0;
    Driver driver;
    NativeReference native_reference;
    DeathDriver death;
    pvp::rig::State fallback;
    uint32_t fallback_skeleton=0, hand_n=0, reload_n=0;
    float fallback_last=-1;
    int fallback_told=-1;
};
namespace {
Context::State* contexts = nullptr;
void Unregister(Context::State& state) {
    auto** link = &contexts;
    while (*link && *link != &state) link = &(*link)->next;
    if (*link) *link = state.next;
}
Context::State* FindContext(uint32_t clip) {
    if (!clip) return nullptr;
    for (auto* state=contexts; state; state=state->next) {
        // The body's own clip instance only: the upper-layer clips
        // (+0x58 / +0x94) are shared animset resources of every soldier
        // controller, and with N bodies they can never tell one from another.
        // A native tick may replace the clip before evaluating it.
        if (state->controller && R32(state->controller + kAnimClip) == clip) return state;
    }
    return nullptr;
}

void Dump(uint32_t actor, uint32_t clip, uint32_t skeleton) {
    const uint32_t count = R32(skeleton);
    const uint32_t entries = R32(skeleton + 4);
    const uint32_t pose = R32(clip + kClipPose);
    LOGI("coop: pose what=skeleton actor=0x%08X clip=0x%08X name=%s skeleton=0x%08X words=%08X,%08X,%08X,%08X "
         "bones=%u clip_bones=%d pose=0x%08X base=0x%08X",
         actor, clip, game::coop_anim::ClipOf(actor).c_str(), skeleton, R32(skeleton), R32(skeleton + 4),
         R32(skeleton + 8), R32(skeleton + 12), count, G<int16_t>(clip + kClipBones), pose, R32(clip + kClipPoseBase));
    if (!entries || !pose || count > kMaxBones) return;
    // The bind pose: skeleton+8 holds the inverse bind of each bone (0x40
    // a bone, row vectors; measured: a clean A pose, 1.62 tall).
    if (const uint32_t inverse = R32(skeleton + 8); inverse && count == anim::kBones) {
        pose::Mat4 inv[anim::kBones];
        std::memcpy(inv, HostPtr(inverse), sizeof inv);
        const anim::Bind bind = anim::BindFromInverse(inv);
        for (int i = 0; i < anim::kBones; ++i)
            LOGI("coop: pose what=bind_bone i=%d pos=%.3f,%.3f,%.3f", i, bind.place[i].x, bind.place[i].y,
                 bind.place[i].z);
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t b = pose + i * 0x40;
        LOGI("coop: pose what=bone i=%u parent=%d flags=0x%X pos=%.3f,%.3f,%.3f x=%.2f,%.2f,%.2f y=%.2f,%.2f,%.2f",
             i, static_cast<int32_t>(R32(entries + i * 8)), R32(entries + i * 8 + 4), G<float>(b + 0x30),
             G<float>(b + 0x34), G<float>(b + 0x38), G<float>(b + 0x00), G<float>(b + 0x04), G<float>(b + 0x08),
             G<float>(b + 0x10), G<float>(b + 0x14), G<float>(b + 0x18));
    }
}

void Turn(Context::State& c, uint32_t clip, uint32_t skeleton) {
    const Settings& s = Config();
    const uint32_t count = R32(skeleton);
    const uint32_t entries = R32(skeleton + 4);
    const uint32_t at = R32(clip + kClipPose);
    if (!entries || !at || count > kMaxBones || s.test_bone >= static_cast<int>(count)) return;
    int parents[kMaxBones];
    pose::Mat4 bones[kMaxBones];
    for (uint32_t i = 0; i < count; ++i) parents[i] = static_cast<int32_t>(R32(entries + i * 8));
    // Not every tick evaluates the pose (measured: 1051 evaluations in 1200
    // frames). Without one, the buffer still holds what the layer wrote last
    // frame, and turning it again adds up. The layer works from the engine's
    // own pose: a fresh one when the tick wrote it, else the copy kept from
    // the last fresh one.
    auto& clean=c.clean;
    auto& clean_at=c.clean_at;
    auto& clean_count=c.clean_count;
    auto& clean_writes=c.clean_writes;
    const uint32_t writes = c.own_writes.load(std::memory_order_relaxed);
    const bool fresh = writes != clean_writes || at != clean_at || count != clean_count;
    if (fresh) {
        std::memcpy(clean, HostPtr(at), count * sizeof(pose::Mat4));
        clean_at = at;
        clean_count = count;
        clean_writes = writes;
    }
    std::memcpy(bones, clean, count * sizeof(pose::Mat4));
    const uint32_t world = R32(kWorld);
    const float now = world ? G<float>(world + 0x20) : 0.0f;
    const float angle = std::isfinite(s.fixed_degrees) ? s.fixed_degrees * 0.0174532925f
                                                       : 0.785398f * std::sin(now * 3.14159265f);  // a full swing every 2 s
    if (!std::isfinite(angle)) return;
    c.turned = pose::TurnSubtree(bones, parents, static_cast<int>(count), s.test_bone, s.axis, angle);
    std::memcpy(HostPtr(at), bones, count * sizeof(pose::Mat4));
    c.layer_written.store(true, std::memory_order_release);
}

// The whole body from the clips: the retarget of coop_anim_pure.h, written
// over all 25 bones of the buffer the tick just wrote.
//
//  - the legs and the body: the locomotion of coop_anim.h (the stand, the
//    walk and the run in four directions, by the speed and the direction of
//    the movement in the frame of the body); BLACK_COOP_ANIM_CLIP plays one
//    clip instead, at its own pace;
//  - the torso and the arms: the engine's own pose for the soldier
//    (BLACK_COOP_ANIM_UPPER, "native" by default), so the weapons fit;
//  - the crouch: the body down from the hips, the legs by the two bone IK;
//  - the aim: the partner's pitch on the spine, the arms and the head
//    (stance::Aim, coop_stance_pure.h).
// The crouch, the aim, the recoil and the reload and their numbers are in
// coop_stance_pure.h, shared with the PvP's rig (coop_pvp_rig.h).
// The engine's torso's turn followed (the native upper body, below).
constexpr float kTorsoYawRate = 3.0f;   // 1/s

void Drive(Context::State& c, uint32_t actor, uint32_t clip, uint32_t skeleton, const BodyMotion& motion) {
    const anim::Library* lib = anim::Default();
    const uint32_t at = R32(clip + kClipPose);
    if (!lib || !at || R32(skeleton) != anim::kBones) return;
    Driver& d = c.driver;
    if (d.skeleton != skeleton) {
        d=Driver{};
        const uint32_t inverse = R32(skeleton + 8), entries = R32(skeleton + 4);
        if (!inverse || !entries) return;
        pose::Mat4 inv[anim::kBones];
        std::memcpy(inv, HostPtr(inverse), sizeof inv);
        d.bind = anim::BindFromInverse(inv);
        for (int i = 0; i < anim::kBones; ++i) d.parents[i] = static_cast<int32_t>(R32(entries + i * 8));
        d.skeleton = skeleton;
    }
    const uint32_t world = R32(kWorld);
    const float now = world ? G<float>(world + 0x20) : 0.0f;
    float dt = d.last_now < 0.0f ? 0.0f : now - d.last_now;
    d.last_now = now;
    if (!std::isfinite(dt) || dt < 0.0f || dt > 0.1f) dt = 0.0f;
    // Reset locomotion/stance cleanly across respawns or team switches even if DeathPose was skipped.
    if (motion.generation != 0 && d.last_generation != 0 && motion.generation != d.last_generation) {
        d.loco = anim::Locomotion{};
        d.stance = stance::State{};
        d.has_torso_yaw = false;
        d.torso_yaw = 0.0f;
    }
    if (motion.generation != 0) d.last_generation = motion.generation;
    const float hips = d.bind.place[1].y;

    anim::Frame frame;
    anim::LocomotionReport report;
    const Settings& s = Config();
    const anim::Clip* forced = !s.clip.empty() ? lib->Find(s.clip) : nullptr;
    if (forced) {
        d.forced_time += dt;
        frame = anim::Sample(*forced, d.forced_time);
    } else {
        // The movement in the frame of the body: the actor's rows +0x70 (x,
        // its left) and +0x90 (z, its front), in the world.
        anim::MotionInput in;
        in.synchronized = motion.gait_flags;
        in.speed = motion.speed;
        in.dt = dt;
        in.has_dir = motion.has_move;
        if (motion.has_move) {
            const float mx = motion.move[0], mz = motion.move[1];
            in.local_x = mx * G<float>(actor + 0x70) + mz * G<float>(actor + 0x78);
            in.local_z = mx * G<float>(actor + 0x90) + mz * G<float>(actor + 0x98);
        }
        if (s.test) {
            in.speed = s.test_speed;
            in.local_x = std::sin(s.test_angle);
            in.local_z = std::cos(s.test_angle);
            in.has_dir = true;
        }
        frame = anim::Locomote(*lib, d.loco, in, hips, &report);
        if (const anim::Clip* upper = s.upper == "native" ? nullptr : lib->Find(s.upper)) {
            d.upper_time += dt;
            frame = anim::LayerUpper(frame, anim::Sample(*upper, d.upper_time), 1.0f);
        }
    }

    pose::Mat4 out[anim::kBones];
    anim::BuildPose(d.bind, d.parents, lib->rest, frame, out);


    // The torso and the arms from the engine (the soldier's rifle, its shot,
    // its change of weapon): the native bones as the tick wrote them, moved
    // with the clip's hips. Not every tick evaluates the pose; without one the
    // buffer holds what this layer wrote, so the last fresh native pose is kept.
    bool native_applied = false;
    if (!forced && s.upper == "native") {
        static constexpr int kNative[] = {2, 5, 8, 11, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24};
        const uint32_t writes = c.own_writes.load(std::memory_order_relaxed);
        const bool restored = c.restored.exchange(false, std::memory_order_relaxed);
        // Capture once, the first time a fresh native write is observed. The
        // hook sub_00097410 already snapshots the native pose before Drive
        // runs; here we only need the initial snapshot to seed the relative
        // torso/arms merge. No per-frame readback, so no feedback loop.
        if (!restored && !d.has_native && writes > 0) {
            std::memcpy(d.native, HostPtr(at), sizeof d.native);
            // The engine leaves the fourth column of its bones unset (PlaceGun
            // clears it too): a turn about a pivot needs it to be 0, 0, 0, 1.
            for (pose::Mat4& m : d.native) {
                m.m[0][3] = m.m[1][3] = m.m[2][3] = 0.0f;
                m.m[3][3] = 1.0f;
            }
            d.native_writes = writes;
            d.native_at = at;
            d.has_native = true;
        }
        if (d.has_native) {
            // Validate that key native bones are finite before proceeding
            bool native_finite = true;
            for (int b : {0, 1, 11, 19, 20}) {
                for (int i = 0; i < 4 && native_finite; ++i)
                    for (int j = 0; j < 4 && native_finite; ++j)
                        if (!std::isfinite(d.native[b].m[i][j])) native_finite = false;
            }
            if (native_finite) {
                native_applied = true;
                // the engine's pose is under its root (bone 0); ours is not yet
                pose::Mat4 root_inverse = pose::Identity();
                {
                    const pose::Mat4& r = d.native[0];
                    const float s2 = r.m[0][0] * r.m[0][0] + r.m[0][1] * r.m[0][1] + r.m[0][2] * r.m[0][2];
                    const float k = s2 > 1.0e-8f ? 1.0f / s2 : 1.0f;
                    for (int i = 0; i < 3; ++i)
                        for (int j = 0; j < 3; ++j) root_inverse.m[i][j] = r.m[j][i] * k;
                    for (int j = 0; j < 3; ++j)
                        root_inverse.m[3][j] = -(r.m[3][0] * root_inverse.m[0][j] + r.m[3][1] * root_inverse.m[1][j] +
                                                 r.m[3][2] * root_inverse.m[2][j]);
                }
                const pose::Mat4 pelvis = pose::Multiply(d.native[1], root_inverse);
                const float shift[3] = {out[1].m[3][0] - pelvis.m[3][0], out[1].m[3][1] - pelvis.m[3][1],
                                        out[1].m[3][2] - pelvis.m[3][2]};
                for (int b : kNative) {
                    pose::Mat4 m = pose::Multiply(d.native[b], root_inverse);
                    for (int j = 0; j < 3; ++j) m.m[3][j] += shift[j];
                    out[b] = m;
                }
                // The torso's turn about the vertical, followed over about a
                // third of a second: the engine's clips sway it with their stride
                // (the aim's clip on the move swung the shoulders' line 47, 35, 48,
                // 46, 38 degrees, seen as a lateral sway after a shot) while the
                // legs are the gait's. A real change of stance still turns it.
                const float yaw = std::atan2(out[20].m[3][2] - out[19].m[3][2], out[20].m[3][0] - out[19].m[3][0]);
                if (!d.has_torso_yaw || !std::isfinite(d.torso_yaw)) {
                    d.torso_yaw = yaw;
                    d.has_torso_yaw = true;
                }
                d.torso_yaw = anim::FollowAngle(d.torso_yaw, yaw, kTorsoYawRate, dt);
                float turn = d.torso_yaw - yaw;
                while (turn > 3.14159265f) turn -= 6.28318531f;
                while (turn < -3.14159265f) turn += 6.28318531f;
                // Torso sway must be strictly bounded to natural gait ranges
                // (+/- 30 degrees) so an extreme delta can NEVER twist or
                // contort the spine backwards, independent of how many remote
                // bodies are being driven simultaneously.
                turn = std::clamp(turn, -0.523599f, 0.523599f);
                if (std::fabs(turn) > 1.0e-4f) {
                    // a turn by +a about the up takes +x towards -z: the yaw goes down by a
                    const float up[3] = {0.0f, 1.0f, 0.0f};
                    const pose::Mat4 m = pose::TurnAbout(up, -turn, &out[1].m[3][0]);
                    for (int b : kNative) out[b] = pose::Multiply(out[b], m);
                }
            }
        }
    }


    // The crouch, the aim, the recoil and the reload (coop_stance_pure.h).
    {
        stance::Input in;
        in.crouch = s.test ? s.test_crouch : motion.crouch;
        in.pitch = s.test ? s.test_pitch : motion.pitch;
        in.reload = motion.reload;
        in.shots = motion.shots;
        static const bool force_proc_throw = std::getenv("BLACK_COOP_ANIM_PROC_THROW") != nullptr;
        in.throw_grenade = motion.throw_grenade && (!native_applied || force_proc_throw);
        stance::ReloadReport reload;
        stance::Apply(out, d.parents, hips, in, dt, Tuning(), d.stance, &reload);
        static const bool hands = std::getenv("BLACK_COOP_ANIM_LOG_HANDS") != nullptr;
        auto& n = c.reload_n;
        if (hands && reload.active && n++ % 6 == 0) {
            const anim::Vec3 got = anim::PlaceOf(out[24]);
            LOGI("coop: anim what=reload t=%.2f w=%.2f to_mag=%.2f drop=%.2f off_grip=%.3f miss=%.3f l_from_r=%.3f",
                 reload.t, reload.weight, reload.to_mag, reload.drop, anim::Length(got - reload.grip),
                 anim::Length(got - reload.target), anim::Length(got - anim::PlaceOf(out[23])));
        }
    }

    if (s.test && s.test_turn != 0.0f) {
        const float up[3] = {0.0f, 1.0f, 0.0f};
        pose::TurnSubtree(out, d.parents, anim::kBones, 0, up, s.test_turn * 0.0174532925f);
    }

    // The engine's root (bone 0: the clip's scale) carries the whole pose.
    pose::Mat4 root;
    std::memcpy(&root, HostPtr(at), sizeof root);
    for (int b = 0; b < anim::kBones; ++b) {
        const pose::Mat4 m = pose::Multiply(out[b], root);
        bool finite = true;
        for (int i = 0; i < 4 && finite; ++i)
            for (int j = 0; j < 4 && finite; ++j) finite = std::isfinite(m.m[i][j]);
        if (!finite) return;  // nothing written rather than a broken body
        out[b] = m;
    }
    std::memcpy(HostPtr(at), out, sizeof out);
    c.layer_written.store(true, std::memory_order_release);
    static const uint32_t every = std::getenv("BLACK_COOP_ANIM_LOG_EVERY") ? std::atoi(std::getenv("BLACK_COOP_ANIM_LOG_EVERY")) : 120;
    if (++d.written == 1 || d.written % (every ? every : 120) == 0)
        LOGI("coop: anim what=drive frames=%u clip=%s speed=%.2f followed=%.2f angle=%.0f move=%.2f run=%.2f "
             "dirs=%.2f,%.2f,%.2f,%.2f stride=%.2f phase=%.2f pitch=%.1f crouch=%.2f recoil=%.2f shots=%u reload=%.2f/%.2f chest_up=%.2f,%.2f,%.2f chest_yaw=%.0f",
             d.written, forced ? forced->name.c_str() : "loco", motion.speed, d.loco.speed,
             d.loco.angle * 57.2957795f, report.move, report.run, report.dirs[0], report.dirs[1], report.dirs[2],
             report.dirs[3], report.stride, d.loco.phase, d.stance.pitch * 57.2957795f, d.stance.crouch, d.stance.recoil, d.stance.shots, d.stance.reload, d.stance.reload_time, out[11].m[1][0],
             out[11].m[1][1], out[11].m[1][2],
             std::atan2(out[20].m[3][2] - out[19].m[3][2], out[20].m[3][0] - out[19].m[3][0]) * 57.2957795f);
}

void DrivePvp(Context::State& c, uint32_t actor,uint32_t clip,uint32_t skeleton,const BodyMotion& motion) {
    auto& state=c.fallback;
    auto& old_skeleton=c.fallback_skeleton;
    auto& last=c.fallback_last;
    const auto* lib=anim::Default();
    const uint32_t at=R32(clip+kClipPose),inverse=R32(skeleton+8),entries=R32(skeleton+4);
    if(!at||!inverse||!entries||R32(skeleton)!=anim::kBones)return;  // no clips file: the rig's bind base
    const uint32_t world=R32(kWorld);const float now=world?G<float>(world+0x20):0;
    float dt=last>=0?now-last:0;last=now;
    if(old_skeleton!=skeleton||dt<0||dt>.1f){state={};dt=0;old_skeleton=skeleton;}
    pose::Mat4 inv[anim::kBones],out[anim::kBones],root;int parents[anim::kBones];
    std::memcpy(inv,HostPtr(inverse),sizeof inv);std::memcpy(&root,HostPtr(at),sizeof root);
    for(int i=0;i<anim::kBones;++i)parents[i]=int32_t(R32(entries+i*8));
    pvp::rig::Input input;input.gait.synchronized=motion.gait_flags;input.gait.speed=motion.speed;input.gait.dt=dt;input.gait.has_dir=motion.has_move;
    input.gait.local_x=motion.move[0]*G<float>(actor+0x70)+motion.move[1]*G<float>(actor+0x78);
    input.gait.local_z=motion.move[0]*G<float>(actor+0x90)+motion.move[1]*G<float>(actor+0x98);
    input.pitch=motion.pitch;input.crouch=motion.crouch;input.reload=motion.reload;
    input.shots=motion.shots;input.generation=motion.generation;
    pvp::rig::Base base=pvp::rig::Base::Bind;
    if(!pvp::rig::Build(lib,anim::BindFromInverse(inv),parents,input,state,out,Tuning(),&base))return;
    auto& told=c.fallback_told;
    if(told!=int(base)){told=int(base);LOGI("pvp: rig source=remote base=%s",pvp::rig::BaseName(base));}
    for(auto& bone:out){bone=pose::Multiply(bone,root);for(auto& row:bone.m)for(float v:row)if(!std::isfinite(v))return;}
    std::memcpy(HostPtr(at),out,sizeof out);c.layer_written.store(true);
}


bool DeathPose(Context::State& c, uint32_t actor,uint32_t clip,uint32_t skeleton,const BodyMotion& motion) {
    if(!presentation::DeathPoseActive(motion.generation, motion.dead)){
        if(c.death.active){
            c.death.active=false;
            c.death.held=false;
            c.driver.loco=anim::Locomotion{};
            c.driver.stance.reload=c.driver.stance.recoil=0;
            c.driver.has_torso_yaw = false;
            c.driver.torso_yaw = 0.0f;
            c.restored.store(true); // never take the dead pose as a clean native torso
            LOGI("pvp: death_pose phase=reset actor=%08X generation=%u",actor,motion.generation);
        }
        return false;
    }
    const auto* library=anim::Default();
    const auto* death=library?library->Find("death"):nullptr;
    const uint32_t at=R32(clip+kClipPose),inverse=R32(skeleton+8),entries=R32(skeleton+4);
    if(!death||!at||!inverse||!entries||R32(skeleton)!=anim::kBones)return false;
    const uint32_t world=R32(kWorld);
    const float now=world?G<float>(world+0x20):0;
    if(!c.death.active||c.death.actor!=actor||c.death.generation!=motion.generation){
        c.death.actor=actor;c.death.generation=motion.generation;
        c.death.active=true;c.death.held=false;c.death.started=now;
        std::memcpy(&c.death.root,HostPtr(at),sizeof c.death.root);
        LOGI("pvp: death_pose phase=start actor=%08X generation=%u duration=%.3f",actor,motion.generation,death->duration);
    }
    const float elapsed=std::max(0.f,now-c.death.started);
    // Clamp explicitly even if an asset was incorrectly exported as looping.
    const float time=std::min(elapsed,std::max(0.f,death->duration-0.0001f));
    const anim::Frame frame=anim::Sample(*death,time);
    pose::Mat4 inv[anim::kBones],out[anim::kBones];int parents[anim::kBones];
    std::memcpy(inv,HostPtr(inverse),sizeof inv);
    for(int i=0;i<anim::kBones;++i)parents[i]=int32_t(R32(entries+i*8));
    anim::BuildPose(anim::BindFromInverse(inv),parents,library->rest,frame,out);
    for(auto& bone:out){
        bone=pose::Multiply(bone,c.death.root);
        for(auto& row:bone.m)for(float v:row)if(!std::isfinite(v))return false;
    }
    std::memcpy(HostPtr(at),out,sizeof out);
    c.layer_written.store(true);
    if(elapsed>=death->duration&&!c.death.held){
        c.death.held=true;
        LOGI("pvp: death_pose phase=hold actor=%08X generation=%u head_y=%.3f",actor,motion.generation,out[15].m[3][1]);
    }
    return true;
}

}  // namespace

bool Enabled() {
    const Settings& s = Config();
    return s.dump || s.test_bone >= 0 || s.drive;
}

Context::Context() : state(std::make_unique<State>()) {}
Context::~Context() { Unregister(*state); }
void Context::Reset() {
    Unregister(*state);
    state=std::make_unique<State>();
}
void BeginNativeTick(Context& context, uint32_t anim) {
    auto& c=*context.state;
    if (!c.registered) { c.next=contexts; contexts=&c; c.registered=true; }
    c.controller=anim;
    c.own_tick=true;
}
void EndNativeTick(Context& context, uint32_t anim) {
    auto& c=*context.state;
    c.controller=anim;
    c.own_tick=false;
}
Report Inspect(const Context& context) {
    const auto& c=*context.state;
    Report report;
    report.frames=c.frames;
    report.own_writes=c.own_writes.load();
    report.crouch=c.driver.stance.crouch;
    report.pitch=c.driver.stance.pitch;
    report.recoil=c.driver.stance.recoil;
    report.reload=c.driver.stance.reload;
    report.reload_time=c.driver.stance.reload_time;
    report.shots=c.driver.stance.shots;
    report.reloading=c.driver.stance.reloading;
    report.death_active=c.death.active;
    report.death_held=c.death.held;
    report.death_generation=c.death.generation;
    report.registered=c.registered;
    if (c.death.active) {
        const uint32_t world=R32(kWorld);
        if (world) report.death_elapsed=std::max(0.f,G<float>(world+0x20)-c.death.started);
    }
    return report;
}
void PoseRestored(Context& context) { context.state->restored.store(true, std::memory_order_relaxed); }

bool NativeUpperFor(uint32_t skeleton,pvp::rig::NativeUpper* out) {
    const auto& reference=Body::Get().PoseContext().state->native_reference;
    if(!out||!reference.upper.valid||reference.skeleton!=skeleton||reference.epoch!=Body::Get().GetEpoch())return false;
    *out=reference.upper;return true;
}

stance::Tuning Tuning() {
    const Settings& s = Config();
    stance::Tuning t;
    t.aim_spine = s.aim_spine;
    t.aim_arms = s.aim_arms;
    t.aim_head = s.aim_head;
    return t;
}

bool DrivesAim() {
    const Settings& s = Config();
    return anim::Default() && (pvp::Enabled() || (s.drive && s.clip.empty() && s.upper == "native"));
}

void AfterBodyTick(Context& context, uint32_t actor, uint32_t anim, const BodyMotion& motion) {
    auto& c=*context.state;
    if ((!Enabled() && !pvp::Enabled()) || !actor || !anim) return;
    const uint32_t clip = R32(anim + kAnimClip);
    if (!clip) return;
    const uint32_t skeleton = SkeletonOf(clip);
    if (!skeleton) return;
    ++c.frames;
    const uint32_t pose = R32(clip + kClipPose);
    if (c.last_pose && pose != c.last_pose) ++c.flips;
    c.last_pose = pose;

    if (skeleton != c.dumped_skeleton) {
        c.dumped_skeleton = skeleton;
        Dump(actor, clip, skeleton);
    }
    c.layer_written.store(false, std::memory_order_release);
    if (DeathPose(c, actor,clip,skeleton,motion)) {
        // The one-shot death replaces all gait, aim, reload and recoil layers.
    } else if (Config().drive) {
        // Modo drive ligado (TDM): sempre use Drive(), nunca DrivePvp.
        // O DrivePvp é o fallback antigo para PvP sem clips file.
        Drive(c, actor, clip, skeleton, motion);
    } else if (pvp::Enabled() && (!anim::Default())) {
        // PvP sem drive e sem anim default: use o fallback canonical rig.
        DrivePvp(c, actor,clip,skeleton,motion);
    } else if (pvp::Enabled() || Config().drive) {
        Drive(c, actor, clip, skeleton, motion);
    } else if (Config().test_bone >= 0) {
        Turn(c, clip, skeleton);
    }

    if (c.frames == 1 || c.frames % 300 == 0)
        LOGI("coop: pose what=summary frames=%u own_writes=%u foreign_writes=%u foreign_after_layer=%u flips=%u "
             "test_bone=%d turned=%u pose=0x%08X base=0x%08X",
             c.frames, c.own_writes.load(), c.foreign_writes.load(), c.foreign_after_layer.load(), c.flips,
             Config().test_bone, c.turned, pose, R32(clip + kClipPoseBase));
}

}  // namespace pose_layer
}  // namespace coop
}  // namespace game

// The evaluation of a pose: `sub_00097410(clip, locals)`, cdecl, called from
// sub_00091EB0 after it flipped `clip+0x50`. It is the only writer of the
// pose buffers found; the counter says whether anything other than the body's
// own tick evaluates the body's pose, and whether it does so after the layer.
X86_EXTERN_FUNC(__imp__sub_00097410);
X86_FUNC(sub_00097410) {
    using namespace game::coop::pose_layer;
    if (!Enabled()) {
        __imp__sub_00097410(ctx, base);
        return;
    }
    const uint32_t clip = R32(ctx.esp + 4);
    auto* context=FindContext(clip);
    // Who asked for it: the return addresses of the four calls of the clip
    // advance (sub_00092190) found on the stack above this call.
    uint32_t from = 0;
    if (context) {
        static constexpr uint32_t kSites[] = {0x0017E8D1, 0x00180186, 0x0018027B, 0x001BBCF8};
        for (uint32_t i = 0; i < 96 && !from; ++i) {
            const uint32_t v = R32(ctx.esp + i * 4);
            for (uint32_t site : kSites)
                if (v > site && v <= site + 8) from = site;
        }
    }
    __imp__sub_00097410(ctx, base);
    if (!context) return;
    auto& c=*context;
    if (c.own_tick) {
        // Capture the native pose straight from this body's own clip buffer,
        // before Drive can read it back and feed it into the procedural layer.
        // One capture per fresh write; no other body's evaluation can ever
        // feed this one (per-context state).
        const uint32_t at = R32(clip + kClipPose);
        if (at) {
            std::memcpy(c.driver.native, HostPtr(at), sizeof(c.driver.native));
            for (auto& m : c.driver.native) {
                m.m[0][3] = m.m[1][3] = m.m[2][3] = 0.0f;
                m.m[3][3] = 1.0f;
            }
            c.driver.native_at = at;
            c.driver.native_writes = c.own_writes.load(std::memory_order_relaxed) + 1;
            c.driver.has_native = true;
        }
        c.own_writes.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const uint32_t n = c.foreign_writes.fetch_add(1, std::memory_order_relaxed) + 1;
    if (c.layer_written.load(std::memory_order_acquire)) c.foreign_after_layer.fetch_add(1, std::memory_order_relaxed);
    if (n <= 8 || n % 500 == 0)
        LOGI("coop: pose what=foreign_write n=%u clip=0x%08X from=0x%08X", n, clip, from);
}
