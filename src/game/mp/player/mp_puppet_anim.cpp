// The clips of the pose layer (coop_anim.h).

#include "mp_puppet_anim.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "app/app.h"
#include "core/log.h"

namespace game {
namespace coop {
namespace anim {

const Clip* Library::Find(const std::string& name) const {
    for (const Clip& c : clips)
        if (c.name == name) return &c;
    return nullptr;
}

namespace {

class Reader {
public:
    explicit Reader(const std::vector<uint8_t>& data) : data_(data) {}
    bool Read(void* out, size_t size) {
        if (at_ + size > data_.size()) return failed_ = true, false;
        std::memcpy(out, data_.data() + at_, size);
        at_ += size;
        return true;
    }
    template <typename T>
    T Get() {
        T v{};
        Read(&v, sizeof v);
        return v;
    }
    bool Failed() const { return failed_; }

private:
    const std::vector<uint8_t>& data_;
    size_t at_ = 0;
    bool failed_ = false;
};

}  // namespace

bool Load(const std::string& path, Library* out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    const std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), {});
    Reader r(data);
    char magic[4] = {};
    r.Read(magic, 4);
    const uint32_t bones = r.Get<uint32_t>(), count = r.Get<uint32_t>();
    if (std::memcmp(magic, "BCA1", 4) != 0 || bones != kBones || count > 256) {
        LOGI("coop: anim what=load_failed path=%s why=header", path.c_str());
        return false;
    }
    Library lib;
    uint8_t mapped[kBones], has_dir[kBones];
    r.Read(mapped, kBones);
    r.Read(has_dir, kBones);
    for (int b = 0; b < kBones; ++b) {
        lib.rest.mapped[b] = mapped[b] != 0;
        lib.rest.has_dir[b] = has_dir[b] != 0;
        float d[3];
        r.Read(d, sizeof d);
        lib.rest.dir[b] = {d[0], d[1], d[2]};
    }
    for (uint32_t c = 0; c < count && !r.Failed(); ++c) {
        Clip clip;
        char name[32] = {};
        r.Read(name, 32);
        name[31] = 0;
        clip.name = name;
        clip.duration = r.Get<float>();
        clip.stride_ratio = r.Get<float>();
        clip.loop = r.Get<uint8_t>() != 0;
        uint8_t pad[3];
        r.Read(pad, 3);
        const uint32_t frames = r.Get<uint32_t>();
        if (frames < 2 || frames > 100000 || !(clip.duration > 0.0f)) {
            LOGI("coop: anim what=load_failed path=%s why=clip clip=%s", path.c_str(), name);
            return false;
        }
        clip.frames.resize(frames);
        for (Frame& fr : clip.frames) {
            for (Quat& q : fr.delta) {
                float v[4];
                r.Read(v, sizeof v);
                q = Normalized(Quat{v[0], v[1], v[2], v[3]});
            }
            fr.hip_ratio = r.Get<float>();
            if (!std::isfinite(fr.hip_ratio)) fr.hip_ratio = 1.0f;
        }
        lib.clips.push_back(std::move(clip));
    }
    if (r.Failed()) {
        LOGI("coop: anim what=load_failed path=%s why=short", path.c_str());
        return false;
    }
    *out = std::move(lib);
    return true;
}

Frame Blend(const Frame& a, const Frame& b, float t) {
    Frame out;
    for (int i = 0; i < kBones; ++i) out.delta[i] = Nlerp(a.delta[i], b.delta[i], t);
    out.hip_ratio = a.hip_ratio + (b.hip_ratio - a.hip_ratio) * t;
    return out;
}

Frame Sample(const Clip& clip, float time) {
    const size_t n = clip.frames.size();
    if (n == 0) return {};
    if (n == 1 || !(clip.duration > 0.0f) || !std::isfinite(time)) return clip.frames[0];
    if (clip.loop) {
        time = std::fmod(time, clip.duration);
        if (time < 0.0f) time += clip.duration;
    } else {
        time = std::fmax(0.0f, std::fmin(time, clip.duration));
    }
    const float at = time / clip.duration * static_cast<float>(n - 1);
    const size_t i = std::min(static_cast<size_t>(at), n - 2);
    return Blend(clip.frames[i], clip.frames[i + 1], at - static_cast<float>(i));
}

Frame BlendMany(const Frame* frames, const float* weights, int count) {
    Frame out;
    float total = 0.0f;
    for (int i = 0; i < count; ++i) {
        const float w = weights[i];
        if (!(w > 1.0e-4f)) continue;
        out = total <= 0.0f ? frames[i] : Blend(out, frames[i], w / (total + w));
        total += w;
    }
    return out;
}

namespace {

constexpr const char* kDirNames[4] = {"fwd", "left", "back", "right"};
constexpr float kMoveStart = 0.3f;  // units a second: under it the body stands
constexpr float kMoveFull = 0.9f;   // over it the body moves fully

const Clip* GaitClip(const Library& lib, const char* gait, int dir) {
    if (const Clip* c = lib.Find(std::string(gait) + "_" + kDirNames[dir])) return c;
    if (const Clip* c = lib.Find(std::string(gait) + "_fwd")) return c;
    return lib.Find("walk_fwd");
}

// The speed a clip moves at by itself, units a second.
float NaturalSpeed(const Clip* c, float hips) {
    return c && c->duration > 0.0f ? c->stride_ratio * hips / c->duration : 0.0f;
}

}  // namespace

Frame Locomote(const Library& lib, Locomotion& s, const MotionInput& in, float hips, LocomotionReport* report) {
    const float dt = in.dt;
    // The speed from the network jumps between samples; it is followed over
    // about a sixth of a second, and the direction over about a tenth.
    const float target_speed = std::isfinite(in.speed) && in.speed > 0.0f ? in.speed : 0.0f;
    if (!s.started) {
        s.speed = target_speed;
        s.started = true;
    }
    const bool synchronized = UnpackGait(in.synchronized, s);
    if (!synchronized) s.speed += (target_speed - s.speed) * (1.0f - std::exp(-6.0f * dt));
    if (!synchronized && in.has_dir && target_speed > 0.1f) s.angle = FollowAngle(s.angle, std::atan2(in.local_x, in.local_z), 10.0f, dt);

    const float move = MoveWeight(s.speed, kMoveStart, kMoveFull);
    const float walk_speed = NaturalSpeed(lib.Find("walk_fwd"), hips);
    const float run_speed = NaturalSpeed(lib.Find("run_fwd"), hips);
    const float run = lib.Find("run_fwd") ? RunWeight(s.speed, walk_speed, run_speed) : 0.0f;
    float dirs[4];
    DirectionWeights(s.angle, dirs);

    Frame frames[8];
    float weights[8];
    const Clip* clips[8];
    int n = 0;
    float stride = 0.0f;  // units a cycle, blended
    for (int g = 0; g < 2; ++g) {
        const float gw = g == 0 ? 1.0f - run : run;
        if (gw <= 1.0e-4f) continue;
        for (int d = 0; d < 4; ++d) {
            const float w = gw * dirs[d];
            if (w <= 1.0e-4f) continue;
            const Clip* c = GaitClip(lib, g == 0 ? "walk" : "run", d);
            if (!c) continue;
            clips[n] = c;
            weights[n] = w;
            stride += w * c->stride_ratio * hips;
            ++n;
        }
    }
    s.idle_time += dt;
    const Clip* idle = lib.Find("idle");
    Frame stand = idle ? Sample(*idle, s.idle_time) : Frame{};
    if (report) {
        report->move = move;
        report->run = run;
        report->stride = stride;
        for (int d = 0; d < 4; ++d) report->dirs[d] = dirs[d];
    }
    if (n == 0 || move <= 1.0e-4f) return stand;
    // One phase for all the moving clips: a cycle per stride covered.
    if (!synchronized && stride > 0.05f) s.phase += dt * s.speed / stride;
    s.phase -= std::floor(s.phase);
    for (int i = 0; i < n; ++i) frames[i] = Sample(*clips[i], s.phase * clips[i]->duration);
    const Frame moving = BlendMany(frames, weights, n);
    return idle ? Blend(stand, moving, move) : moving;
}

Frame LayerUpper(const Frame& base, const Frame& upper, float weight) {
    // the spine, the neck and the head, the clavicles and the arms
    static constexpr int kUpper[] = {5, 8, 11, 14, 15, 16, 17, 19, 20, 21, 22, 23, 24};
    Frame out = base;
    if (!(weight > 0.0f)) return out;
    const Quat rebase = base.delta[1] * Conj(upper.delta[1]);
    for (int b : kUpper) {
        const Quat layered = Normalized(rebase * upper.delta[b]);
        out.delta[b] = weight >= 1.0f ? layered : Nlerp(base.delta[b], layered, weight);
    }
    return out;
}

const Library* Default() {
    static Library library;
    static const bool loaded = [] {
        namespace fs = std::filesystem;
        std::string path;
        if (const char* env = std::getenv("BLACK_COOP_ANIM_FILE"); env && *env) {
            path = env;
        } else {
            std::error_code ec;
            fs::path dir = app::ExeDir();
            for (int i = 0; i < 6; ++i) {
                if (fs::is_regular_file(dir / "assets" / "anim" / "body.bca", ec)) {
                    path = (dir / "assets" / "anim" / "body.bca").string();
                    break;
                }
                if (!dir.has_parent_path() || dir.parent_path() == dir) break;
                dir = dir.parent_path();
            }
        }
        if (path.empty() || !Load(path, &library)) {
            LOGI("coop: anim what=no_clips path=%s", path.empty() ? "none" : path.c_str());
            return false;
        }
        int driven = 0;
        for (bool m : library.rest.mapped) driven += m ? 1 : 0;
        std::string names;
        for (const Clip& c : library.clips) names += (names.empty() ? "" : ",") + c.name;
        LOGI("coop: anim what=loaded path=%s clips=%zu driven=%d names=%s", path.c_str(), library.clips.size(), driven,
             names.c_str());
        return true;
    }();
    return loaded ? &library : nullptr;
}

}  // namespace anim
}  // namespace coop
}  // namespace game
