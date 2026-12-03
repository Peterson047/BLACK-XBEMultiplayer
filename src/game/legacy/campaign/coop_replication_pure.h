#pragma once
// The pure part of the world replication v2 (docs/COOP-REPLICACAO-V2.md).
//
// The decisions of the replication - who gets which NetId, which record goes
// in this snapshot, where an actor is drawn at the time the guest shows, when
// a death the guest never saw is made good - do not touch the engine. They
// live here so the standalone test (tests/test_coop_replication.cpp) reaches
// them without the game. This header must not include xdk/hle.h.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "net/coop_replication_wire.h"

namespace game {
namespace coop {
namespace repl {

namespace wire = net::coop::repl;

// ---------------------------------------------------------------------------
// NetId: the index in the low 10 bits (1..1023, 0 is none), the generation in
// the high 6. A retired index waits kQuarantineMs before it is given again,
// with the next generation, so a late record of the old entity is never read
// as one of the new.
constexpr uint16_t kNetIdIndexBits = 10;
constexpr uint16_t kNetIdMaxIndex = (1u << kNetIdIndexBits) - 1;  // 1023
constexpr uint32_t kQuarantineMs = 5000;

inline uint16_t NetIdIndex(uint16_t netid) { return uint16_t(netid & kNetIdMaxIndex); }
inline uint8_t NetIdGeneration(uint16_t netid) { return uint8_t(netid >> kNetIdIndexBits); }
inline uint16_t MakeNetId(uint16_t index, uint8_t generation) {
    return uint16_t((index & kNetIdMaxIndex) | (uint16_t(generation & 0x3F) << kNetIdIndexBits));
}

class NetIdAllocator {
public:
    NetIdAllocator() { Reset(); }

    void Reset() {
        free_.clear();
        quarantine_.clear();
        for (uint16_t i = 1; i <= kNetIdMaxIndex; ++i) free_.push_back(i);
        generation_.fill(0);
        used_.fill(false);
    }

    // 0 when every index is taken or in quarantine.
    uint16_t Allocate(uint32_t now_ms) {
        Release(now_ms);
        if (free_.empty()) return 0;
        const uint16_t index = free_.front();
        free_.pop_front();
        used_[index] = true;
        return MakeNetId(index, generation_[index]);
    }

    // The entity left: its index waits in quarantine, the next generation
    // goes with it. A NetId that is not the live one of its index is ignored.
    bool Retire(uint16_t netid, uint32_t now_ms) {
        if (!InUse(netid)) return false;
        const uint16_t index = NetIdIndex(netid);
        used_[index] = false;
        generation_[index] = uint8_t((generation_[index] + 1) & 0x3F);
        quarantine_.push_back({index, now_ms + kQuarantineMs});
        return true;
    }

    bool InUse(uint16_t netid) const {
        const uint16_t index = NetIdIndex(netid);
        return index != 0 && used_[index] && generation_[index] == NetIdGeneration(netid);
    }
    size_t Quarantined() const { return quarantine_.size(); }
    size_t Free() const { return free_.size(); }

private:
    // The quarantine is FIFO: the oldest goes back to the end of the free queue first.
    void Release(uint32_t now_ms) {
        while (!quarantine_.empty() && int32_t(now_ms - quarantine_.front().second) >= 0) {
            free_.push_back(quarantine_.front().first);
            quarantine_.pop_front();
        }
    }
    std::deque<uint16_t> free_;
    std::deque<std::pair<uint16_t, uint32_t>> quarantine_;
    std::array<uint8_t, kNetIdMaxIndex + 1> generation_{};
    std::array<bool, kNetIdMaxIndex + 1> used_{};
};

// ---------------------------------------------------------------------------
// The guest's map NetId <-> local object. A local object has at most one
// NetId: binding it again moves it.
struct Binding {
    uint16_t netid = 0;
    uint32_t local = 0;
    uint8_t how = 0;
};

class BindingTable {
public:
    void Bind(uint16_t netid, uint32_t local, uint8_t how = 0) {
        if (!netid || !local) return;
        Unbind(netid);
        UnbindLocal(local);
        by_netid_[netid] = {netid, local, how};
        by_local_[local] = netid;
    }
    void Unbind(uint16_t netid) {
        auto it = by_netid_.find(netid);
        if (it == by_netid_.end()) return;
        by_local_.erase(it->second.local);
        by_netid_.erase(it);
    }
    void UnbindLocal(uint32_t local) {
        auto it = by_local_.find(local);
        if (it == by_local_.end()) return;
        by_netid_.erase(it->second);
        by_local_.erase(it);
    }
    uint32_t Local(uint16_t netid) const {
        auto it = by_netid_.find(netid);
        return it == by_netid_.end() ? 0 : it->second.local;
    }
    uint16_t NetIdOf(uint32_t local) const {
        auto it = by_local_.find(local);
        return it == by_local_.end() ? 0 : it->second;
    }
    const Binding* Find(uint16_t netid) const {
        auto it = by_netid_.find(netid);
        return it == by_netid_.end() ? nullptr : &it->second;
    }
    size_t Size() const { return by_netid_.size(); }
    void Clear() {
        by_netid_.clear();
        by_local_.clear();
    }
    template <typename F>
    void ForEach(F&& f) const {
        for (const auto& [netid, binding] : by_netid_) f(binding);
    }

private:
    std::unordered_map<uint16_t, Binding> by_netid_;
    std::unordered_map<uint32_t, uint16_t> by_local_;
};

// ---------------------------------------------------------------------------
// Quantisation.
constexpr float kPi = 3.14159265358979f;
constexpr float kTwoPi = 2.0f * kPi;

inline int16_t QuantVelocity(float v) {
    const float q = std::round(v * 256.0f);
    if (!std::isfinite(q)) return 0;
    return int16_t(std::clamp(q, -32767.0f, 32767.0f));
}
inline float Velocity(int16_t q) { return float(q) / 256.0f; }

inline uint16_t QuantYaw(float yaw) {
    if (!std::isfinite(yaw)) return 0;
    float turns = yaw / kTwoPi;
    turns -= std::floor(turns);
    return uint16_t(uint32_t(std::lround(turns * 65536.0f)) & 0xFFFF);
}
// In (-pi, pi], the convention of atan2.
inline float Yaw(uint16_t q) {
    const float yaw = float(q) * kTwoPi / 65536.0f;
    return yaw > kPi ? yaw - kTwoPi : yaw;
}
inline int16_t QuantPitch(float pitch) {
    if (!std::isfinite(pitch)) return 0;
    return int16_t(std::clamp(std::round(pitch / kPi * 32767.0f), -32767.0f, 32767.0f));
}
inline float Pitch(int16_t q) { return float(q) * kPi / 32767.0f; }

inline uint16_t QuantHealth(float health) {
    if (!std::isfinite(health) || health <= 0.0f) return 0;
    return uint16_t(std::min(std::round(health * 8.0f), 65535.0f));
}
inline float Health(uint16_t q) { return float(q) / 8.0f; }

// The fire of a soldier in ActorRec::fire: the low 4 bits count the host's
// shots (they wrap; the guest plays the difference, so a lost snapshot loses
// no shot), the high 12 the aim of its record (+0x32C+0x08, degrees, the
// state 13) in tenths, signed.
inline uint16_t PackFire(uint32_t shots, float aim_degrees) {
    float aim = std::isfinite(aim_degrees) ? std::round(aim_degrees * 10.0f) : 0.0f;
    aim = std::clamp(aim, -2047.0f, 2047.0f);
    return uint16_t((uint16_t(int16_t(aim)) << 4) | (shots & 0xF));
}
inline uint8_t FireShots(uint16_t fire) { return uint8_t(fire & 0xF); }
inline float FireAim(uint16_t fire) { return float(int16_t(fire) >> 4) / 10.0f; }
// The new shots between two counts of FireShots.
inline uint8_t NewShots(uint8_t before, uint8_t now) { return uint8_t((now - before) & 0xF); }

// The three rows of a rotation (+0x70 right, +0x80 up, +0x90 front) as a
// quaternion. False when the rows are not a rotation within 1e-3 (a scale, a
// shear) or the determinant is negative (a mirror): the record is then the
// whole matrix (ObjectMatrixRec).
inline bool RowsToQuat(const float rows[9], int16_t out[4]) {
    const float* r0 = rows;
    const float* r1 = rows + 3;
    const float* r2 = rows + 6;
    auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    for (int i = 0; i < 9; ++i)
        if (!std::isfinite(rows[i])) return false;
    if (std::fabs(dot(r0, r0) - 1.0f) > 1e-3f || std::fabs(dot(r1, r1) - 1.0f) > 1e-3f ||
        std::fabs(dot(r2, r2) - 1.0f) > 1e-3f || std::fabs(dot(r0, r1)) > 1e-3f || std::fabs(dot(r0, r2)) > 1e-3f ||
        std::fabs(dot(r1, r2)) > 1e-3f)
        return false;
    const float det = r0[0] * (r1[1] * r2[2] - r1[2] * r2[1]) - r0[1] * (r1[0] * r2[2] - r1[2] * r2[0]) +
                      r0[2] * (r1[0] * r2[1] - r1[1] * r2[0]);
    if (det < 0.0f) return false;
    // m[i][j] = rows[i*3+j]; the rows are the images of the axes (row-vector convention).
    const float m00 = r0[0], m01 = r0[1], m02 = r0[2];
    const float m10 = r1[0], m11 = r1[1], m12 = r1[2];
    const float m20 = r2[0], m21 = r2[1], m22 = r2[2];
    float q[4];  // x, y, z, w
    const float trace = m00 + m11 + m22;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q[3] = 0.25f * s;
        q[0] = (m12 - m21) / s;
        q[1] = (m20 - m02) / s;
        q[2] = (m01 - m10) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q[3] = (m12 - m21) / s;
        q[0] = 0.25f * s;
        q[1] = (m01 + m10) / s;
        q[2] = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q[3] = (m20 - m02) / s;
        q[0] = (m01 + m10) / s;
        q[1] = 0.25f * s;
        q[2] = (m12 + m21) / s;
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q[3] = (m01 - m10) / s;
        q[0] = (m02 + m20) / s;
        q[1] = (m12 + m21) / s;
        q[2] = 0.25f * s;
    }
    const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(len > 0.0f)) return false;
    for (int i = 0; i < 4; ++i) out[i] = int16_t(std::lround(std::clamp(q[i] / len, -1.0f, 1.0f) * 32767.0f));
    return true;
}

inline void QuatToRows(const int16_t in[4], float rows[9]) {
    float x = in[0] / 32767.0f, y = in[1] / 32767.0f, z = in[2] / 32767.0f, w = in[3] / 32767.0f;
    const float len = std::sqrt(x * x + y * y + z * z + w * w);
    if (len > 0.0f) {
        x /= len;
        y /= len;
        z /= len;
        w /= len;
    } else {
        w = 1.0f;
    }
    rows[0] = 1 - 2 * (y * y + z * z);
    rows[1] = 2 * (x * y + z * w);
    rows[2] = 2 * (x * z - y * w);
    rows[3] = 2 * (x * y - z * w);
    rows[4] = 1 - 2 * (x * x + z * z);
    rows[5] = 2 * (y * z + x * w);
    rows[6] = 2 * (x * z + y * w);
    rows[7] = 2 * (y * z - x * w);
    rows[8] = 1 - 2 * (x * x + y * y);
}

// ---------------------------------------------------------------------------
// The newest wins, per entity and component, by snap_seq (in the order of a
// sequence that wraps).
inline bool SnapAfter(uint32_t candidate, uint32_t previous) {
    const uint32_t distance = candidate - previous;
    return distance != 0 && distance < 0x80000000u;
}

class LatestWins {
public:
    // True when the snap is newer than the last one taken for this
    // NetId and component; it becomes the last one.
    bool Accept(uint16_t netid, uint8_t component, uint32_t snap) {
        const uint32_t key = (uint32_t(netid) << 8) | component;
        auto it = last_.find(key);
        if (it != last_.end() && !SnapAfter(snap, it->second)) return false;
        last_[key] = snap;
        return true;
    }
    void Forget(uint16_t netid) {
        for (uint32_t c = 0; c < 256; ++c) last_.erase((uint32_t(netid) << 8) | c);
    }
    void Clear() { last_.clear(); }

private:
    std::unordered_map<uint32_t, uint32_t> last_;
};

// ---------------------------------------------------------------------------
// Samples of a moving entity in host time, and where it is at a given time.
struct Sample {
    uint32_t snap = 0;
    uint32_t host_ms = 0;
    float pos[3] = {0, 0, 0};
    float vel[3] = {0, 0, 0};
    float yaw = 0.0f;
    float pitch = 0.0f;
    bool teleport = false;
};

// The samples of one entity in the order of host time. A sample older than
// all of a full ring is dropped; one at a time already held replaces it when
// its snap is newer. T has `snap` and `host_ms`.
template <typename T>
class TimedRing {
public:
    static constexpr size_t kSize = 8;
    void Push(const T& sample) {
        for (size_t i = 0; i < count_; ++i) {
            if (samples_[i].host_ms == sample.host_ms) {
                if (SnapAfter(sample.snap, samples_[i].snap)) samples_[i] = sample;
                return;
            }
        }
        if (count_ == kSize) {
            if (int32_t(sample.host_ms - samples_[0].host_ms) < 0) return;
            for (size_t i = 1; i < count_; ++i) samples_[i - 1] = samples_[i];
            --count_;
        }
        size_t at = count_;
        while (at > 0 && int32_t(samples_[at - 1].host_ms - sample.host_ms) > 0) {
            samples_[at] = samples_[at - 1];
            --at;
        }
        samples_[at] = sample;
        ++count_;
    }
    size_t Count() const { return count_; }
    const T& At(size_t i) const { return samples_[i]; }
    const T& Newest() const { return samples_[count_ - 1]; }
    void Clear() { count_ = 0; }

private:
    std::array<T, kSize> samples_{};
    size_t count_ = 0;
};
using SampleRing = TimedRing<Sample>;

struct InterpLimits {
    float max_extrapolate_ms = 150.0f;  // actors 150, objects 100
    float teleport_distance = 4.0f;     // a step of the host bigger than this is not drawn between
};
constexpr InterpLimits kActorLimits{150.0f, 4.0f};
constexpr InterpLimits kObjectLimits{100.0f, 4.0f};

struct InterpResult {
    bool ok = false;
    float pos[3] = {0, 0, 0};
    float vel[3] = {0, 0, 0};
    float yaw = 0.0f;
    float pitch = 0.0f;
    float extrapolated_ms = 0.0f;  // how far past the newest sample; 0 when between two
    bool held = false;             // past the cap: the newest sample is held
    bool stepped = false;          // a teleport between the two samples: no lerp
};

inline float LerpYaw(float a, float b, float t) {
    float d = b - a;
    while (d > kPi) d -= kTwoPi;
    while (d < -kPi) d += kTwoPi;
    float y = a + d * t;
    if (y > kPi) y -= kTwoPi;
    if (y <= -kPi) y += kTwoPi;
    return y;
}

inline InterpResult Interpolate(const SampleRing& ring, double t_ms, const InterpLimits& limits = kActorLimits) {
    InterpResult out;
    if (!ring.Count()) return out;
    out.ok = true;
    auto take = [&](const Sample& s) {
        std::memcpy(out.pos, s.pos, sizeof out.pos);
        std::memcpy(out.vel, s.vel, sizeof out.vel);
        out.yaw = s.yaw;
        out.pitch = s.pitch;
    };
    const Sample& oldest = ring.At(0);
    const Sample& newest = ring.Newest();
    // The ring's times relative to the oldest, so a wrap of the u32 clock
    // does not break the comparison.
    const double base = oldest.host_ms;
    auto rel = [&](uint32_t ms) { return double(int32_t(ms - oldest.host_ms)); };
    const double t = t_ms - base;
    if (t <= 0.0) {
        take(oldest);
        return out;
    }
    const double newest_t = rel(newest.host_ms);
    if (t >= newest_t) {
        take(newest);
        const double ahead = t - newest_t;
        const double used = std::min<double>(ahead, limits.max_extrapolate_ms);
        for (int i = 0; i < 3; ++i) out.pos[i] = newest.pos[i] + newest.vel[i] * float(used / 1000.0);
        out.extrapolated_ms = float(ahead);
        out.held = ahead > limits.max_extrapolate_ms;
        return out;
    }
    for (size_t i = 1; i < ring.Count(); ++i) {
        const Sample& b = ring.At(i);
        const double bt = rel(b.host_ms);
        if (t >= bt) continue;
        const Sample& a = ring.At(i - 1);
        const double at = rel(a.host_ms);
        const float dx = b.pos[0] - a.pos[0], dy = b.pos[1] - a.pos[1], dz = b.pos[2] - a.pos[2];
        if (b.teleport || std::sqrt(dx * dx + dy * dy + dz * dz) > limits.teleport_distance) {
            take(a);
            out.stepped = true;
            return out;
        }
        const float alpha = bt > at ? float((t - at) / (bt - at)) : 1.0f;
        for (int k = 0; k < 3; ++k) {
            out.pos[k] = a.pos[k] + (b.pos[k] - a.pos[k]) * alpha;
            out.vel[k] = a.vel[k] + (b.vel[k] - a.vel[k]) * alpha;
        }
        out.yaw = LerpYaw(a.yaw, b.yaw, alpha);
        out.pitch = a.pitch + (b.pitch - a.pitch) * alpha;
        return out;
    }
    take(newest);
    return out;
}

// ---------------------------------------------------------------------------
// The objects (spec 4): a pose is the rotation, as a quaternion when it is
// one, or the three rows as they came (an ObjectMatrixRec), and the position.
struct ObjectSample {
    uint32_t snap = 0;
    uint32_t host_ms = 0;
    float pos[3] = {0, 0, 0};
    float rows[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float quat[4] = {0, 0, 0, 1};  // x, y, z, w; valid when has_quat
    bool has_quat = false;
    uint8_t flags = 0;  // wire::ObjectRecFlags
};
using ObjectRing = TimedRing<ObjectSample>;

inline void QuatToRowsF(const float q_in[4], float rows[9]) {
    float x = q_in[0], y = q_in[1], z = q_in[2], w = q_in[3];
    const float len = std::sqrt(x * x + y * y + z * z + w * w);
    if (len > 0.0f) {
        x /= len;
        y /= len;
        z /= len;
        w /= len;
    } else {
        w = 1.0f;
    }
    rows[0] = 1 - 2 * (y * y + z * z);
    rows[1] = 2 * (x * y + z * w);
    rows[2] = 2 * (x * z - y * w);
    rows[3] = 2 * (x * y - z * w);
    rows[4] = 1 - 2 * (x * x + z * z);
    rows[5] = 2 * (y * z + x * w);
    rows[6] = 2 * (x * z + y * w);
    rows[7] = 2 * (y * z - x * w);
    rows[8] = 1 - 2 * (x * x + y * y);
}

// The sample an ObjectRec makes (the quaternion decoded), or a matrix record.
inline ObjectSample SampleOf(const wire::ObjectRec& r, uint32_t snap, uint32_t host_ms) {
    ObjectSample s;
    s.snap = snap;
    s.host_ms = host_ms;
    std::memcpy(s.pos, r.pos, sizeof s.pos);
    for (int i = 0; i < 4; ++i) s.quat[i] = float(r.quat[i]) / 32767.0f;
    s.has_quat = true;
    QuatToRowsF(s.quat, s.rows);
    s.flags = r.flags;
    return s;
}
inline ObjectSample SampleOf(const wire::ObjectMatrixRec& r, uint32_t snap, uint32_t host_ms) {
    ObjectSample s;
    s.snap = snap;
    s.host_ms = host_ms;
    std::memcpy(s.rows, r.rows, sizeof s.rows);
    std::memcpy(s.pos, r.rows + 9, sizeof s.pos);
    s.flags = r.flags;
    return s;
}

// The short way from a to b (both unit quaternions).
inline void Slerp(const float a[4], const float b_in[4], float t, float out[4]) {
    float b[4] = {b_in[0], b_in[1], b_in[2], b_in[3]};
    float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (d < 0.0f) {
        d = -d;
        for (float& v : b) v = -v;
    }
    float wa, wb;
    if (d > 0.9995f) {
        wa = 1.0f - t;
        wb = t;
    } else {
        const float theta = std::acos(std::clamp(d, -1.0f, 1.0f));
        const float sin_theta = std::sin(theta);
        wa = std::sin((1.0f - t) * theta) / sin_theta;
        wb = std::sin(t * theta) / sin_theta;
    }
    float len = 0.0f;
    for (int i = 0; i < 4; ++i) {
        out[i] = a[i] * wa + b[i] * wb;
        len += out[i] * out[i];
    }
    len = std::sqrt(len);
    if (len > 0.0f)
        for (int i = 0; i < 4; ++i) out[i] /= len;
}

inline float MaxDiff(const float* a, const float* b, size_t n) {
    float d = 0.0f;
    for (size_t i = 0; i < n; ++i) d = std::max(d, std::fabs(a[i] - b[i]));
    return d;
}

struct ObjectPose {
    bool ok = false;
    float rows[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float pos[3] = {0, 0, 0};
    uint8_t flags = 0;             // the newest sample's
    bool moving = false;           // between two samples that differ, or extrapolated
    bool held = false;             // past the cap of the extrapolation
    bool stepped = false;          // a teleport between the two samples
    float extrapolated_ms = 0.0f;
};

// Where an object is at host time t: between the two samples around it (lerp
// and slerp; a matrix that is not a rotation steps), past the newest with the
// speed of the last two for up to the cap, then held. A sample at rest is
// never extrapolated.
inline ObjectPose InterpolateObject(const ObjectRing& ring, double t_ms, const InterpLimits& limits = kObjectLimits) {
    ObjectPose out;
    if (!ring.Count()) return out;
    out.ok = true;
    auto take = [&](const ObjectSample& s) {
        std::memcpy(out.rows, s.rows, sizeof out.rows);
        std::memcpy(out.pos, s.pos, sizeof out.pos);
    };
    const ObjectSample& oldest = ring.At(0);
    const ObjectSample& newest = ring.Newest();
    out.flags = newest.flags;
    auto rel = [&](uint32_t ms) { return double(int32_t(ms - oldest.host_ms)); };
    const double t = t_ms - double(oldest.host_ms);
    if (t <= 0.0) {
        take(oldest);
        return out;
    }
    const double newest_t = rel(newest.host_ms);
    if (t >= newest_t) {
        take(newest);
        const double ahead = t - newest_t;
        out.extrapolated_ms = float(ahead);
        out.held = ahead > limits.max_extrapolate_ms;
        if (ring.Count() >= 2 && !(newest.flags & (wire::kObjectRest | wire::kObjectTeleport))) {
            const ObjectSample& before = ring.At(ring.Count() - 2);
            const double span = newest_t - rel(before.host_ms);
            const float step = std::sqrt((newest.pos[0] - before.pos[0]) * (newest.pos[0] - before.pos[0]) +
                                         (newest.pos[1] - before.pos[1]) * (newest.pos[1] - before.pos[1]) +
                                         (newest.pos[2] - before.pos[2]) * (newest.pos[2] - before.pos[2]));
            if (span > 0.0 && step <= limits.teleport_distance) {
                const double used = std::min<double>(ahead, limits.max_extrapolate_ms);
                bool moved = false;
                for (int i = 0; i < 3; ++i) {
                    const float v = float((newest.pos[i] - before.pos[i]) / span);
                    out.pos[i] = newest.pos[i] + v * float(used);
                    moved = moved || std::fabs(v) > 1e-6f;
                }
                out.moving = moved && !out.held;
            }
        }
        return out;
    }
    for (size_t i = 1; i < ring.Count(); ++i) {
        const ObjectSample& b = ring.At(i);
        const double bt = rel(b.host_ms);
        if (t >= bt) continue;
        const ObjectSample& a = ring.At(i - 1);
        const double at = rel(a.host_ms);
        const float dx = b.pos[0] - a.pos[0], dy = b.pos[1] - a.pos[1], dz = b.pos[2] - a.pos[2];
        if ((b.flags & wire::kObjectTeleport) || std::sqrt(dx * dx + dy * dy + dz * dz) > limits.teleport_distance) {
            take(a);
            out.stepped = true;
            return out;
        }
        const float alpha = bt > at ? float((t - at) / (bt - at)) : 1.0f;
        for (int k = 0; k < 3; ++k) out.pos[k] = a.pos[k] + (b.pos[k] - a.pos[k]) * alpha;
        if (a.has_quat && b.has_quat) {
            float q[4];
            Slerp(a.quat, b.quat, alpha, q);
            QuatToRowsF(q, out.rows);
        } else {
            std::memcpy(out.rows, (alpha < 0.5f ? a : b).rows, sizeof out.rows);
        }
        out.moving = MaxDiff(a.pos, b.pos, 3) > 1e-4f || MaxDiff(a.rows, b.rows, 9) > 1e-4f;
        return out;
    }
    take(newest);
    return out;
}

// The guest writes an object's matrix only while it is moving, or when the
// pose differs from what the object has by more than kWriteEpsilon.
constexpr float kWriteEpsilon = 1e-4f;
inline bool ShouldWriteObject(const float target[12], const float last[12], bool moving) {
    return moving || MaxDiff(target, last, 12) > kWriteEpsilon;
}

// The host's watch of one object (spec 2, cadence): moving - its matrix more
// than kMoved from the one last sent - it is dirty in every snapshot; still
// for kRestFrames frames, it goes kRestSends more times with the rest bit,
// and then only with the refresh.
class ObjectMotionWatch {
public:
    static constexpr float kMoved = 0.002f;
    static constexpr float kStill = kMoved / 4.0f;  // a frame's step under this is still
    static constexpr uint32_t kRestFrames = 10;
    static constexpr uint32_t kRestSends = 3;

    // Each engine frame: the matrix (+0x70..+0xA8, 12 floats).
    void Frame(const float m[12]) {
        if (have_frame_ && MaxDiff(m, frame_, 12) > kStill) {
            still_ = 0;
        } else if (still_ < 0xFFFF) {
            ++still_;
        }
        std::memcpy(frame_, m, sizeof frame_);
        have_frame_ = true;
    }
    bool AtRest() const { return still_ >= kRestFrames; }
    // Is it dirty for this snapshot?
    bool Dirty() const {
        if (!have_frame_) return false;
        if (!have_sent_) return true;
        if (MaxDiff(frame_, sent_, 12) > kMoved) return true;
        return AtRest() && moved_since_rest_ && rest_sends_ < kRestSends;
    }
    // It went out with this matrix.
    void Sent(const float m[12]) {
        // The first send is where it is, not a motion.
        const bool first = !have_sent_;
        if (!first && MaxDiff(m, sent_, 12) > kMoved) moved_since_rest_ = true;
        std::memcpy(sent_, m, sizeof sent_);
        have_sent_ = true;
        if (AtRest()) {
            if (++rest_sends_ >= kRestSends) moved_since_rest_ = false;
        } else {
            rest_sends_ = 0;
            if (!first) moved_since_rest_ = true;
        }
    }
    uint32_t RestSends() const { return rest_sends_; }

private:
    float frame_[12] = {};
    float sent_[12] = {};
    bool have_frame_ = false, have_sent_ = false;
    bool moved_since_rest_ = false;
    uint32_t still_ = 0;
    uint32_t rest_sends_ = 0;
};

// ---------------------------------------------------------------------------
// The drops of a soldier (spec 1, 3 and 4): an item a dying soldier drops is
// made by each side's own engine, at an address of the pool each side picks
// on its own and with no key. Both sides number them the same way - the
// dropper, the routine (1 sub_001EA8A0, 2 sub_001E7090) and the ordinal of
// the link among that dropper's links of that routine - and the guest binds
// the host's DefRec to its own drop of the same number.
struct DropKey {
    uint16_t dropper = 0;  // the host's NetId of the soldier
    uint8_t routine = 0;
    uint8_t ordinal = 0;
    bool operator==(const DropKey& o) const {
        return dropper == o.dropper && routine == o.routine && ordinal == o.ordinal;
    }
};

// The ordinal of the next link of a dropper's routine.
class DropOrdinals {
public:
    uint8_t Next(uint32_t dropper, uint8_t routine) {
        uint8_t& n = next_[(uint64_t(dropper) << 8) | routine];
        return n++;
    }
    // The links of that dropper's routine so far.
    uint8_t Count(uint32_t dropper, uint8_t routine) const {
        auto it = next_.find((uint64_t(dropper) << 8) | routine);
        return it == next_.end() ? 0 : it->second;
    }
    void Clear() { next_.clear(); }

private:
    std::unordered_map<uint64_t, uint8_t> next_;
};

// The guest's own drops, waiting for the host's definition.
class DropBook {
public:
    static constexpr uint64_t kKeepMs = 30000;
    void Note(const DropKey& key, uint32_t local, uint64_t now_ms) {
        Forget(local);
        drops_.push_back({key, local, now_ms});
    }
    // The one local drop of that number, 0 when none (or more than one: no guess).
    uint32_t Match(const DropKey& key) const {
        uint32_t found = 0;
        for (const auto& d : drops_) {
            if (!(d.key == key)) continue;
            if (found) return 0;
            found = d.local;
        }
        return found;
    }
    void Forget(uint32_t local) {
        drops_.erase(std::remove_if(drops_.begin(), drops_.end(), [&](const Drop& d) { return d.local == local; }),
                     drops_.end());
    }
    void Prune(uint64_t now_ms) {
        drops_.erase(std::remove_if(drops_.begin(), drops_.end(),
                                    [&](const Drop& d) { return Age(d, now_ms) > kKeepMs; }),
                     drops_.end());
    }
    // The drops no definition of the host took in `age_ms`: they are the
    // guest's alone. They leave the book.
    std::vector<uint32_t> TakeExpired(uint64_t now_ms, uint64_t age_ms) {
        std::vector<uint32_t> out;
        for (auto it = drops_.begin(); it != drops_.end();) {
            if (Age(*it, now_ms) >= age_ms) {
                out.push_back(it->local);
                it = drops_.erase(it);
            } else {
                ++it;
            }
        }
        return out;
    }
    size_t Size() const { return drops_.size(); }
    void Clear() { drops_.clear(); }

private:
    struct Drop {
        DropKey key;
        uint32_t local;
        uint64_t ms;
    };
    // A drop noted after the time the caller took is not old.
    static uint64_t Age(const Drop& d, uint64_t now_ms) { return now_ms > d.ms ? now_ms - d.ms : 0; }
    std::vector<Drop> drops_;
};

// ---------------------------------------------------------------------------
// The guest asks before it takes an item (spec 5): one request in flight per
// item (an answer, or kTimeoutMs), kCooldownMs after a refusal before it asks
// again. While a request is unanswered (up to kBlockMs) the host's taken bit
// is not applied to that item: the grant that is on its way gives the item
// through the engine, and an item taken in silence first would give nothing.
class PickupAsks {
public:
    static constexpr uint64_t kTimeoutMs = 3000;
    static constexpr uint64_t kCooldownMs = 1000;
    static constexpr uint64_t kBlockMs = 10000;

    bool CanAsk(uint32_t item, uint64_t now_ms) const {
        auto it = asks_.find(item);
        if (it == asks_.end()) return true;
        const Ask& a = it->second;
        if (a.refused) return now_ms - a.refused_ms >= kCooldownMs;
        return now_ms - a.asked_ms >= kTimeoutMs;
    }
    void Asked(uint32_t item, uint64_t now_ms) { asks_[item] = {now_ms, 0, false}; }
    // The host's answer.
    void Granted(uint32_t item) { asks_.erase(item); }
    void Refused(uint32_t item, uint64_t now_ms) {
        Ask& a = asks_[item];
        a.refused = true;
        a.refused_ms = now_ms;
    }
    bool InFlight(uint32_t item, uint64_t now_ms) const {
        auto it = asks_.find(item);
        return it != asks_.end() && !it->second.refused && now_ms - it->second.asked_ms < kTimeoutMs;
    }
    // The taken bit waits for the answer.
    bool BlocksTaken(uint32_t item, uint64_t now_ms) const {
        auto it = asks_.find(item);
        return it != asks_.end() && !it->second.refused && now_ms - it->second.asked_ms < kBlockMs;
    }
    void Prune(uint64_t now_ms) {
        for (auto it = asks_.begin(); it != asks_.end();) {
            const Ask& a = it->second;
            const bool old = a.refused ? now_ms - a.refused_ms >= kCooldownMs : now_ms - a.asked_ms >= kBlockMs;
            if (old) it = asks_.erase(it);
            else ++it;
        }
    }
    size_t Size() const { return asks_.size(); }
    void Clear() { asks_.clear(); }

private:
    struct Ask {
        uint64_t asked_ms = 0;
        uint64_t refused_ms = 0;
        bool refused = false;
    };
    std::unordered_map<uint32_t, Ask> asks_;
};

// ---------------------------------------------------------------------------
// The host's clock as the guest sees it. offset = host_time_ms - local_ms,
// where local is the guest's own engine time. A sample above the offset
// enters at once (it came faster). The offset is the highest sample of the
// last kWindowMs: a lower one lets it sink only when the faster ones left
// the window. The spec's "sink by 2 ms a second" assumed two clocks of the
// same rate; the two engines run their fixed dt at their own frame rates,
// and measured in combat the host's time ran 5-20% slower than the guest's
// for tens of seconds - at 2 ms/s the guest drew ahead of every sample and
// extrapolated for good. Three samples in a row more than kResyncMs below
// are a host that paused or restarted its clock: the offset takes them.
class HostClock {
public:
    static constexpr double kWindowMs = 500.0;
    static constexpr double kResyncMs = 250.0;

    void Sample(uint32_t host_ms, uint64_t local_ms) {
        const double sample = double(host_ms) - double(local_ms);
        newest_host_ms_ = have_ ? (SnapAfter(host_ms, newest_host_ms_) ? host_ms : newest_host_ms_) : host_ms;
        if (have_ && sample < offset_ - kResyncMs) {
            if (++low_ < 3) return;
            window_.clear();
        } else {
            low_ = 0;
        }
        have_ = true;
        while (!window_.empty() && double(local_ms) - double(window_.front().second) > kWindowMs) window_.pop_front();
        // A max-queue: a sample hides the older ones below it.
        while (!window_.empty() && window_.back().first <= sample) window_.pop_back();
        window_.emplace_back(sample, local_ms);
        offset_ = window_.front().first;
    }
    bool Valid() const { return have_; }
    double Offset() const { return offset_; }
    uint32_t NewestHostMs() const { return newest_host_ms_; }
    void Reset() { *this = HostClock(); }

private:
    bool have_ = false;
    double offset_ = 0.0;
    std::deque<std::pair<double, uint64_t>> window_;
    uint32_t newest_host_ms_ = 0;
    int low_ = 0;
};

// The time the guest draws the host's world at, advanced by the engine's dt.
// The target is local + offset - delay; an error above kSnapMs is crossed
// at once, a smaller one is closed by 10% of it a frame, at most 10% of dt.
class RenderClock {
public:
    static constexpr double kDelayMs = 100.0;
    static constexpr double kSnapMs = 250.0;

    double Advance(double dt_seconds, uint64_t local_ms, double offset) {
        if (!std::isfinite(dt_seconds) || dt_seconds < 0.0) dt_seconds = 0.0;
        const double dt_ms = dt_seconds * 1000.0;
        const double target = double(local_ms) + offset - kDelayMs;
        if (!have_) {
            now_ = target;
            have_ = true;
            error_ = 0.0;
            return now_;
        }
        now_ += dt_ms;
        error_ = target - now_;
        if (std::fabs(error_) > kSnapMs) {
            now_ = target;
            ++snaps_;
        } else {
            const double limit = 0.1 * dt_ms;
            now_ += std::clamp(0.1 * error_, -limit, limit);
        }
        return now_;
    }
    double Now() const { return now_; }
    double Error() const { return error_; }
    uint32_t Snaps() const { return snaps_; }
    bool Valid() const { return have_; }
    void Reset() { *this = RenderClock(); }

private:
    bool have_ = false;
    double now_ = 0.0;
    double error_ = 0.0;
    uint32_t snaps_ = 0;
};

// ---------------------------------------------------------------------------
// A death the guest did not see (spec 4): the host's actor was dead in at
// least two distinct snapshots, the first of them at least 250 ms ago, the
// guest's actor is alive and no damage of the host is still waiting for it.
struct DeathWatch {
    uint32_t dead_snaps = 0;    // distinct snapshots that said dead
    uint32_t last_dead_snap = 0;
    uint64_t first_dead_ms = 0;  // local time of the first of them
    void Observe(bool dead, uint32_t snap, uint64_t local_ms) {
        if (!dead) {
            dead_snaps = 0;
            return;
        }
        if (dead_snaps && !SnapAfter(snap, last_dead_snap)) return;
        if (!dead_snaps) first_dead_ms = local_ms;
        ++dead_snaps;
        last_dead_snap = snap;
    }
};
constexpr uint32_t kReconcileMinSnaps = 2;
constexpr uint64_t kReconcileMinMs = 250;

inline bool ShouldReconcileDeath(const DeathWatch& watch, uint64_t now_ms, uint32_t guest_state,
                                 bool damage_pending) {
    return watch.dead_snaps >= kReconcileMinSnaps && now_ms - watch.first_dead_ms >= kReconcileMinMs &&
           guest_state == 0 && !damage_pending;
}

// ---------------------------------------------------------------------------
// A destructible the guest is behind on (spec 4, used from S5): the host's
// record has to be stable for kDestructStableMs before the guest acts, and a
// replay that did not move the guest after kDestructMaxTries is stuck.
enum class DestructAction { kNone, kAlreadyReconciled, kReplay, kStuck };
constexpr uint64_t kDestructStableMs = 500;
constexpr uint32_t kDestructMaxTries = 4;

// The stages of a destructible go up as it breaks; -1 is none left (the
// last one broke), the most broken of all.
inline int64_t StageRank(int32_t stage) { return stage < 0 ? int64_t(1) << 40 : int64_t(stage); }

// The guest is behind the host: an earlier stage, or the same stage with more
// life (the life of two stages is not compared: a stage may begin with more).
inline bool DestructBehind(float host_life, int32_t host_stage, float guest_life, int32_t guest_stage) {
    const int64_t h = StageRank(host_stage), g = StageRank(guest_stage);
    return g < h || (g == h && guest_life > host_life + 1e-3f);
}

inline DestructAction DestructDecision(float host_life, int32_t host_stage, float guest_life, int32_t guest_stage,
                                       uint64_t stable_ms, uint32_t tries) {
    if (!DestructBehind(host_life, host_stage, guest_life, guest_stage))
        return guest_stage == host_stage && std::fabs(guest_life - host_life) <= 1e-3f ? DestructAction::kNone
                                                                                       : DestructAction::kAlreadyReconciled;
    if (stable_ms < kDestructStableMs) return DestructAction::kNone;
    if (tries >= kDestructMaxTries) return DestructAction::kStuck;
    return DestructAction::kReplay;
}

// The damage that takes a life of one life (or a part) from the guest's
// value to the host's: the replay sets the life to the guest's and deals the
// difference, a hair more when the host's is gone so the threshold of zero
// is crossed the same way.
inline float DestructDamage(float guest_life, float host_life) {
    float damage = guest_life - host_life;
    if (host_life <= 0.0f) damage += 0.001f;
    return damage;
}

// The state of a destructible as one number, to tell when it changed.
inline uint32_t DestructHash(const wire::DestructHead& head, const std::vector<wire::DestructPart>& parts) {
    uint32_t h = 2166136261u;
    auto mix = [&](const void* p, size_t n) {
        const uint8_t* b = static_cast<const uint8_t*>(p);
        for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 16777619u;
    };
    mix(&head.flags, 1);
    mix(&head.part_count, 1);
    for (const auto& part : parts) {
        mix(&part.life, sizeof part.life);
        mix(&part.stage, sizeof part.stage);
    }
    return h;
}

// ---------------------------------------------------------------------------
// The LiveSet: a bit per NetId index the host has. Absence is never removal
// by itself: a NetId absent from two LiveSets in a row is gone.
inline void LiveSetSet(wire::LiveSetRec* rec, uint16_t netid) {
    const uint16_t index = NetIdIndex(netid);
    if (!index) return;
    rec->bits[index >> 3] = uint8_t(rec->bits[index >> 3] | (1u << (index & 7)));
    rec->bit_count = wire::kLiveSetBits;
}
inline bool LiveSetHas(const wire::LiveSetRec& rec, uint16_t netid) {
    const uint16_t index = NetIdIndex(netid);
    if (!index || index >= rec.bit_count) return false;
    return (rec.bits[index >> 3] >> (index & 7)) & 1;
}

class AbsenceTracker {
public:
    static constexpr uint32_t kMisses = 2;
    // A new LiveSet (one per snap_seq; the same snap again is ignored).
    // Returns the known NetIds absent from it and from the one before.
    std::vector<uint16_t> Observe(const wire::LiveSetRec& rec, uint32_t snap, const std::vector<uint16_t>& known) {
        std::vector<uint16_t> gone;
        if (have_ && !SnapAfter(snap, last_snap_)) return gone;
        have_ = true;
        last_snap_ = snap;
        for (uint16_t netid : known) {
            if (LiveSetHas(rec, netid)) {
                misses_.erase(netid);
                continue;
            }
            if (++misses_[netid] >= kMisses) gone.push_back(netid);
        }
        return gone;
    }
    uint32_t Misses(uint16_t netid) const {
        auto it = misses_.find(netid);
        return it == misses_.end() ? 0 : it->second;
    }
    void Forget(uint16_t netid) { misses_.erase(netid); }
    void Clear() {
        misses_.clear();
        have_ = false;
    }

private:
    std::unordered_map<uint16_t, uint32_t> misses_;
    uint32_t last_snap_ = 0;
    bool have_ = false;
};

// ---------------------------------------------------------------------------
// What goes in the room left after the records that always go. score = base
// x distance weight x (4 when dirty) + 2 x age / period; an entity older
// than twice its period goes before all the rest (no starvation).
inline float DistanceWeight(float distance) {
    if (distance < 20.0f) return 4.0f;
    if (distance < 50.0f) return 2.0f;
    return 1.0f;
}

class PriorityScheduler {
public:
    struct Item {
        uint32_t key = 0;
        float base = 1.0f;
        uint32_t period_ms = 1000;
        float weight = 1.0f;
        bool dirty = true;
        bool sent = false;
        uint32_t last_sent_ms = 0;
    };

    void Upsert(uint32_t key, float base, uint32_t period_ms, float weight) {
        Item& item = items_[key];
        item.key = key;
        item.base = base;
        item.period_ms = std::max<uint32_t>(period_ms, 1);
        item.weight = weight;
    }
    void MarkDirty(uint32_t key) {
        auto it = items_.find(key);
        if (it != items_.end()) it->second.dirty = true;
    }
    void MarkSent(uint32_t key, uint32_t now_ms) {
        auto it = items_.find(key);
        if (it == items_.end()) return;
        it->second.sent = true;
        it->second.dirty = false;
        it->second.last_sent_ms = now_ms;
    }
    void Remove(uint32_t key) { items_.erase(key); }
    bool Has(uint32_t key) const { return items_.count(key) != 0; }
    size_t Size() const { return items_.size(); }
    void Clear() { items_.clear(); }

    // The age of an item, in ms (never sent: very old).
    uint32_t Age(const Item& item, uint32_t now_ms) const {
        return item.sent ? now_ms - item.last_sent_ms : std::numeric_limits<uint32_t>::max() / 2;
    }
    // Over its period: due for the guaranteed refresh.
    bool Due(uint32_t key, uint32_t now_ms) const {
        auto it = items_.find(key);
        return it != items_.end() && (it->second.dirty || Age(it->second, now_ms) >= it->second.period_ms);
    }
    // The oldest age over its period, in multiples of it (bandwidth stat).
    // `key_class` (key >> 16) picks one kind of record; -1 all of them.
    float WorstAge(uint32_t now_ms, int key_class = -1) const {
        float worst = 0.0f;
        for (const auto& [key, item] : items_)
            if (item.sent && (key_class < 0 || int(key >> 16) == key_class))
                worst = std::max(worst, float(Age(item, now_ms)) / float(item.period_ms));
        return worst;
    }

    // The keys due (dirty or past their period), the most urgent first.
    std::vector<uint32_t> Order(uint32_t now_ms) const {
        struct Ranked {
            uint32_t key;
            bool overdue;
            double score;
        };
        std::vector<Ranked> ranked;
        ranked.reserve(items_.size());
        for (const auto& [key, item] : items_) {
            const double age = Age(item, now_ms);
            if (!item.dirty && age < item.period_ms) continue;
            const double score = double(item.base) * item.weight * (item.dirty ? 4.0 : 1.0) + 2.0 * age / item.period_ms;
            ranked.push_back({key, age > 2.0 * item.period_ms, score});
        }
        std::sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
            if (a.overdue != b.overdue) return a.overdue;
            if (a.score != b.score) return a.score > b.score;
            return a.key < b.key;
        });
        std::vector<uint32_t> keys;
        keys.reserve(ranked.size());
        for (const auto& r : ranked) keys.push_back(r.key);
        return keys;
    }

private:
    std::unordered_map<uint32_t, Item> items_;
};

// ---------------------------------------------------------------------------
// One snapshot's parts: the records that always go may use up to the
// ceiling (kMaxParts); the rest only the normal budget.
constexpr size_t kNormalParts = 2;

class PartWriter {
public:
    PartWriter() : packer_(wire::kMaxParts) {}
    bool AddAlways(const void* record, size_t size) { return packer_.Add(record, size); }
    bool Fits(size_t size) const { return packer_.Fits(size, kNormalParts); }
    bool AddOptional(const void* record, size_t size) {
        if (!packer_.Fits(size, kNormalParts)) return false;
        return packer_.Add(record, size);
    }
    size_t PartCount() const { return packer_.PartCount(); }
    size_t Bytes() const { return packer_.Bytes(); }
    std::vector<std::vector<uint8_t>> Encode(const wire::WorldHeader& header) const { return packer_.Encode(header); }

private:
    wire::PartPacker packer_;
};

}  // namespace repl
}  // namespace coop
}  // namespace game
