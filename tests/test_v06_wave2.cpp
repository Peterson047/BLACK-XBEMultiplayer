#include "game/mp/modes/mp_mode_tdm.h"
#include "game/mp/modes/mp_team_pure.h"
#include "game/mp/map/mp_map_registry.h"
#include "game/mp/map/mp_cemetery_spawns.h"
#include "game/mp/map/mp_cemetery_boundary.h"
#include "game/seamless/coop_weapon_pure.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#define CHECK(cond) do { if (!(cond)) throw std::runtime_error(#cond); } while (false)

int main() {
    // 1. WPN-01 / WPN-02: Co-op partner persistent weapon sync state machine
    {
        CHECK(coop::kSeamlessCoopProtocol == 19);

        coop::PartnerWeaponSync sync;
        CHECK(!sync.NeedsSync(0, 6, 1000)); // no actor yet

        // Initial spawn with AK47 (wire id 6) -> sync needed, resolves model
        CHECK(sync.NeedsSync(0x1000, 6, 1000));
        sync.Record(0x1000, 6, 0xCAFE0006u, 1000);
        CHECK(!sync.NeedsSync(0x1000, 6, 1016)); // steady state without firing

        // Weapon switch to Pistol (wire id 1) without firing -> immediate resync
        CHECK(sync.NeedsSync(0x1000, 1, 1032));
        sync.Record(0x1000, 1, 0xCAFE0001u, 1032);
        CHECK(!sync.NeedsSync(0x1000, 1, 1048));

        // Switch to weapon with delayed/unloaded model (wire id 9) -> clears model and retries after 500 ms
        CHECK(sync.NeedsSync(0x1000, 9, 2000));
        sync.Record(0x1000, 9, 0, 2000);
        CHECK(sync.applied_model == 0);
        CHECK(!sync.NeedsSync(0x1000, 9, 2499));
        CHECK(sync.NeedsSync(0x1000, 9, 2500));
        sync.Record(0x1000, 9, 0xCAFE0009u, 2500);
        CHECK(sync.applied_model == 0xCAFE0009u);
        CHECK(!sync.NeedsSync(0x1000, 9, 3000));

        // Unarmed / unknown (weapon_id == 0) -> clears attachment and does not spin-retry
        CHECK(sync.NeedsSync(0x1000, 0, 3100));
        sync.Record(0x1000, 0, 0, 3100);
        CHECK(sync.applied_model == 0);
        CHECK(!sync.NeedsSync(0x1000, 0, 5000));

        // Revive / checkpoint / new native actor address -> forces fresh rebind even for same weapon
        sync.Record(0x1000, 6, 0xCAFE0006u, 5100);
        CHECK(sync.NeedsSync(0x2000, 6, 5116));
        sync.Record(0x2000, 6, 0xCAFE0006u, 5116);
        CHECK(!sync.NeedsSync(0x2000, 6, 5132));

        // LevelReset / session stop resets cleanly
        sync.Reset();
        CHECK(!sync.initialized && sync.actor == 0 && sync.requested_weapon == 0 && sync.applied_model == 0);
        CHECK(sync.NeedsSync(0x2000, 6, 5200));
    }

    // 2. MAP-01: Authoritative occupancy-based TDM team assignment & between-match rebalance
    {
        game::mp::TdmGameMode tdm;
        tdm.ResetTeams();

        // Dedicated server: slots 1, 2, 3 join sequentially -> must balance 0, 1, 0 regardless of slot parity!
        uint8_t active = 0;
        const uint8_t t1 = tdm.AssignTeamByOccupancy(1, active);
        active |= (1u << 1);
        const uint8_t t2 = tdm.AssignTeamByOccupancy(2, active);
        active |= (1u << 2);
        const uint8_t t3 = tdm.AssignTeamByOccupancy(3, active);
        active |= (1u << 3);

        // Slot 1 joined empty server -> Team 0 (Black Ops), proving slot parity (1 % 2 == 1) is no longer forced!
        CHECK(t1 == 0);
        CHECK(t2 == 1);
        CHECK(t3 == 0);
        CHECK(tdm.GetTeam(1) == 0 && tdm.GetTeam(2) == 1 && tdm.GetTeam(3) == 0);
        CHECK(tdm.IsTeammate(1, 3));
        CHECK(!tdm.IsTeammate(1, 2));
        CHECK(!tdm.CanDamage(1, 3)); // friendly fire off for occupancy teammates
        CHECK(tdm.CanDamage(1, 2));  // enemies can damage each other
        CHECK(!tdm.CanSpawnBlock(1, 3));
        CHECK(tdm.CanSpawnBlock(1, 2));
        CHECK(std::strcmp(tdm.GetTeamName(tdm.GetTeam(1)), "Black Ops") == 0);
        CHECK(std::strcmp(tdm.GetTeamName(tdm.GetTeam(2)), "Seventh Wave") == 0);

        // Slot 2 (Team 1) leaves mid-match -> slots 1 & 3 stay stable on Team 0 during active match,
        // then newcomer slot 4 joins Team 1 (smaller team: 0 vs 2).
        active &= static_cast<uint8_t>(~(1u << 2));
        CHECK(tdm.GetTeam(1) == 0 && tdm.GetTeam(3) == 0);
        const uint8_t t4 = tdm.AssignTeamByOccupancy(4, active);
        active |= (1u << 4);
        CHECK(t4 == 1);

        // Slot 4 leaves -> now 2v0 (slots 1, 3 both on Team 0).
        // Between-match rebalance must move one player to Team 1 so match starts 1v1!
        active &= static_cast<uint8_t>(~(1u << 4));
        CHECK(tdm.RebalanceTeams(active, 0));
        int c0 = 0, c1 = 0;
        game::mp::CountActiveTeams(active, tdm.GetTeamMask(), c0, c1);
        CHECK(c0 == 1 && c1 == 1);
        CHECK(tdm.GetTeam(1) != tdm.GetTeam(3));
        // Second call is a no-op once balanced
        CHECK(!tdm.RebalanceTeams(active, 0));

        // Client sync via ApplyTeamMask matches host identically
        game::mp::TdmGameMode client_tdm;
        client_tdm.ApplyTeamMask(tdm.GetTeamMask());
        for (uint8_t id = 0; id < 8; ++id) {
            CHECK(client_tdm.GetTeam(id) == tdm.GetTeam(id));
        }

        // Non-dedicated host (slot 0 pinned on Team 0) with 3v0 (slots 0, 2, 4 on Team 0):
        // Rebalance moves slot 4 to Team 1 and keeps pinned host slot 0 on Team 0.
        tdm.ResetTeams();
        tdm.SetTeam(0, 0);
        tdm.SetTeam(2, 0);
        tdm.SetTeam(4, 0);
        const uint8_t host_active = (1u << 0) | (1u << 2) | (1u << 4);
        CHECK(tdm.RebalanceTeams(host_active, 1u));
        CHECK(tdm.GetTeam(0) == 0);
        game::mp::CountActiveTeams(host_active, tdm.GetTeamMask(), c0, c1);
        CHECK(c0 == 2 && c1 == 1);

        // Balanced team-switch checks (CanSwitchTeam):
        // 1v0: lone player may switch to the other side (0v1)
        const uint8_t lone = (1u << 1);
        uint8_t mask = game::mp::SetTeamInMask(0, 1, 0);
        CHECK(game::mp::CanSwitchTeam(lone, mask, 1));
        CHECK(!game::mp::CanSwitchTeam(lone, mask, 2)); // inactive slot cannot switch

        // 1v1: neither player may switch (would become 0v2 / 2v0)
        const uint8_t one_vs_one = (1u << 1) | (1u << 2);
        mask = game::mp::SetTeamInMask(game::mp::SetTeamInMask(0, 1, 0), 2, 1);
        CHECK(!game::mp::CanSwitchTeam(one_vs_one, mask, 1));
        CHECK(!game::mp::CanSwitchTeam(one_vs_one, mask, 2));

        // 2v1: larger side (Team 0: slots 1, 3) may switch -> 1v2; smaller side (Team 1: slot 2) blocked
        const uint8_t two_vs_one = (1u << 1) | (1u << 2) | (1u << 3);
        mask = game::mp::SetTeamInMask(mask, 3, 0);
        CHECK(game::mp::CanSwitchTeam(two_vs_one, mask, 1));
        CHECK(game::mp::CanSwitchTeam(two_vs_one, mask, 3));
        CHECK(!game::mp::CanSwitchTeam(two_vs_one, mask, 2));

        // 2v2: blocked on both sides (would become 1v3 / 3v1)
        const uint8_t two_vs_two = two_vs_one | (1u << 4);
        mask = game::mp::SetTeamInMask(mask, 4, 1);
        CHECK(!game::mp::CanSwitchTeam(two_vs_two, mask, 1));
        CHECK(!game::mp::CanSwitchTeam(two_vs_two, mask, 4));

        // 3v1: larger side may switch to equalize (2v2); smaller side blocked
        mask = game::mp::SetTeamInMask(mask, 4, 0);
        CHECK(game::mp::CanSwitchTeam(two_vs_two, mask, 1));
        CHECK(!game::mp::CanSwitchTeam(two_vs_two, mask, 2));

        // 4v4: full teams blocked on both sides
        const uint8_t full = 0xFFu;
        const uint8_t even_full = 0xAAu;
        CHECK(!game::mp::CanSwitchTeam(full, even_full, 0));
        CHECK(!game::mp::CanSwitchTeam(full, even_full, 1));
    }

    // 3. MAP-02: Naszran Cemetery (Map ID 2, Native Level 5) spawn physics, separation & boundary contract
    {
        auto& reg = game::mp::map::MapRegistry::Get();
        const auto* veb = reg.Find(1);
        const auto* cem = reg.Find(2);
        CHECK(veb != nullptr && cem != nullptr);
        CHECK(cem->id == 2 && cem->native_level_index == 5);
        CHECK(std::strcmp(cem->name, "Naszran Cemetery") == 0);

        const auto bo = cem->SpawnFor(0);
        const auto sw = cem->SpawnFor(1);
        CHECK(bo.size() == 11);
        CHECK(sw.size() == 8);
        CHECK(cem->SpawnFor(2).empty());

        // Every Cemetery spawn must be finite, within MapDef bounds_min/max and abyss_y_min/max,
        // have a valid yaw in [-180, 180], and maintain >= 3.0m intra-team separation.
        auto check_team_spawns = [&](std::span<const game::mp::map::SpawnPoint> pts) {
            for (size_t i = 0; i < pts.size(); ++i) {
                const auto& p = pts[i];
                CHECK(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::isfinite(p.yaw));
                CHECK(p.x >= cem->bounds_min[0] && p.x <= cem->bounds_max[0]);
                CHECK(p.z >= cem->bounds_min[1] && p.z <= cem->bounds_max[1]);
                CHECK(p.y > cem->abyss_y_min && p.y < cem->abyss_y_max);
                CHECK(p.yaw >= -180.0f && p.yaw <= 180.0f);
                CHECK(p.name != nullptr && p.name[0] != '\0');
                CHECK(cem->InsideArena(p.x, p.z));
                for (size_t j = i + 1; j < pts.size(); ++j) {
                    const float dx = p.x - pts[j].x;
                    const float dz = p.z - pts[j].z;
                    const float dist = std::sqrt(dx * dx + dz * dz);
                    CHECK(dist >= 3.0f); // no overlapping spawns
                }
            }
        };
        check_team_spawns(bo);
        check_team_spawns(sw);

        // Cross-base separation: every Black Ops spawn must be >= 180m from every Seventh Wave spawn
        float min_cross_dist = 1e9f;
        for (const auto& a : bo) {
            for (const auto& b : sw) {
                const float dx = a.x - b.x;
                const float dz = a.z - b.z;
                const float dist = std::sqrt(dx * dx + dz * dz);
                if (dist < min_cross_dist) min_cross_dist = dist;
            }
        }
        CHECK(min_cross_dist >= 180.0f);

        // Default CemeteryBoundary() is intentionally empty (native level 5 geometry walls bound the arena);
        // verify MapDef::InsideArena polygon even-odd ray-casting works both when empty and with a polygon.
        CHECK(cem->boundary.empty());
        CHECK(cem->InsideArena(0.0f, 0.0f));
        constexpr game::mp::map::BoundaryPoint test_poly[] = {
            {-40.0f, -325.0f},
            {110.0f, -325.0f},
            {110.0f, -25.0f},
            {-40.0f, -25.0f},
        };
        game::mp::map::MapDef poly_map = *cem;
        poly_map.boundary = test_poly;
        for (const auto& a : bo) CHECK(poly_map.InsideArena(a.x, a.z));
        for (const auto& b : sw) CHECK(poly_map.InsideArena(b.x, b.z));
        CHECK(!poly_map.InsideArena(-50.0f, -100.0f));
        CHECK(!poly_map.InsideArena(120.0f, -100.0f));
        CHECK(!poly_map.InsideArena(20.0f, -10.0f));
        CHECK(!poly_map.InsideArena(20.0f, -340.0f));
    }

    std::puts("v0.6 Wave 2: co-op partner weapon sync, occupancy TDM teams and MAP-02 Cemetery passed");
    return 0;
}
