#pragma once

#include <cstdint>
#include "net/coop_protocol.h"
#include "mp_match_state.h"
#include "mp_killfeed_pure.h"

namespace game::mp::match {
// Experimental two-player arena. Engine state is owned by the engine thread.
// The session mode is host-owned and arrives before the guest loads the map.
bool Enabled();
bool IsTdm();
const char* TeamName(uint8_t player);
bool BlockCampaignSpawn(const char* kind, uint32_t object);
// Engine thread, after the world update. Reports survivors; never edits pools.
void AuditFrame();
void Frame();
void LocalShot(uint32_t player, uint32_t definition);
uint32_t LocalShotCount(); // engine thread, canonical local pose recoil
void LocalMelee(); // any thread: the melee key went down; the engine thread sends the swing
bool Queue(const net::coop::Event& event);
float Health(uint8_t player);
// Server setting, default off. Applied by the host only; campaign co-op is
// unaffected. Safe to request from the local server console thread.
void SetHealthRegeneration(bool enabled);
bool HealthRegenerationEnabled(); // host's configured rule, not a client preference
// Server console: kill a player as the environment does (no credit).
void RequestSlay(uint8_t player);
// Spawn recorder, F4: a corner of the arena's outline (out/recorded_boundary.txt).
void RequestRecordBoundaryPoint();
void RecordBoundaryPoint(uint32_t player);
// HUD: the warning while the local player is outside the arena's outline.
void DrawArenaWarning(void* draw_list);
uint32_t ProtectionRemaining(uint8_t player);
uint32_t Kills(uint8_t player);
uint32_t Deaths(uint8_t player);
uint32_t Generation(uint8_t player);
// Engine thread only. Authoritative frozen position during elimination.
bool DeathPosition(uint8_t player, float out[3]);
// Raycast against level collision and solid world objects (bit 1 and 2).
bool Trace(const float from[3], const float to[3], float hit[3] = nullptr, uint32_t ignore = 0);
// Engine-thread render hooks only. Returns the temporarily overridden native
// camera matrix; caller restores its saved 16 floats after camera setup.
bool LocalDeathActive();
uint32_t BeginDeathCamera(uint32_t camera, float saved[16]);
const char* HitFeedback();
// The local player's last confirmed hit on someone: whether it was the head, how long ago.
bool LastHit(bool* headshot, uint32_t* age_ms);
bool Ready();
bool CanPlay();
bool EnemyLineOfSight(); // true when direct line of sight to opponent is clear of walls
bool EnemyVisible(uint8_t player); // that enemy's head was in the local player's sight on the last engine frame
bool ChoosingLoadout();
bool SelectLoadout(uint32_t weapon);
uint32_t LoadoutStage();
bool StandPulse(); // input poll: tap crouch once to stand up a life that started crouched
void RequestArmory();
void ArmoryMovement();
uint32_t ArmoryRemaining();
void DrawLoadoutMenu(); // render thread, no native inventory access
MatchState MatchStatus(); // synchronized copy for the render thread
void RequestRematch(); // render thread request, consumed by the engine thread
void RequestHostResetMatch(); // host request from UI thread to reset round and frags
// Balanced team switch in TDM (authoritatively validated on the host).
bool CanLocalSwitchTeam(int* out_team0 = nullptr, int* out_team1 = nullptr);
bool RequestTeamSwitch();
void RecordKill(uint8_t killer_id, uint8_t victim_id, uint32_t weapon_wire_id, bool is_headshot, uint32_t match_id);
void UpdateKillFeed(float dt);
void DrawKillFeed(void* draw_list);
void ClearKillFeed();
std::vector<game::coop::pvp::KillFeedEntry> KillFeedSnapshot();
void Reset();

// Interactive Spawn Recorder
void RecordSpawnPointOnJump(uint32_t player);
void RequestRecordSpawnPoint();
void ToggleSpawnRecorderTeam();
void ResetSpawnRecorder();
void WarpToStreet();
uint8_t SpawnRecorderTeam();
size_t SpawnRecorderCount(uint8_t team);
bool SpawnRecorderActive();
void SetSpawnRecorderActive(bool active);
const char* SpawnRecorderLastMessage();
float SpawnRecorderMessageTimer();
void UpdateSpawnRecorder(float dt);

// Native grenade throw replication and radial damage
void OnLocalGrenadeThrown(const float transform[16], const float velocity[4], uint32_t thrower_kind);
void SpawnNativeGrenade(const float transform[16], const float velocity[4], uint32_t thrower_id);
void ResolveRadialExplosion(const float origin[3], float radius, float max_damage, uint32_t thrower_id);
uint32_t GetLastGrenadeThrower();
uint32_t TakeGrenadeThrower(); // host: who threw the grenade exploding now, 0xFF when unknown
}  // namespace game::mp::match

namespace game::coop::pvp {
using mp::match::Enabled;
using mp::match::IsTdm;
using mp::match::TeamName;
using mp::match::BlockCampaignSpawn;
using mp::match::AuditFrame;
using mp::match::Frame;
using mp::match::LocalShot;
using mp::match::LocalShotCount;
using mp::match::Queue;
using mp::match::Health;
using mp::match::ProtectionRemaining;
using mp::match::Kills;
using mp::match::Deaths;
using mp::match::Generation;
using mp::match::DeathPosition;
using mp::match::LocalDeathActive;
using mp::match::BeginDeathCamera;
using mp::match::HitFeedback;
using mp::match::Ready;
using mp::match::CanPlay;
using mp::match::EnemyLineOfSight;
using mp::match::ChoosingLoadout;
using mp::match::StandPulse;
using mp::match::RequestArmory;
using mp::match::ArmoryMovement;
using mp::match::ArmoryRemaining;
using mp::match::DrawLoadoutMenu;
using mp::match::MatchStatus;
using mp::match::RequestRematch;
using mp::match::RequestHostResetMatch;
using mp::match::RecordKill;
using mp::match::UpdateKillFeed;
using mp::match::DrawKillFeed;
using mp::match::ClearKillFeed;
using mp::match::Reset;
}
