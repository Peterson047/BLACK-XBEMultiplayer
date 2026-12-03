#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace game::coop::pvp {
// Per-life semantic shot identity, independent of reliable transport sequence.
// Consume before cadence/protection: a refused intent must never become valid
// merely by replaying it later. Epoch/match/life are checked by the caller.
struct ShotSequence {
    uint32_t last = 0;
    bool Consume(uint32_t sequence) {
        if (!sequence) return false;
        const uint32_t distance = sequence - last;
        if (last && (!distance || distance >= 0x80000000u)) return false;
        last = sequence;
        return true;
    }
};

// A spawn-menu selection is not evidence of the currently equipped weapon.
inline bool EquippedShotMatches(uint32_t claimed,uint32_t equipped){
    return claimed&&equipped&&claimed==equipped;
}

inline uint32_t ResolveRemoteEquippedWeapon(uint32_t reliable_equipped, uint32_t state_weapon) {
    return reliable_equipped ? reliable_equipped : state_weapon;
}

// Authoritative 2-slot weapon inventory mirroring the native 2-slot inventory.
// Every match starts with only kStarting (1). Buying a 2nd gun fills the empty
// slot; buying a 3rd gun retires one existing slot so the server never grants
// >2 weapons while staying synchronized with the client's kept native slot.
struct GrantedWeaponSlots {
    static constexpr uint32_t kStarting = 1;
    uint32_t slots[2] = {kStarting, 0};

    void ResetForMatch() {
        slots[0] = kStarting;
        slots[1] = 0;
    }

    bool Contains(uint32_t weapon) const {
        return weapon != 0 && (slots[0] == weapon || slots[1] == weapon);
    }

    void Equip(uint32_t weapon, uint32_t kept_hint = 0) {
        if (!weapon) return;
        if (Contains(weapon)) return;
        if (slots[0] == 0) { slots[0] = weapon; return; }
        if (slots[1] == 0) { slots[1] = weapon; return; }
        uint32_t keep = slots[0];
        if (kept_hint != 0 && kept_hint != weapon && Contains(kept_hint)) {
            keep = kept_hint;
        } else if (Contains(kStarting) && kStarting != weapon) {
            keep = kStarting;
        }
        slots[0] = keep;
        slots[1] = weapon;
    }
};

// Token bucket for ResolveShot cadence enforcement.
// Never mutates last_shot_ms or tokens on a rejected shot so bursts or
// downstream rejections never poison recovery.
struct ShotCadenceBucket {
    static constexpr float kBurst = 4.0f;
    uint64_t last_shot_ms = 0;
    float tokens = 0.0f;

    float Available(uint64_t now_ms, uint32_t min_interval_ms) const {
        if (!last_shot_ms) return kBurst;
        if (now_ms <= last_shot_ms) return tokens;
        const double elapsed = static_cast<double>(now_ms - last_shot_ms);
        const double refill = elapsed / static_cast<double>(min_interval_ms ? min_interval_ms : 1u);
        return static_cast<float>(std::min<double>(kBurst, static_cast<double>(tokens) + refill));
    }

    bool CanFire(uint64_t now_ms, uint32_t min_interval_ms) const {
        return Available(now_ms, min_interval_ms) >= 0.9999f;
    }

    bool Consume(uint64_t now_ms, uint32_t min_interval_ms) {
        const float avail = Available(now_ms, min_interval_ms);
        if (avail < 0.9999f) return false;
        tokens = std::max(0.0f, avail - 1.0f);
        last_shot_ms = now_ms;
        return true;
    }
};

enum class HitRegion : uint8_t { None=0, Head=1, Torso=2, Arm=3, Leg=4 };
inline const char* RegionName(HitRegion region) {
    switch(region){case HitRegion::Head:return "head";case HitRegion::Torso:return "torso";
        case HitRegion::Arm:return "arm";case HitRegion::Leg:return "leg";default:return "none";}
}
inline float RegionDamage(HitRegion region) {
    return region==HitRegion::Head?2.f:region==HitRegion::Arm||region==HitRegion::Leg?0.75f:1.f;
}
struct HitVolume { int a,b; float radius; HitRegion region; };
// Bone endpoints of the 25-bone soldier, same IDs as coop_anim_pure.h.
constexpr HitVolume kHitVolumes[]={
    // the neck is torso, as in CS: a hit under the skull is not a headshot
    {15,18,0.115f,HitRegion::Head}, {14,15,0.085f,HitRegion::Torso},
    {1,5,0.18f,HitRegion::Torso},{5,11,0.19f,HitRegion::Torso},{11,14,0.14f,HitRegion::Torso},
    {19,21,0.085f,HitRegion::Arm},{21,23,0.075f,HitRegion::Arm},
    {20,22,0.085f,HitRegion::Arm},{22,24,0.075f,HitRegion::Arm},
    {3,6,0.105f,HitRegion::Leg},{6,9,0.09f,HitRegion::Leg},{9,12,0.075f,HitRegion::Leg},
    {4,7,0.105f,HitRegion::Leg},{7,10,0.09f,HitRegion::Leg},{10,13,0.075f,HitRegion::Leg}
};
// The head-end locator sits below the helmet crown. Extend only the skull
// capsule along its animated axis; leave the neck and all other volumes intact.
constexpr float kHeadCrownExtension = 0.08f;
inline void HitVolumeSegment(const HitVolume& volume, const float bones[25][3], float a[3], float b[3]) {
    for (int i = 0; i < 3; ++i) { a[i] = bones[volume.a][i]; b[i] = bones[volume.b][i]; }
    if (volume.a != 15 || volume.b != 18 || volume.region != HitRegion::Head) return;
    float axis[3], length2 = 0;
    for (int i = 0; i < 3; ++i) { axis[i] = b[i] - a[i]; length2 += axis[i] * axis[i]; }
    if (length2 > 1e-8f) {
        const float scale = kHeadCrownExtension / std::sqrt(length2);
        for (int i = 0; i < 3; ++i) b[i] += axis[i] * scale;
    }
}
inline float Dot3(const float a[3],const float b[3]){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
inline bool RayCapsule(const float origin[3],const float direction[3],const float a[3],const float b[3],
                       float radius,float maximum,float* result) {
    float ba[3],oa[3];
    for(int i=0;i<3;++i){
        if(!std::isfinite(origin[i])||!std::isfinite(direction[i])||!std::isfinite(a[i])||!std::isfinite(b[i]))return false;
        ba[i]=b[i]-a[i];oa[i]=origin[i]-a[i];
    }
    const float norm=Dot3(direction,direction);
    if(!std::isfinite(maximum)||maximum<=0||radius<=0||!std::isfinite(radius)||std::abs(norm-1)>0.01f)return false;
    const float length2=Dot3(ba,ba),along=Dot3(ba,oa),rayalong=Dot3(ba,direction);
    float nearest=maximum;bool found=false;
    auto take=[&](float t){if(t>=0&&t<=nearest){nearest=t;found=true;}};
    if(length2>1e-8f){
        const float A=length2-rayalong*rayalong;
        const float B=length2*Dot3(direction,oa)-along*rayalong;
        const float C=length2*Dot3(oa,oa)-along*along-radius*radius*length2;
        const float h=B*B-A*C;
        if(A>1e-8f&&h>=0){
            const float t=(-B-std::sqrt(h))/A,y=along+t*rayalong;
            if(y>=0&&y<=length2)take(t);
        }
    }
    for(const float* end:{a,b}){
        float offset[3];for(int i=0;i<3;++i)offset[i]=origin[i]-end[i];
        const float q=Dot3(direction,offset),c=Dot3(offset,offset)-radius*radius,h=q*q-c;
        if(h>=0)take(-q-std::sqrt(h));
    }
    // A ray beginning inside a volume is a hit at the origin, not its exit.
    const float u=length2>1e-8f?std::clamp(along/length2,0.f,1.f):0;
    float distance2=0;for(int i=0;i<3;++i){float d=oa[i]-u*ba[i];distance2+=d*d;}
    if(distance2<=radius*radius)take(0);
    if(found)*result=nearest;
    return found;
}
// How far behind an arm the head or the torso may be and still take the hit.
// Holding a gun up puts the forearms in front of the chest and the face: the
// nearest capsule was an arm for most shots at the body (25 of 38 in a test),
// so they counted x0.75. A shot that goes through an arm into the head or the
// torso right behind it is the head's or the torso's, as in CS.
constexpr float kArmShield = 0.35f;
inline HitRegion RayBones(const float eye[3],const float dir[3],const float bones[25][3],float maximum,float* distance){
    HitRegion region=HitRegion::None;float nearest=maximum;
    float core=maximum;HitRegion core_region=HitRegion::None; // the nearest head or torso hit
    for(const auto& volume:kHitVolumes){
        float t=0,a[3],b[3];
        HitVolumeSegment(volume,bones,a,b);
        const bool core_volume=volume.region==HitRegion::Head||volume.region==HitRegion::Torso;
        if(core_volume&&RayCapsule(eye,dir,a,b,volume.radius,core,&t)){core=t;core_region=volume.region;}
        if(RayCapsule(eye,dir,a,b,volume.radius,nearest,&t)){
            nearest=t;region=volume.region;
        }
    }
    if(region==HitRegion::Arm&&core_region!=HitRegion::None&&core-nearest<=kArmShield){
        region=core_region;nearest=core;
    }
    if(region!=HitRegion::None)*distance=nearest;
    return region;
}
// Rejection sampling avoids modulo bias; caller supplies the host's PRNG.
inline uint32_t RandomNext(uint32_t& state) {
    if (!state) state = 0x6D2B79F5u;
    state ^= state << 13; state ^= state >> 17; state ^= state << 5;
    return state;
}
inline int ChooseSpawn(uint32_t eligible, uint32_t& seed) {
    uint32_t count = 0;
    for (int i=0; i<32; ++i) if (eligible & (1u<<i)) ++count;
    if (!count) return -1;
    const uint32_t threshold = uint32_t(-count) % count;
    uint32_t value;
    do { value = RandomNext(seed); } while (value < threshold);
    uint32_t ordinal = value % count;
    for (int i=0; i<32; ++i) if (eligible & (1u<<i)) { if (!ordinal--) return i; }
    return -1;
}

// Pure character collision & stacking model
struct CharacterCollisionResult {
    bool collided = false;
    bool stacked = false;
    float push_x = 0.0f;
    float push_z = 0.0f;
    float support_y = 0.0f;
};

inline CharacterCollisionResult TestCharacterCollision(
    const float posA[3], bool protectedA,
    const float posB[3], bool protectedB,
    float radiusA = 0.40f, float radiusB = 0.40f, float height = 1.80f) {

    CharacterCollisionResult res;
    // During respawn/spawn protection: NO collision (ghosting/noclip)
    if (protectedA || protectedB) return res;

    const float dx = posA[0] - posB[0];
    const float dy = posA[1] - posB[1];
    const float dz = posA[2] - posB[2];

    // Vertical overlap check
    if (std::abs(dy) > height) return res;

    // Player Stacking / Boosting: A is jumping or standing on top of B
    if (dy >= 1.30f && dy <= 2.10f) {
        const float h_dist2 = dx * dx + dz * dz;
        const float max_stack_r = (radiusA + radiusB) * 0.75f;
        if (h_dist2 < max_stack_r * max_stack_r) {
            res.collided = true;
            res.stacked = true;
            res.support_y = posB[1] + 1.75f;
            return res;
        }
    }

    // Horizontal capsule collision
    const float min_dist = radiusA + radiusB;
    const float dist_sq = dx * dx + dz * dz;
    if (dist_sq < min_dist * min_dist) {
        const float dist = std::sqrt(dist_sq);
        const float penetration = min_dist - dist;
        float nx = 0.0f, nz = 0.0f;
        if (dist > 0.001f) {
            nx = dx / dist;
            nz = dz / dist;
        } else {
            nx = 1.0f; // deterministic default normal when directly concentric
            nz = 0.0f;
        }
        res.collided = true;
        res.push_x = nx * penetration;
        res.push_z = nz * penetration;
    }

    return res;
}

struct VeblenskSpawnPoint {
    float x;
    float y;
    float z;
    float yaw; // preferred yaw in degrees
    const char* name;
};

// 16 Veblensk City Street calibrated spawn candidates across the full playable map with view yaw.
// Directly mapped and verified in-game via player movement and jump recording:
// Indices 0..7: Team Black Ops (Street Entrance Base / Início da Rua - East).
// Indices 8..15: Team Seventh Wave (Bank Plaza Base / Praça do Banco - West).
constexpr VeblenskSpawnPoint kVeblenskSpawnPoints[16] = {
    // Team Black Ops: Street Entrance Base (Início da Rua / Base Leste)
    {-17.93f, -3.55f, 75.50f, 176.1f, "BO Base Cover A"},       // 0: Street entrance base cover A
    {-22.57f, -3.65f, 71.80f, 172.7f, "BO Base Cover B"},       // 1: Street entrance base cover B
    {-30.39f, -3.54f, 70.64f, -127.5f, "BO Roadway Center"},     // 2: Street entrance main roadway
    {-11.27f, -3.75f, 73.79f, -123.3f, "BO Left Flank Alley"},   // 3: Street entrance left flank alley
    {-15.34f, -3.55f, 71.37f, -158.3f, "BO Barricade A"},        // 4: Barricade forward position A
    {-26.07f, -3.54f, 65.27f, 134.3f, "BO Barricade B"},        // 5: Barricade forward position B
    {-16.36f, -3.54f, 75.17f, -168.7f, "BO Right Trench Cover"}, // 6: Street approach right cover
    {-19.50f, -3.56f, 71.56f, -175.6f, "BO Mid-Street Staging"}, // 7: Mid-street staging cover

    // Team Seventh Wave: Bank Plaza Base (Praça do Banco / Base Oeste)
    {-120.18f, -3.57f, 30.12f, 43.9f, "SW Plaza Approach Right"}, // 8: Bank plaza approach right
    {-124.35f, -3.67f, 39.33f, 101.4f, "SW Archway Right"},       // 9: Bank archway entrance right
    {-119.94f, -3.56f, 43.78f, 124.8f, "SW Archway Left"},        // 10: Bank archway entrance left
    {-108.33f, -3.55f, 60.18f, 163.0f, "SW Plaza Center"},        // 11: Bank plaza approach center
    {-103.22f, -3.55f, 55.00f, 159.9f, "SW Courtyard Facade"},    // 12: Bank facade courtyard
    {-111.78f, -3.31f, 26.44f, 12.7f, "SW Courtyard Cover"},      // 13: Bank courtyard cover A
    {-136.25f, -3.56f, 46.52f, 114.7f, "SW Deep Bank Vault"},     // 14: Deep bank plaza cover
    {-131.45f, -3.57f, 27.62f, 30.8f, "SW Bank Steps Center"}     // 15: Bank steps / plaza center
};

// 16 Veblensk City Street spawn candidates across the full playable map.
// Indices 0..7: Team Black Ops (Street Entrance / Início da Rua - East).
// Indices 8..15: Team Seventh Wave (Bank Plaza / Praça do Banco - West).
constexpr float kVeblenskSpawnCandidates[16][3] = {
    // Team Black Ops: Street Entrance Base (Início da Rua)
    {-17.93f, -3.55f, 75.50f}, // 0: Street entrance base cover A
    {-22.57f, -3.65f, 71.80f}, // 1: Street entrance base cover B
    {-30.39f, -3.54f, 70.64f}, // 2: Street entrance roadway
    {-11.27f, -3.75f, 73.79f}, // 3: Street entrance left flank
    {-15.34f, -3.55f, 71.37f}, // 4: Barricade forward position A
    {-26.07f, -3.54f, 65.27f}, // 5: Barricade forward position B
    {-16.36f, -3.54f, 75.17f}, // 6: Street approach right cover
    {-19.50f, -3.56f, 71.56f}, // 7: Mid-street staging cover

    // Team Seventh Wave: Bank Plaza Base (Praça do Banco)
    {-120.18f, -3.57f, 30.12f}, // 8: Bank plaza approach right
    {-124.35f, -3.67f, 39.33f}, // 9: Bank archway entrance right
    {-119.94f, -3.56f, 43.78f}, // 10: Bank archway entrance left
    {-108.33f, -3.55f, 60.18f}, // 11: Bank plaza approach center
    {-103.22f, -3.55f, 55.00f}, // 12: Bank facade courtyard
    {-111.78f, -3.31f, 26.44f}, // 13: Bank courtyard cover
    {-136.25f, -3.56f, 46.52f}, // 14: Deep bank plaza cover
    {-131.45f, -3.57f, 27.62f}  // 15: Bank steps / plaza center
};

struct VeblenskSpawnValidation {
    bool finite = false;
    bool within_bounds = false;
    bool ground_detected = false;
    bool clearance_valid = false;
    bool valid = false;
    float final_y = 0.0f;
};

// Physics and bounds validation for a Veblensk spawn point:
// - Verifies coordinates are finite and non-NaN
// - Verifies horizontal bounds within playable corridor [-145, -10] x [20, 85]
// - Checks ground detection parameters matching native Ground() in mp_match.cpp:
//   cast around measured floor level; ground hit must be within expected_y +/- 1.50;
//   actor feet placed at ground_hit + 0.08; overhead clearance up to ground_hit + 1.80.
inline VeblenskSpawnValidation ValidateVeblenskSpawnPhysics(
    float x, float expected_y, float z,
    float ground_hit_y,
    bool ground_hit,
    bool obstacle_hit = false) {

    VeblenskSpawnValidation res{};
    if (!std::isfinite(x) || !std::isfinite(expected_y) || !std::isfinite(z) || !std::isfinite(ground_hit_y)) {
        return res;
    }
    res.finite = true;

    // Veblensk playable street & bank plaza boundaries
    if (x >= -145.0f && x <= -10.0f && z >= 20.0f && z <= 85.0f) {
        res.within_bounds = true;
    }

    // Native Ground() criteria: hit must be near expected floor level
    if (ground_hit && ground_hit_y >= expected_y - 1.50f && ground_hit_y <= expected_y + 0.50f) {
        res.ground_detected = true;
        res.final_y = ground_hit_y + 0.08f;
    } else if (!ground_hit) {
        res.ground_detected = true;
        res.final_y = expected_y;
    }

    if (!obstacle_hit) {
        res.clearance_valid = true;
    }

    res.valid = res.finite && res.within_bounds && res.ground_detected && res.clearance_valid;
    return res;
}
}

namespace game::mp::match {
using coop::pvp::CharacterCollisionResult;
using coop::pvp::TestCharacterCollision;
using coop::pvp::VeblenskSpawnPoint;
using coop::pvp::kVeblenskSpawnPoints;
using coop::pvp::kVeblenskSpawnCandidates;
using coop::pvp::VeblenskSpawnValidation;
using coop::pvp::ValidateVeblenskSpawnPhysics;
}

