#include "mp_match_pure.h"
#include "mp_health_regen.h"
#include "net/coop_protocol.h"
#include "mp_death_camera_pure.h"
#include "mp_match_state.h"
#include "mp_loadout_pure.h"
#include "mp_weapon_bank_pure.h"
#include <array>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>
#ifdef BLACK_ISO_INTEGRATED_TEST
#include "mp_adapter.h"
#include "mp_match.h"
#include "mp_weapon.h"
#include "game/mp/server/mp_server.h"
#include "game/mp/audio/mp_voice_manager.h"
#include "sound/spatial.h"
#include "net/network.h"
#endif
using namespace game::coop::pvp;
#define CHECK(x) do {if(!(x))throw std::runtime_error(std::string(#x) + " at line " + std::to_string(__LINE__));}while(false)

#ifdef BLACK_ISO_INTEGRATED_TEST
namespace sound { extern VoiceMixCallback g_test_voice_callback; }
void RunIsoIntegratedTests();
#endif

int main(){
    CHECK(EquippedShotMatches(6,6));
    CHECK(!EquippedShotMatches(6,15)); // old loadout cannot override current pistol
    CHECK(!EquippedShotMatches(0,6));CHECK(!EquippedShotMatches(6,0));
    CHECK(net::coop::ReadyModeTag(net::coop::GameMode::PvpArena)==0x8C);
    CHECK(net::coop::ReadyModeTag(net::coop::GameMode::PvpArena)!=0x8B);
    {
        std::array<float,16> camera{1,0,0,0,0,1,0,0,0,0,1,0,4,2,7,1};
        CHECK(DeathCameraPose(camera,.24f,0)==camera);
        const auto middle=DeathCameraPose(camera,.24f,.4f);
        CHECK(middle[13]>.24f&&middle[13]<2.f);
        const auto end=DeathCameraPose(camera,.24f,1.f);
        CHECK(end==DeathCameraPose(camera,.24f,5.f));
        CHECK(std::abs(end[13]-.24f)<1e-5f&&end[12]==4&&end[14]==7);
        for(int a=0;a<3;++a)for(int b=0;b<3;++b){
            float dot=0;for(int k=0;k<3;++k)dot+=end[a*4+k]*end[b*4+k];
            CHECK(std::abs(dot-(a==b?1.f:0.f))<1e-5f);
        }
        CHECK(DeathCameraPose(camera,3.f,1.f)[13]==2.f); // never rise at death
    }
    {
        std::array<uint8_t,1024> bytes{};
        auto put=[&](size_t at,uint32_t value){std::memcpy(bytes.data()+at,&value,4);};
        put(0,512);put(4,128);
        for(size_t root:{128u,512u}){put(root+8,1);put(root+12,16);put(root+16,1);put(root+24,128);}
        CHECK(game::coop::ValidWeaponBank(bytes));
        put(4,129);CHECK(!game::coop::ValidWeaponBank(bytes));put(4,128);
        put(128+8,129);CHECK(!game::coop::ValidWeaponBank(bytes));put(128+8,1);
        put(128+12,1024);CHECK(!game::coop::ValidWeaponBank(bytes));put(128+12,16);
        put(128+24,1024);CHECK(!game::coop::ValidWeaponBank(bytes));put(128+24,128);
        put(128+16,0);CHECK(!game::coop::ValidWeaponBank(bytes));
        CHECK(!game::coop::ValidWeaponBank(std::span<const uint8_t>(bytes.data(),127)));
        put(0,896);put(896+8,1);put(896+12,16);put(896+16,1);put(896+24,16);
        CHECK(!game::coop::ValidWeaponBank(std::span<const uint8_t>(bytes.data(),960)));
    }

    {
        unsigned counts[3]{};
        for(const auto& weapon:kLoadoutWeapons){
            CHECK(LoadoutWeaponOf(weapon.id)==&weapon);
            CHECK(unsigned(weapon.category)<3);++counts[unsigned(weapon.category)];
            for(const auto& other:kLoadoutWeapons)if(&weapon!=&other)CHECK(weapon.id!=other.id);
        }
        CHECK(counts[0]==3&&counts[1]==4&&counts[2]==4);
        for(uint32_t excluded:{2u,7u,8u,11u,14u,17u})CHECK(!LoadoutWeaponOf(excluded));
    }
    {
        SpawnArmoryWindow window;window.Reset(1000);
        CHECK(window.CanOpen(1000));CHECK(window.Remaining(1000)==5000);
        CHECK(window.Open(5999));CHECK(!window.CanOpen(6000));
        CHECK(window.CanSelect()); // deadline limits opening, not an already-open selection
        window.Close();CHECK(!window.Open(6000));CHECK(!window.CanSelect());
        window.Reset(10000);CHECK(window.Open(10001));window.Move();
        CHECK(!window.open&&!window.CanSelect()&&!window.CanOpen(10002));
        window.Reset(20000);CHECK(!window.moved&&window.Open(20000));
        SpawnLoadout equipped;equipped.Reset(1);CHECK(equipped.Select(1,1,1));CHECK(equipped.Confirm(1,1,1));
        CHECK(!equipped.Select(1,2,10)); // replacement needs an authorized open window
        CHECK(equipped.Select(1,2,10,true));CHECK(equipped.ready&&equipped.confirmed_request==1);
        CHECK(!equipped.Confirm(1,1,1));CHECK(equipped.Confirm(1,2,10));CHECK(equipped.confirmed_request==2);
    }

    {
        SpawnLoadout loadout;
        CHECK(!loadout.Select(1,1,1));
        loadout.Reset(7);
        CHECK(!loadout.Select(6,1,1));CHECK(!loadout.Select(7,0,1));
        CHECK(!loadout.Select(7,1,7)); // explosives and unknown entries stay off menu
        CHECK(loadout.Select(7,1,6));CHECK(!loadout.ready);
        CHECK(!loadout.Confirm(6,1,6));CHECK(!loadout.Confirm(7,1,1));
        CHECK(!loadout.Select(7,1,1));
        CHECK(loadout.Select(7,2,1)); // retry while loading supersedes prior choice
        CHECK(!loadout.Confirm(7,1,6));CHECK(!loadout.Confirm(7,1,1));
        CHECK(loadout.Confirm(7,2,1));CHECK(loadout.ready);
        CHECK(!loadout.Select(7,3,6)); // no new choice after this life enters combat
        loadout.Reset(8);CHECK(!loadout.ready);
        CHECK(!loadout.Confirm(7,2,1));CHECK(loadout.Select(8,1,6));
        CHECK(loadout.Confirm(8,1,6));
    }

    {
        ShotSequence shots;
        CHECK(!shots.Consume(0));CHECK(shots.last==0);
        CHECK(shots.Consume(1));CHECK(!shots.Consume(1));
        CHECK(shots.Consume(3));CHECK(!shots.Consume(2));
        CHECK(!shots.Consume(3)); // duplicates stay refused regardless of elapsed time
        CHECK(shots.Consume(4)); // lost sequence does not block later shots
        shots={};CHECK(shots.Consume(1)); // new life: caller reset after generation checks
        shots.last=0xfffffffeu;
        CHECK(shots.Consume(0xffffffffu));CHECK(!shots.Consume(0));
        CHECK(shots.Consume(1));CHECK(!shots.Consume(0xffffffffu));
        CHECK(!shots.Consume(0x80000001u)); // ambiguous half-range jump
        CHECK(shots.last==1);
    }

    float eye[3]={0,1,0},dir[3]={0,0,1},a[3]={0,0,10},b[3]={0,2,10},range=0;
    CHECK(RayCapsule(eye,dir,a,b,0.2f,50,&range));CHECK(std::abs(range-9.8f)<0.001f);
    eye[0]=0.21f;CHECK(!RayCapsule(eye,dir,a,b,0.2f,50,&range));eye[0]=0;
    CHECK(!RayCapsule(eye,dir,a,b,0.2f,9,&range));
    float parallel[3]={0,1,0},below[3]={0,-2,10};
    CHECK(RayCapsule(below,parallel,a,b,0.2f,10,&range));CHECK(std::abs(range-1.8f)<0.001f);
    float inside[3]={0,1,10};CHECK(RayCapsule(inside,dir,a,b,0.2f,10,&range)&&range==0);
    dir[2]=2;CHECK(!RayCapsule(eye,dir,a,b,0.2f,50,&range));
    dir[2]=std::numeric_limits<float>::quiet_NaN();CHECK(!RayCapsule(eye,dir,a,b,0.2f,50,&range));dir[2]=1;
    float bones[25][3];for(auto& p:bones){p[0]=100;p[1]=0;p[2]=10;}
    auto at=[&](int id,float x,float y){bones[id][0]=x;bones[id][1]=y;};
    at(1,0,.65f);at(5,0,.9f);at(11,0,1.2f);at(14,0,1.35f);at(15,0,1.5f);at(18,0,1.6f);
    at(19,-.25f,1.2f);at(21,-.5f,1.2f);at(23,-.7f,1.2f);
    at(20,.25f,1.2f);at(22,.5f,1.2f);at(24,.7f,1.2f);
    at(3,-.15f,.65f);at(6,-.15f,.3f);at(9,-.15f,0);at(12,-.15f,0);
    at(4,.15f,.65f);at(7,.15f,.3f);at(10,.15f,0);at(13,.15f,0);
    eye[1]=1.55f;CHECK(RayBones(eye,dir,bones,50,&range)==HitRegion::Head);
    eye[1]=1.77f;CHECK(RayBones(eye,dir,bones,50,&range)==HitRegion::Head); // helmet crown above locator
    eye[1]=1.82f;CHECK(RayBones(eye,dir,bones,50,&range)==HitRegion::None); // bounded crown coverage
    float head_a[3],head_b[3];HitVolumeSegment(kHitVolumes[0],bones,head_a,head_b);
    CHECK(std::abs(head_b[1]-1.68f)<.0001f&&head_a[1]==1.5f);
    HitVolumeSegment(kHitVolumes[1],bones,head_a,head_b);CHECK(head_b[1]==1.5f); // neck unchanged
    const float old_end[3]={bones[18][0],bones[18][1],bones[18][2]};
    bones[18][0]=.1f;bones[18][1]=1.5f; // tilted skull axis: extension follows it, not world up
    eye[0]=.27f;eye[1]=1.5f;CHECK(RayBones(eye,dir,bones,50,&range)==HitRegion::Head);
    for(int k=0;k<3;++k)bones[18][k]=old_end[k];eye[0]=0;
    eye[1]=1;CHECK(RayBones(eye,dir,bones,50,&range)==HitRegion::Torso);
    eye[0]=.5f;eye[1]=1.2f;CHECK(RayBones(eye,dir,bones,50,&range)==HitRegion::Arm);
    eye[0]=-.15f;eye[1]=.25f;CHECK(RayBones(eye,dir,bones,50,&range)==HitRegion::Leg);
    eye[0]=0;CHECK(RayBones(eye,dir,bones,50,&range)==HitRegion::None); // between legs
    eye[1]=1.9f;CHECK(RayBones(eye,dir,bones,50,&range)==HitRegion::None); // above skull
    { // a forearm held across the chest: the shot through it into the torso is the torso's
        float held[25][3];std::memcpy(held,bones,sizeof held);
        held[21][0]=-.2f;held[21][1]=1.05f;held[21][2]=9.75f;held[23][0]=.2f;held[23][1]=1.05f;held[23][2]=9.75f;
        float chest[3]={0,1.05f,0};CHECK(RayBones(chest,dir,held,50,&range)==HitRegion::Torso);
        held[21][2]=held[23][2]=9.0f; // an arm far in front of the body is still an arm
        CHECK(RayBones(chest,dir,held,50,&range)==HitRegion::Arm);
    }
    for(auto& p:bones)p[1]-=.4f;
    eye[1]=1.55f;CHECK(RayBones(eye,dir,bones,50,&range)==HitRegion::None); // old standing head
    eye[1]=1.37f;CHECK(RayBones(eye,dir,bones,50,&range)==HitRegion::Head); // crouched crown
    eye[1]=1.15f;CHECK(RayBones(eye,dir,bones,50,&range)==HitRegion::Head);
    CHECK(RegionDamage(HitRegion::Head)==2&&RegionDamage(HitRegion::Torso)==1&&RegionDamage(HitRegion::Arm)==.75f);
    uint32_t seed=42,copy=42,seen=0;CHECK(ChooseSpawn(0,seed)==-1);
    for(int i=0;i<1000;++i){int x=ChooseSpawn(0x25,seed),y=ChooseSpawn(0x25,copy);CHECK(x==y);CHECK(x==0||x==2||x==5);seen|=1u<<x;}
    CHECK(seen==0x25);CHECK(ChooseSpawn(1u<<31,seed)==31);
    MatchState wire;wire.id=1;wire.revision=1;
    CHECK(ValidMatchState(wire));wire.version=0;CHECK(!ValidMatchState(wire));wire.version=1;
    wire.phase=uint32_t(MatchPhase::Finished);CHECK(!ValidMatchState(wire));
    wire.end=uint32_t(MatchEnd::TimeLimit);CHECK(ValidMatchState(wire));
    wire.ready=256;CHECK(!ValidMatchState(wire));wire.ready=255;
    wire.result_wait_ms=10001;CHECK(!ValidMatchState(wire));
    Match match;
    MatchRules rules; rules.frag_limit=2; rules.duration_ms=10000; rules.countdown_ms=3000;
    CHECK(match.Begin(1,100,rules)); CHECK(match.Phase()==MatchPhase::Countdown);
    CHECK(match.RemainingMs()==3000); CHECK(!match.Begin(2,100,rules));
    CHECK(!match.Eliminate(1,0,1,1,3099)); // countdown does not score
    CHECK(match.Eliminate(1,0,1,1,3100)); CHECK(match.Scores()[0].frags==1);
    CHECK(!match.Eliminate(1,0,1,1,3200)); // retransmission of the same death
    CHECK(!match.Eliminate(2,0,1,2,3300)); // another match
    CHECK(!match.Eliminate(1,0,1,2,3000)); // stale host time
    CHECK(match.Eliminate(1,1,1,2,3400)); CHECK(match.Scores()[1].frags==-1);
    CHECK(match.Eliminate(1,0,1,3,3500));
    CHECK(match.End()==MatchEnd::FragLimit&&match.Winner()==0);
    CHECK(!match.Eliminate(1,1,0,1,3600)); CHECK(!match.Abandon(1,3600));
    CHECK(!match.Begin(1,4000,rules)); CHECK(match.Begin(2,4000,rules));
    CHECK(match.Scores()[0].frags==0&&match.Scores()[1].deaths==0);
    CHECK(!match.Eliminate(1,0,1,4,7000)); // previous match after restart
    CHECK(match.Eliminate(2,1,0,1,7000));
    CHECK(!match.Eliminate(2,0,1,1,17000)); // deadline precedes this kill
    CHECK(match.End()==MatchEnd::TimeLimit&&match.Winner()==1);
    CHECK(match.Begin(3,18000,rules)); match.Tick(31000);
    CHECK(match.End()==MatchEnd::TimeLimit&&match.Winner()==-1); // tie
    CHECK(match.Begin(4,32000,rules)); CHECK(match.Abandon(4,32001));
    CHECK(match.End()==MatchEnd::Abandoned&&match.Winner()==-1);
    rules.frag_limit=0; CHECK(!match.Begin(5,40000,rules));
    rules.frag_limit=2; rules.countdown_ms=0;
    CHECK(!match.Begin(5,std::numeric_limits<uint64_t>::max(),rules));
    CHECK(match.Begin(5,40000,rules)); CHECK(match.Phase()==MatchPhase::Playing);
    match.Tick(50000); CHECK(match.RemainingMs()==0);
    {
        Match tdm_match;
        MatchRules tdm_rules;
        tdm_rules.frag_limit = 50;
        tdm_rules.duration_ms = 10000;
        tdm_rules.countdown_ms = 1000;
        tdm_rules.suicide_penalty = false;
        CHECK(tdm_match.Begin(6, 60000, tdm_rules));
        tdm_match.Tick(61000);
        CHECK(tdm_match.Phase() == MatchPhase::Playing);
        CHECK(tdm_match.Eliminate(6, 0, 1, 1, 62000));
        CHECK(tdm_match.Scores()[0].frags == 1);
        CHECK(tdm_match.Scores()[1].deaths == 1);
        CHECK(tdm_match.Eliminate(6, 1, 1, 2, 63000));
        CHECK(tdm_match.Scores()[1].frags == 0);
        CHECK(tdm_match.Scores()[1].deaths == 2);
    }
    {
        const float posA[3] = {10.0f, 0.0f, 10.0f};
        const float posB[3] = {10.4f, 0.0f, 10.0f}; // 0.40m apart (inside 0.80m diameter)

        // 1. Respawn / Spawn protection: ghosting / noclip
        auto res_ghost_A = TestCharacterCollision(posA, true, posB, false);
        CHECK(!res_ghost_A.collided);
        CHECK(!res_ghost_A.stacked);

        auto res_ghost_B = TestCharacterCollision(posA, false, posB, true);
        CHECK(!res_ghost_B.collided);

        auto res_ghost_both = TestCharacterCollision(posA, true, posB, true);
        CHECK(!res_ghost_both.collided);

        // 2. Solid collision when both unprotected
        auto res_solid = TestCharacterCollision(posA, false, posB, false);
        CHECK(res_solid.collided);
        CHECK(!res_solid.stacked);
        // penetration = 0.80 - 0.40 = 0.40m
        // posA is to the left (-X relative to posB): dx = -0.40, nx = -1.0, push_x = -0.40
        CHECK(std::abs(res_solid.push_x - (-0.40f)) < 1e-4f);
        CHECK(std::abs(res_solid.push_z) < 1e-4f);

        // 3. Beyond collision radius
        const float posFar[3] = {11.0f, 0.0f, 10.0f}; // 1.0m apart (> 0.80m)
        auto res_far = TestCharacterCollision(posA, false, posFar, false);
        CHECK(!res_far.collided);

        // 4. Player stacking / boosting (A stands on top of B)
        const float posStack[3] = {10.1f, 1.60f, 10.0f}; // dy = 1.60m, within head boost range [1.30m, 2.10m]
        auto res_stack = TestCharacterCollision(posStack, false, posA, false);
        CHECK(res_stack.collided);
        CHECK(res_stack.stacked);
        CHECK(std::abs(res_stack.support_y - 1.75f) < 1e-4f);

        // 5. Vertical separation beyond height limit (different floors)
        const float posAbove[3] = {10.0f, 3.0f, 10.0f};
        auto res_above = TestCharacterCollision(posAbove, false, posA, false);
        CHECK(!res_above.collided);
    }
    {
        // 6. Automated physics and boundaries validation for 16 Veblensk City Street spawn points
        CHECK(std::size(kVeblenskSpawnCandidates) == 16);

        // Ground level measured in Veblensk map: y ~ -3.63m (feet y ~ -3.55m)
        constexpr float kVeblenskGroundHitY = -3.63f;

        for (size_t i = 0; i < 16; ++i) {
            const float x = kVeblenskSpawnCandidates[i][0];
            const float expected_y = kVeblenskSpawnCandidates[i][1];
            const float z = kVeblenskSpawnCandidates[i][2];

            // A. Coordinate finiteness and non-NaN check
            CHECK(std::isfinite(x));
            CHECK(std::isfinite(expected_y));
            CHECK(std::isfinite(z));
            CHECK(!std::isnan(x));
            CHECK(!std::isnan(expected_y));
            CHECK(!std::isnan(z));

            // B. Boundaries of the playable map corridor in Veblensk
            // Full map X range: street entrance (-11m) down to deep bank plaza (-137m)
            CHECK(x >= -145.0f && x <= -10.0f);
            // Full map Z corridor: roadway and plaza width
            CHECK(z >= 20.0f && z <= 85.0f);

            if (i < 8) {
                // Team Black Ops (Street Entrance Base: East side)
                CHECK(x >= -35.0f && x <= -10.0f);
                CHECK(z >= 60.0f && z <= 80.0f);
            } else {
                // Team Seventh Wave (Bank Plaza Base: West side)
                CHECK(x >= -140.0f && x <= -100.0f);
                CHECK(z >= 20.0f && z <= 65.0f);
            }

            // C. Physics rules validation (simulated Ground() raycast)
            const auto val = ValidateVeblenskSpawnPhysics(x, expected_y, z, kVeblenskGroundHitY, true, false);
            CHECK(val.finite);
            CHECK(val.within_bounds);
            CHECK(val.ground_detected);
            CHECK(val.clearance_valid);
            CHECK(val.valid);
            // Resulting feet height must be ground_hit + 0.08m
            CHECK(std::abs(val.final_y - (kVeblenskGroundHitY + 0.08f)) < 1e-4f);
            // Feet height within valid native limits [-35.0f, 2.08f]
            CHECK(val.final_y > -35.0f && val.final_y < 2.08f);

            // D. Physics failure modes verification
            // Fall outside floor range (e.g. into the abyss: y = -45m) must fail ground detection
            const auto val_abyss = ValidateVeblenskSpawnPhysics(x, expected_y, z, -45.0f, true, false);
            CHECK(!val_abyss.ground_detected && !val_abyss.valid);

            // Sky / roof clipping (e.g. y = +15m) must fail ground detection (never spawn on roof)
            const auto val_sky = ValidateVeblenskSpawnPhysics(x, expected_y, z, 15.0f, true, false);
            CHECK(!val_sky.ground_detected && !val_sky.valid);

            // Missing ground collision (raycast hit nothing) must fallback to expected_y
            const auto val_no_hit = ValidateVeblenskSpawnPhysics(x, expected_y, z, kVeblenskGroundHitY, false, false);
            CHECK(val_no_hit.valid && val_no_hit.final_y == expected_y);

            // Overhead obstacle (e.g. ceiling or debris blocking 1.8m cylinder) must fail clearance
            const auto val_blocked = ValidateVeblenskSpawnPhysics(x, expected_y, z, kVeblenskGroundHitY, true, true);
            CHECK(val_blocked.ground_detected && !val_blocked.clearance_valid && !val_blocked.valid);
        }

        // E. Minimum distance between opposing team bases (tactical spawn separation >= 30m)
        for (size_t b = 0; b < 8; ++b) {
            for (size_t w = 8; w < 16; ++w) {
                const float dx = kVeblenskSpawnCandidates[b][0] - kVeblenskSpawnCandidates[w][0];
                const float dz = kVeblenskSpawnCandidates[b][2] - kVeblenskSpawnCandidates[w][2];
                const float dist = std::sqrt(dx * dx + dz * dz);
                CHECK(dist >= 30.0f);
            }
        }

        // F. Minimum intra-team dispersion (prevent concentric/overlapping spawns >= 1.5m)
        for (size_t team_start : {0u, 8u}) {
            for (size_t i = team_start; i < team_start + 8; ++i) {
                for (size_t j = i + 1; j < team_start + 8; ++j) {
                    const float dx = kVeblenskSpawnCandidates[i][0] - kVeblenskSpawnCandidates[j][0];
                    const float dz = kVeblenskSpawnCandidates[i][2] - kVeblenskSpawnCandidates[j][2];
                    const float dist = std::sqrt(dx * dx + dz * dz);
                    CHECK(dist >= 1.5f);
                }
            }
        }

        // G. Selection mask routing with ChooseSpawn
        uint32_t seed = 12345;
        // Team 0 (Black Ops): mask 0x00FF
        for (int k = 0; k < 100; ++k) {
            int selected = ChooseSpawn(0x00FF, seed);
            CHECK(selected >= 0 && selected < 8);
        }
        // Team 1 (Seventh Wave): mask 0xFF00
        for (int k = 0; k < 100; ++k) {
            int selected = ChooseSpawn(0xFF00, seed);
            CHECK(selected >= 8 && selected < 16);
        }
    }
    {
        // HIT-01 Regression A: 2-slot grant synchronization across rematch & 3rd-gun Armory purchase
        GrantedWeaponSlots slots;
        CHECK(slots.Contains(1));
        CHECK(!slots.Contains(6));
        slots.Equip(6, 1); // Armory: Pistol (1) + AK47 (6)
        CHECK(slots.Contains(1) && slots.Contains(6));
        CHECK(!slots.Contains(5));

        // Rematch (PrepareMatch): server resets to Pistol only (matching ArenaStartingKit retiring slot 1)
        slots.ResetForMatch();
        CHECK(slots.Contains(1));
        CHECK(!slots.Contains(6));

        // Buying a 3rd gun (16 = MP5) while holding AK47 (6): AK47 remains granted, retired Pistol (1) & unbought (5) rejected
        slots.Equip(6, 1);
        slots.Equip(16, 6);
        CHECK(slots.Contains(6) && slots.Contains(16));
        CHECK(!slots.Contains(1));
        CHECK(!slots.Contains(5));

        // Security guard: forged kept_hint (5 = unbought G36C) is ignored; server keeps kStarting (1)
        slots.ResetForMatch();
        slots.Equip(6, 1);
        slots.Equip(16, 5);
        CHECK(slots.Contains(1) && slots.Contains(16));
        CHECK(!slots.Contains(5));

        // HIT-01 Regression B2: Reliable equipped weapon overrides lagging 30 Hz StateUpdate without loosening mismatches
        CHECK(EquippedShotMatches(6, ResolveRemoteEquippedWeapon(6, 1)));
        CHECK(!EquippedShotMatches(6, ResolveRemoteEquippedWeapon(1, 6)));
        CHECK(EquippedShotMatches(6, ResolveRemoteEquippedWeapon(0, 6)));
        CHECK(!EquippedShotMatches(6, ResolveRemoteEquippedWeapon(0, 0)));

        // HIT-01 Regression C: ShotCadenceBucket non-poisoning under burst & sub-interval retries
        ShotCadenceBucket bucket;
        constexpr uint32_t kAkIntervalMs = 75;
        for (int i = 0; i < 4; ++i) CHECK(bucket.Consume(10000, kAkIntervalMs));
        CHECK(!bucket.Consume(10000, kAkIntervalMs)); // 5th shot in same frame rejected
        CHECK(bucket.last_shot_ms == 10000);
        CHECK(!bucket.Consume(10025, kAkIntervalMs)); // early retry does not poison last_shot_ms
        CHECK(!bucket.Consume(10050, kAkIntervalMs));
        CHECK(bucket.last_shot_ms == 10000);
        CHECK(bucket.Consume(10075, kAkIntervalMs));  // exact next interval recovers cleanly
        CHECK(bucket.last_shot_ms == 10075);

        // Downstream rejection before Consume leaves cadence untouched for the very next valid frame
        if (EquippedShotMatches(6, ResolveRemoteEquippedWeapon(1, 1))) {
            CHECK(false);
        }
        CHECK(bucket.last_shot_ms == 10075);
        CHECK(bucket.Consume(10150, kAkIntervalMs));
    }
    {
        // ISO-01 Pure Invariants: mode tags stay distinct and HealthRegen resets cleanly across mode switches
        CHECK(net::coop::ReadyModeTag(net::coop::GameMode::Coop) == 0);
        CHECK(net::coop::ReadyModeTag(net::coop::GameMode::Tdm) != net::coop::ReadyModeTag(net::coop::GameMode::Coop));
        CHECK(!net::coop::ReadyModeMatches(net::coop::GameMode::Coop,
            uint16_t(net::coop::ReadyModeTag(net::coop::GameMode::Tdm) << net::coop::kReadyModeShift)));

        game::mp::match::HealthRegen regen;
        regen.Reset(1000);
        // Advance to exact 5000ms delay boundary (no heal yet), then heal, then simulate mode teardown + reset at t=7000
        CHECK(regen.Advance(6000, 60.0f, true) == 60.0f);
        CHECK(regen.Advance(6250, 60.0f, true) > 60.0f);
        regen.Reset(7000);
        // Immediately after reset, ineligible/co-op ticks or pre-delay TDM ticks must NOT heal
        CHECK(regen.Advance(7250, 60.0f, false) == 60.0f);
        CHECK(regen.Advance(11999, 60.0f, true) == 60.0f);
    }
#ifdef BLACK_ISO_INTEGRATED_TEST
    RunIsoIntegratedTests();
#endif
    std::puts("coop pvp decisions, Veblensk 16-point spawn physics, and match lifecycle passed");
}

#ifdef BLACK_ISO_INTEGRATED_TEST
void RunIsoIntegratedTests() {
    using game::coop::Adapter;
    using namespace game::mp;

    // 1. Adapter::Enable(Coop) after TDM without BLACK_TDM_MODE env var poisoning
    Adapter::Get().Enable(net::coop::GameMode::Tdm);
    CHECK(Adapter::Get().IsEnabled());
    CHECK(Adapter::Get().Session().GetGameMode() == net::coop::GameMode::Tdm);
    CHECK(std::getenv("BLACK_TDM_MODE") == nullptr);

    Adapter::Get().Disable();
    CHECK(!Adapter::Get().IsEnabled());
    CHECK(Adapter::Get().Session().GetGameMode() == net::coop::GameMode::Coop);

    Adapter::Get().Enable(net::coop::GameMode::Coop);
    CHECK(Adapter::Get().IsEnabled());
    CHECK(Adapter::Get().Session().GetGameMode() == net::coop::GameMode::Coop);
    CHECK(!game::coop::pvp::Enabled());
    Adapter::Get().Disable();

    // 2. Full pvp::Reset() clears health regen, killfeed, match state, views, and grenade queue
    match::SetHealthRegeneration(true);
    CHECK(match::HealthRegenerationEnabled());
    match::RecordKill(0, 1, 6, true, 1);
    CHECK(!match::KillFeedSnapshot().empty());
    match::RequestSlay(1);
    match::RequestHostResetMatch();
    match::Reset();
    CHECK(!match::HealthRegenerationEnabled());
    CHECK(match::KillFeedSnapshot().empty());
    CHECK(match::MatchStatus().id == 0);
    CHECK(match::MatchStatus().phase == 0);
    CHECK(match::LocalShotCount() == 0);
    CHECK(!match::EnemyLineOfSight());
    CHECK(!match::EnemyVisible(1));
    CHECK(match::LoadoutStage() == 0);
    CHECK(match::Generation(0) == 0);
    CHECK(match::Health(0) == 100.0f);
    CHECK(match::Kills(0) == 0);
    CHECK(match::Deaths(1) == 0);
    CHECK(match::TakeGrenadeThrower() == 0xFF);

    // 3. VoiceManager Initialize / Shutdown round-trip is repeatable and removes mix callback
    auto& vm = audio::VoiceManager::Get();
    CHECK(vm.Initialize());
    CHECK(sound::g_test_voice_callback == &audio::VoiceManager::MixCallback);
    vm.Shutdown();
    CHECK(sound::g_test_voice_callback == nullptr);
    CHECK(vm.Initialize());
    CHECK(sound::g_test_voice_callback == &audio::VoiceManager::MixCallback);
    vm.Shutdown();
    CHECK(sound::g_test_voice_callback == nullptr);

    // 4. mp::server::Stop() halts Active() and Tick() cleanly
    server::Start("");
    CHECK(server::Active());
    server::Stop();
    CHECK(!server::Active());
    CHECK(server::NextMap() == 0);
    server::Tick(); // must be a safe no-op when stopped

    std::puts("ISO-01 integrated runtime teardown tests passed");
}
#endif
