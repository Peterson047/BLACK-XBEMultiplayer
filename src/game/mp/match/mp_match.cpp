#include "mp_air_momentum.h"
#include "mp_match.h"
#include "mp_killfeed_pure.h"
#include "mp_killmark.h"
#include "common/aspect.h"
#include "common/menu.h"
#include "common/translations.h"
#include "common/ui_theme.h"
#include "mp_death_camera_pure.h"
#include "mp_jump.h"
#include "mp_announcer.h"
#include "mp_support_banner.h"
#include "game/mp/server/mp_server.h"
#include "mp_map_registry.h"
#include "mp_puppet_stance_pure.h"
#include "mp_match_pure.h"
#include "mp_health_regen.h"
#include "mp_loadout_pure.h"
#include "mp_weapon.h"
#include "mp_mode_manager.h"
#include "mp_team_pure.h"
#include "mp_map_registry.h"
#include "sound/spatial.h"
#include "game/mp/audio/mp_voice_manager.h"
#include "common/mouse_keyboard.h"
#include "common/options.h"
#include <imgui.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <mutex>
#include <random>
#include <unordered_map>
#include <vector>
#include <cstdlib>
#include <cerrno>
#include <cstdio>

#include "core/log.h"
#include "coop_pickups.h"
#include "mp_adapter.h"
#include "mp_puppet.h"
#include "mp_world.h"
#include "layout.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"
#include <atomic>
namespace {
std::atomic<int> g_slay_request{-1};
std::atomic<uint64_t> g_slay_requested_at{0};  // a slay waits 10 s for its player at most
std::atomic<bool> g_health_regeneration{false};
}

namespace game::mp::match {
using namespace game::coop;
using namespace game::coop::pvp;
namespace {
std::atomic<bool> recorder_warp_requested{false};
std::atomic<bool> recorder_record_requested{false};
std::atomic<bool> recorder_boundary_requested{false};
// how long a player may stay outside the arena's outline
constexpr uint64_t kArenaGraceMs = 5000;
// the local player, outside the outline since (engine thread writes, the HUD reads)
std::atomic<uint64_t> local_outside_since{0};
void ApplyRecorderWarp();
bool CemeterySurvey() {
    const char* level = dev::Env("BLACK_TDM_TEST_LEVEL");
    return SpawnRecorderActive() && level && std::strcmp(level, "5") == 0;
}
// Investigation anchor from the level-5 probe's collision hit, not a match spawn.
constexpr game::mp::map::SpawnPoint kCemeterySurveySpawn{
    98.480f, 0.811f, -316.224f, 0.0f, "Cemetery survey anchor"};
}
namespace {
uint64_t blocked = 0;
std::atomic<bool> g_voice_active{false};
uint32_t g_audit_last_frame = 0;
uint32_t g_audit_last_world = 0;
bool g_audit_have_frame = false;
uint32_t g_audit_probed_manager = 0;
uint64_t g_match_short_since = 0;
MatchPhase g_match_last_phase = MatchPhase::Idle;
uint64_t g_stand_pulse_last = 0;
struct DeathView {
    std::array<float, 16> start{};
    uint32_t epoch = 0, world = 0, life = 0;
    uint64_t since = 0;
    float floor_eye = 0;
    bool active = false, settled = false;
};
DeathView g_death_view;
bool g_loadout_menu_was_open = false;
struct SprintState {
    float last[3]{};
    uint64_t last_at = 0;
    uint32_t last_player = 0, last_epoch = 0, last_life = 0;
    game::coop::jump::AirMomentum carry;
    std::chrono::steady_clock::time_point previous_frame = std::chrono::steady_clock::now();
    bool have_previous_frame = false;
    bool was_airborne = false;
};
SprintState g_sprint_state;
uint32_t g_probed_weapons_epoch = 0;
struct TacticalAudioState {
    bool prev_enemy_visible = false;
    uint16_t prev_grenades = 0;
    uint8_t prev_grenade_state = 0;
    uint32_t prev_grenade_life = 0;
    bool prev_local_reloading = false;
    std::array<bool, net::kMaxPlayers> prev_remote_reloading{};
};
TacticalAudioState g_tactical_audio;
// Serializes cross-thread Reset() against engine-thread PvP hooks (Frame, LocalShot,
// AuditFrame, DeathPosition, BeginDeathCamera, grenade/explosion hooks). Always
// strictly outer to leaf locks (inbox_mutex, match_view_mutex, grenade_spawns_mutex,
// s_recorder_mutex, VoiceManager::mutex_).
std::recursive_mutex g_pvp_state_mutex;
}

bool Enabled() {
    auto& adapter = Adapter::Get();
    const auto mode = adapter.Session().GetGameMode();
    const bool enabled = adapter.IsEnabled() &&
           (mode == net::coop::GameMode::PvpArena || mode == net::coop::GameMode::Tdm) &&
           net::NetworkManager::Get().GetMode() != net::NetMode::Offline;
    if (enabled && !g_voice_active.exchange(true, std::memory_order_acq_rel)) {
        game::mp::audio::VoiceManager::Get().Initialize();
        game::mp::audio::announcer::Preload();
    }
    return enabled;
}

bool IsTdm() {
    return Enabled() && (Adapter::Get().Session().GetGameMode() == net::coop::GameMode::Tdm || game::mp::ActiveMode()->IsTeamBased());
}

void SetHealthRegeneration(bool enabled) {
    g_health_regeneration.store(enabled, std::memory_order_relaxed);
}

bool HealthRegenerationEnabled() {
    return g_health_regeneration.load(std::memory_order_relaxed);
}

const char* TeamName(uint8_t player) {
    auto* mode = game::mp::ActiveMode();
    return mode->GetTeamName(mode->GetTeam(player));
}

bool BlockCampaignSpawn(const char* kind, uint32_t object) {
    if (!Enabled()) return false;
    ++blocked;
    if (blocked <= 8 || blocked % 300 == 0)
        LOGI("pvp: spawn result=blocked kind=%s object=%08X total=%llu", kind, object,
             static_cast<unsigned long long>(blocked));
    return true;
}

void AuditFrame() {
    if (!Enabled()) return;
    std::lock_guard<std::recursive_mutex> state_lock(g_pvp_state_mutex);
    if (!Enabled()) return;
    const uint32_t frame = kernel::R32(layout::coop::kFrameCount);
    const uint32_t world = kernel::R32(layout::kWorld);
    if (!world) return;
    if (world == g_audit_last_world && g_audit_have_frame && uint32_t(frame - g_audit_last_frame) < 150) return;
    g_audit_last_world = world;
    g_audit_last_frame = frame;
    g_audit_have_frame = true;
    const uint32_t body = Body::Get().Actor();
    // Read-only resource probe: the loader fills 44 descriptors (0x001C4C30)
    // and activation selects table+0xF8+descriptor[8]*0x60 (0x001DA619).
    const uint32_t manager = kernel::R32(layout::coop::kActorManager);
    const uint32_t table = kernel::R32(0x002D12C8);
    static const bool probe_resources = [] {
        const char* value = std::getenv("BLACK_PVP_PROBE_RESOURCES");
        return value && value[0] == '1';
    }();
    if (probe_resources && !body && manager && table && frame > 300 && g_audit_probed_manager != manager) {
        g_audit_probed_manager = manager;
        for (uint32_t i = 0; i < 44; ++i) {
            const uint32_t descriptor = manager + 0x7A20 + i * 0x40;
            const uint32_t resource = kernel::R32(descriptor);
            const uint32_t type = kernel::R32(descriptor + 8);
            if (!resource || type >= 16 || !mem::IsCommitted(resource)) continue;
            const uint32_t set = table + 0xF8 + type * 0x60;
            LOGI("pvp: rig_probe descriptor=%08X index=%u resource=%08X type=%u set=%08X clips=%08X mesh_count=%u",
                 descriptor, i, resource, type, set, kernel::R32(set + 0x0C), kernel::R32(resource + 0x24));
        }
        const uint32_t slots = kernel::R32(table + 0x900);
        for (uint32_t i = 0; slots && i < 16; ++i) {
            const uint32_t controller = kernel::R32(slots + i * 4);
            if (!controller || !mem::IsCommitted(controller)) continue;
            LOGI("pvp: slot_probe slot=%u controller=%08X set=%08X actor=%08X", i, controller,
                 kernel::R32(controller + 0x50), kernel::R32(controller));
        }
    }
    const uint32_t protagonist = world + layout::kWorldPlayer;
    std::vector<uint32_t> actors;
    World::Get().EnumerateActors(&actors);
    uint32_t npcs = 0;
    // EnumerateActors deliberately excludes the partner. Validate it directly.
    const bool body_live = body && mem::IsCommitted(body) &&
                           kernel::R32(body) == layout::coop::kActorVtable &&
                           kernel::R32(body + layout::coop::kActorState) == 0;
    for (const uint32_t actor : actors) {
        if (actor == body) continue;
        if (actor == protagonist) continue;
        if (kernel::R32(actor + layout::coop::kActorState) != 0) continue;
        ++npcs;
        LOGI("pvp: survivor actor=%08X type=%u key=%08X/%08X", actor,
             kernel::R32(actor + layout::coop::kActorType),
             kernel::R32(actor + layout::coop::kActorKeyA), kernel::R32(actor + layout::coop::kActorKeyB));
    }
    LOGI("pvp: arena side=%s frame=%u npcs=%u body=%08X body_live=%u blocked=%llu",
         World::Get().IsHost() ? "host" : "guest", frame, npcs, body, body_live ? 1u : 0u,
         static_cast<unsigned long long>(blocked));
}
}


namespace game::mp::match {
using namespace game::coop;
using namespace game::coop::pvp;
namespace {
using namespace kernel;
struct Player {
    float hp = 100;
    uint32_t generation = 0, kills = 0, deaths = 0;
    uint64_t protect_until = 0, respawn_at = 0, last_melee = 0, last_grenade = 0;
    uint32_t grenades = 0; // the host's count of this life's grenades
    ShotCadenceBucket cadence; // ResolveShot's non-poisoning cadence bucket
    // Who hurt this life last, and when: a fall into the abyss right after is their kill.
    uint8_t last_attacker = 0xFF;
    uint64_t last_damaged_at = 0;
    HealthRegen regeneration;
    uint64_t regeneration_published_at = 0;
    float published_hp = 100;
    uint64_t outside_since = 0;  // left the arena's outline (0: inside)
    ShotSequence shot_sequence;
    SpawnLoadout loadout;
    bool loadout_ack = false;
    GrantedWeaponSlots granted_slots; // authoritative 2-slot weapon inventory matching native slots
    uint32_t last_authorized_weapon = 0;
    uint32_t equipped_weapon = 0;
    uint32_t kept_weapon_hint = 0;
    SpawnArmoryWindow armory;
    float armory_anchor[3]{};
    float spawn[3]{};
    float spawn_yaw = 0.0f;
    float death_position[3]{};
    bool awaiting_spawn = false, has_death = false;
    // The guest's spawn is applied on the guest; the host waits to see it
    // there. Without a limit a guest the collision pushed off the point, or
    // whose teleport failed, stayed unable to hurt or be hurt for good.
    uint64_t awaiting_since = 0;
    uint32_t spawn_retries = 0;
    uint64_t last_team_switch_at = 0;
};
// How long the host waits to see the guest at its spawn before it draws a
// new one, and how many new ones before it takes the guest where it stands
// (inside the arena).
constexpr uint64_t kSpawnObserveMs = 4000;
constexpr uint32_t kSpawnRetries = 3;
// The rifle butt. The native swing only hurts the campaign's soldiers, never
// another player's body, so the guest reports the swing as a PvpShot marked
// native_a = kMeleeShot and the host looks for a victim in front of it.
constexpr uint32_t kMeleeShot = 1;
constexpr uint16_t kMeleeWeapon = 0xFFFE; // the killfeed's "Melee"
constexpr float kMeleeRange = 1.8f, kMeleeDamage = 50.0f, kMeleeCone = 0.5f; // metres, hp, cos 60 degrees
constexpr uint64_t kMeleeIntervalMs = 600;
std::array<Player, net::kMaxPlayers> players;
// The host's view of who was in play (present, level loaded) on the last frame, to see a slot come back.
uint8_t seen_in_play = 0;
std::atomic<float> health_view[net::kMaxPlayers]{{100},{100},{100},{100},{100},{100},{100},{100}};
std::atomic<uint32_t> kills_view[net::kMaxPlayers]{}, deaths_view[net::kMaxPlayers]{}, generations_view[net::kMaxPlayers]{};
std::atomic<bool> ready_view{false};
std::atomic<uint8_t> last_hit{0};
std::atomic<uint64_t> last_hit_at{0};
std::mutex inbox_mutex;
std::vector<net::coop::Event> inbox;
uint32_t active_epoch = 0, seed = 0;
uint32_t scratch = 0;
uint64_t retry_at = 0;
std::unordered_map<uint32_t,uint16_t> magazines;
std::atomic<uint32_t> local_shot_count{0};
std::atomic<uint32_t> equipped_loadout{0};
std::atomic<uint32_t> loadout_stage{0}, loadout_choice{0}, armory_command{0};
std::atomic<uint64_t> stand_after_spawn{0}; // until when a crouch carried over from the last life is undone
std::atomic<bool> local_crouched{false};    // engine thread: the local eye is at crouch height
std::atomic<bool> loadout_visible{false}, equipment_pending{false}, armory_moved{false};
std::atomic<uint64_t> armory_until{0};
uint32_t sent_loadout_request=0;
uint32_t ui_life=0, local_loadout_sequence=0, applied_loadout_request=0, acked_loadout_request=0;
uint32_t pistol_match_key=0, synced_equipped_life=0, synced_equipped_weapon=0;
uint64_t equip_started_at=0;

Match match;
MatchRules rules;
uint32_t current_match=0, match_revision=0, sent_rematch_for=0;
bool preparing=false;
uint8_t rematch_ready=0;
uint64_t prepare_at=0, result_until=0, match_publish_at=0;
std::atomic<bool> can_play{false};
std::atomic<uint32_t> rematch_request{0};
std::atomic<bool> team_switch_request{false};
std::atomic<bool> s_host_reset_requested{false};
std::mutex match_view_mutex;
MatchState match_view;
uint64_t match_view_at=0;
std::atomic<uint64_t> protect_until_view[net::kMaxPlayers]{};

uint64_t Now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
uint8_t LocalId() { return net::NetworkManager::Get().GetLocalPlayerId(); }
void View(uint8_t id) {
    if (id >= net::kMaxPlayers) return;
    generations_view[id].store(players[id].generation);
    health_view[id].store(players[id].hp);
    kills_view[id].store(players[id].kills);
    deaths_view[id].store(players[id].deaths);
    protect_until_view[id].store(players[id].protect_until);
    uint32_t gen_count = 0;
    for (uint8_t i = 0; i < net::kMaxPlayers; ++i) {
        if (net::NetworkManager::Get().IsDedicated() && i == 0) continue;
        if (players[i].generation > 0) ++gen_count;
    }
    ready_view.store(gen_count >= 1);
}
} // namespace

bool Trace(const float from[3], const float to[3], float hit[3], uint32_t ignore) {
    if (!scratch) scratch = mem::AllocSystem(0x100,16);
    if (!scratch) return true; // fail closed
    float a[4] = {from[0],from[1],from[2],1}, b[4] = {to[0],to[1],to[2],1};
    std::memcpy(HostPtr(scratch), a,16);
    std::memcpy(HostPtr(scratch+16), b,16);
    std::memset(HostPtr(scratch+32),0,64);
    auto& ctx = CurrentContext(); const auto saved = ctx;
    ctx.eax=scratch; ctx.ecx=scratch+16;
    // Bit 1 visits the level collision units, bit 2 solid world objects.
    // Neither NPCs (bit 4) nor protagonists (bit 8) block this visibility query.
    const bool found = (CallGuest(ctx,0x001DAFF0,{R32(layout::kWorld),3,ignore,1,scratch+32}) & 0xFF) != 0;
    if (found && hit) std::memcpy(hit,HostPtr(scratch+32),12);
    ctx=saved;
    return found;
}

namespace {
bool Feet(uint8_t id, float out[3]) {
    if (id >= net::kMaxPlayers) return false;
    if (id == LocalId()) {
        const uint32_t world = R32(layout::kWorld);
        if (!world) return false;
        std::memcpy(out, HostPtr(world + layout::kWorldPlayer + 0xA0), 12);
        return true;
    }
    float speed = 0.0f; uint32_t flags = 0;
    if (BodyManager::PartnerPlace(id, out, &speed, &flags)) return true;
    net::PlayerSample sample;
    if (net::NetworkManager::Get().GetPlayerState(id, &sample) && sample.has_state) {
        std::memcpy(out, sample.state.pos, 12);
        return true;
    }
    return false;
}
// The armory's own idea of where a player stands: the position the player's
// state carries over the network. Feet() prefers the partner body, and the
// partner body of slot 1 (the co-op partner path) holds a position and then
// jumps after the spawn teleport; that jump read as movement and closed the
// armory of the first Seventh Wave player before they could buy anything.
constexpr uint32_t kStartingWeapon = 1; // DC3 Elite, the kit every life starts with
// The shortest time between two shots the host accepts, by wire id. On the
// fast side of each gun's real rate: the bucket in ResolveShot absorbs
// shots that arrive bunched up, this only stops a stream faster than the gun.
uint32_t MinShotIntervalMs(uint32_t weapon) {
    switch (weapon) {
    case 4: case 9: case 10: case 16: return 55;  // Uzi, MAC10 Elite, P90, MP5
    case 6: case 5: case 13: return 75;           // AK47, G36C, M16 A2
    case 1: case 15: return 100;                  // DC3 Elite, Glock
    case 12: return 220;                          // Magnum
    case 3: return 450;                           // Walther 2000
    default: return 90;
    }
}

bool ArmoryFeet(uint8_t id, float out[3]) {
    if (id != LocalId()) {
        net::PlayerSample sample;
        if (net::NetworkManager::Get().GetPlayerState(id, &sample) && sample.has_state) {
            std::memcpy(out, sample.state.pos, 12);
            return true;
        }
    }
    return Feet(id, out);
}
uint32_t CurrentStartingGrenades() {
    if (LocalId() == 0 && active_epoch != 0) {
        return std::min<uint32_t>(rules.starting_grenades, 9u);
    }
    {
        std::lock_guard<std::mutex> lock(match_view_mutex);
        if (match_view.id != 0) {
            return std::min<uint32_t>(match_view.starting_grenades, 9u);
        }
    }
    return std::min<uint32_t>(game::mp::ActiveMode()->GetStartingGrenades(), 9u);
}
void RefillPlayerGrenades(uint32_t player) {
    if (!player || !mem::IsCommitted(player + 0x8E1)) return;
    G<uint16_t>(player + 0x286) = static_cast<uint16_t>(CurrentStartingGrenades());
    G<uint8_t>(player + 0x8E1) = 0;
}
void Teleport(const float feet[3], float yaw_deg = 0.0f, bool set_yaw = false, bool refill = true) {
    const uint32_t world=R32(layout::kWorld);
    if (!scratch) scratch = mem::AllocSystem(0x100, 16);
    if (!world || !scratch) return;
    const uint32_t player=world+layout::kWorldPlayer;
    const uint32_t weapon=R32(player+0x29C), inventory=weapon?R32(weapon+0xF4):0;
    const uint32_t entry=weapon?R32(weapon+0xE8):0;
    if(refill){
        RefillPlayerGrenades(player);
        if(inventory&&entry){
            auto& full=magazines[entry];full=std::max(full,G<uint16_t>(inventory+0x18));
            if(full) G<uint16_t>(inventory+0x18)=full;
        }
    }
    G<float>(player+0x2E4)=0; // native vertical fall speed
    jump::Reset();
    const float p[4]={feet[0],feet[1],feet[2],1};
    std::memcpy(HostPtr(scratch),p,16);
    auto& ctx=CurrentContext(); const auto saved=ctx;
    ctx.ecx=player; ctx.eax=scratch;
    CallGuest(ctx,0x001CE660,{});
    // Previous feet must move with a teleport, or triggers sweep the whole map.
    std::memcpy(HostPtr(world+0x1C0),p,16);
    if (set_yaw) {
        G<float>(player+0x508) = yaw_deg;
        G<float>(player+0x50C) = 0.0f;
        const uint32_t controller = R32(player+0x8C);
        if (controller && mem::IsCommitted(controller+0x18)) {
            G<float>(controller+0x18) = yaw_deg;
            G<float>(controller+0x1C) = 0.0f;
        }
    }
    ctx=saved;
}
void Publish(uint8_t id,bool spawn,HitRegion region=HitRegion::None,uint8_t shooter=0,uint16_t weapon=0) {
    auto& p=players[id]; View(id);
    p.published_hp = p.hp;
    net::coop::Event event;
    auto& s=event.state;
    s.start_epoch=active_epoch; s.event_type=uint8_t(net::coop::EventType::PvpPlayer);
    s.native_a=current_match;
    s.event_id=id; s.generation=p.generation; s.value=p.hp;
    s.hit_state=p.kills; s.extra=p.deaths;
    s.flags=spawn?1:(region!=HitRegion::None||shooter!=0||weapon!=0)?2:0;
    s.object_type=uint16_t(region);
    s.native_b=(region!=HitRegion::None||shooter!=0||weapon!=0)?shooter+1:0;
    s.reserved=weapon;
    if (spawn) s.radius = p.spawn_yaw;
    std::copy_n(p.hp<=0?p.death_position:p.spawn,3,s.pos);
    Adapter::Get().Session().PublishEvent(event);
    LOGI("pvp: player id=%u generation=%u hp=%.1f kills=%u deaths=%u spawn=%u pos=%.2f,%.2f,%.2f weapon=%u",
         id,p.generation,p.hp,p.kills,p.deaths,spawn?1:0,p.spawn[0],p.spawn[1],p.spawn[2],weapon);
}
bool Ground(uint32_t index,const game::mp::map::SpawnPoint& point,float out[3]) {
    const float x=point.x;
    const float expected_y=point.y;
    const float z=point.z;

    // Raycast strictly around the measured floor level (shoulder height down to under feet).
    // NEVER cast from y=15.0m in the sky, which hits rooftops/ceilings above the player!
    float top[3]={x,expected_y+0.80f,z}, bottom[3]={x,expected_y-1.50f,z}, hit[3]{};
    const bool grounded=Trace(top,bottom,hit);
    static uint32_t logged=0;
    if(logged++<32) LOGI("pvp: ground point=%u hit=%u pos=%.2f,%.2f,%.2f (expected_y=%.2f)",
                         index,grounded?1:0,hit[0],hit[1],hit[2],expected_y);

    if (grounded && std::isfinite(hit[1]) && hit[1] >= expected_y - 1.50f && hit[1] <= expected_y + 0.50f) {
        out[0]=x; out[1]=hit[1]+0.08f; out[2]=z;
    } else {
        // Fallback directly to the exact player-recorded floor elevation
        out[0]=x; out[1]=expected_y; out[2]=z;
    }
    return true;
}
bool Spawn(uint8_t id) {
    if (net::NetworkManager::Get().IsDedicated() && id == 0) return false;
    const auto* active_map = game::mp::map::MapRegistry::Get().ActiveMap();
    if (!active_map) return false;
    const auto spawns = active_map->SpawnFor(game::mp::ActiveMode()->GetTeam(id));
    if (spawns.empty()) return false;
    std::vector<std::array<float,3>> points(spawns.size());
    uint32_t eligible=0;
    // Each of the team's points is rated: the farther the nearest living
    // enemy (up to 60 m) the better, much worse when an enemy can see it, and
    // not on top of a teammate. The draw is among the best three, so the
    // spawn stays unpredictable without handing out a point under fire.
    struct Rated { uint32_t index; float score; };
    std::vector<Rated> rated;
    uint32_t grounded = 0;
    for (uint32_t i=0;i<spawns.size();++i) {
        if (!Ground(i,spawns[i],points[i].data())) continue;
        grounded |= (1u << i);
        float nearest = 60.0f;
        bool seen = false, crowded = false;
        for (uint8_t o = 0; o < net::kMaxPlayers; ++o) {
            if (o == id || (net::NetworkManager::Get().IsDedicated() && o == 0)) continue;
            const auto& other = players[o];
            if (!other.generation || other.hp <= 0) continue;
            float pos[3]{};
            // a player spawned this frame is at its drawn point, not yet where its body still is
            if (other.awaiting_spawn || !Feet(o, pos)) std::copy_n(other.spawn, 3, pos);
            const float dx = points[i][0] - pos[0], dz = points[i][2] - pos[2];
            const float d2 = dx*dx + dz*dz;
            if (!game::mp::ActiveMode()->CanSpawnBlock(id, o)) { // a teammate
                if (d2 < 1.5f * 1.5f) crowded = true;
                continue;
            }
            nearest = std::min(nearest, std::sqrt(d2));
            if (!seen) {
                const float eye[3] = {pos[0], pos[1] + 1.6f, pos[2]};
                const float head[3] = {points[i][0], points[i][1] + 1.5f, points[i][2]};
                float obstruction[3]{};
                uint32_t actor = 0;
                if (auto* body = BodyManager::GetBodyForPlayer(o)) actor = body->Actor();
                if (!Trace(eye, head, obstruction, actor)) {
                    seen = true;
                } else {
                    float to_obstruction = 0, to_head = 0;
                    for (int k = 0; k < 3; ++k) {
                        to_obstruction += (obstruction[k] - eye[k]) * (obstruction[k] - eye[k]);
                        to_head += (head[k] - eye[k]) * (head[k] - eye[k]);
                    }
                    seen = to_obstruction >= to_head - 0.5f;
                }
            }
        }
        if (crowded) continue;
        rated.push_back({i, nearest - (seen ? 45.0f : 0.0f)});
    }
    std::sort(rated.begin(), rated.end(), [](const Rated& a, const Rated& b) { return a.score > b.score; });
    for (size_t k = 0; k < rated.size() && k < 3; ++k) eligible |= (1u << rated[k].index);
    // Every point crowded by teammates: any point on the ground
    if (!eligible) eligible = grounded;
    const int selected=ChooseSpawn(eligible,seed);
    if (selected<0) { LOGI("pvp: spawn result=waiting id=%u reason=no_safe_point",id); return false; }
    auto& p=players[id];
    std::copy_n(points[selected].data(),3,p.spawn);
    float spawn_yaw = spawns[selected].yaw;
    // BLACK_TDM_TEST_FACEOFF=<metres> (dev builds, the host's environment):
    // both teams spawn face to face at the first Black Ops point, that far
    // apart, to test deaths and hits without walking across the map.
    if (const char* faceoff = dev::Env("BLACK_TDM_TEST_FACEOFF")) {
        const auto anchors = active_map->SpawnFor(0);
        const float apart = std::clamp(float(std::atof(faceoff)), 2.0f, 30.0f);
        if (!anchors.empty()) {
            const auto& a = anchors[0];
            const float rad = a.yaw * 3.14159265f / 180.0f, fx = std::sin(rad), fz = std::cos(rad);
            const bool far_side = game::mp::ActiveMode()->GetTeam(id) != 0;
            const game::mp::map::SpawnPoint point{a.x + (far_side ? fx * apart : 0.0f), a.y,
                                                  a.z + (far_side ? fz * apart : 0.0f),
                                                  far_side ? a.yaw + 180.0f : a.yaw, "Faceoff"};
            Ground(0, point, p.spawn);
            spawn_yaw = point.yaw > 180.0f ? point.yaw - 360.0f : point.yaw;
            LOGI("pvp: spawn test=faceoff id=%u apart=%.1f pos=%.2f,%.2f,%.2f yaw=%.1f",
                 id, apart, p.spawn[0], p.spawn[1], p.spawn[2], spawn_yaw);
        }
    }
    p.spawn_yaw = spawn_yaw;
    p.generation++; p.hp=100; p.has_death=false; p.respawn_at=0; p.protect_until=Now()+2000; p.cadence={}; p.shot_sequence={};
    if(p.loadout.ready&&p.loadout.weapon)p.last_authorized_weapon=p.loadout.weapon;
    p.equipped_weapon=0; p.kept_weapon_hint=0;
    p.loadout.Reset(p.generation);p.loadout_ack=false;p.armory={};
    p.grenades=CurrentStartingGrenades(); p.last_grenade=0;
    p.last_attacker=0xFF; p.last_damaged_at=0; p.outside_since=0; // a new life owes no fall to anyone
    p.regeneration.Reset(Now()); p.regeneration_published_at=0;
    p.awaiting_spawn = (id != 0);
    p.awaiting_since = Now();
    p.spawn_retries = 0;
    if (id == LocalId()) Teleport(p.spawn, spawn_yaw, true, true);
    Publish(id,true);
    LOGI("pvp: spawn result=applied id=%u point=%d (%s) generation=%u eligible=%X rng=%u team=%s yaw=%.1f",
         id,selected,spawns[selected].name,p.generation,eligible,seed,TeamName(id),spawn_yaw);
    return true;
}
uint32_t ConfigValue(const char* name,uint32_t fallback,uint32_t low,uint32_t high) {
    const char* value=std::getenv(name);
    if(!value)return fallback;
    char* end=nullptr;errno=0;const unsigned long parsed=std::strtoul(value,&end,10);
    if(errno||end==value||*end||parsed<low||parsed>high){
        LOGW("pvp: config name=%s result=invalid fallback=%u",name,fallback);return fallback;
    }
    return uint32_t(parsed);
}
void StoreMatch(const MatchState& state) {
    uint32_t prev_phase = 0;
    {
        std::lock_guard<std::mutex> lock(match_view_mutex);
        prev_phase = match_view.phase;
        match_view = state;
        match_view_at = Now();
    }
    can_play.store(state.phase == uint32_t(MatchPhase::Playing));

    if (prev_phase != uint32_t(MatchPhase::Playing) && state.phase == uint32_t(MatchPhase::Playing)) {
        if (const uint32_t world = R32(layout::kWorld)) {
            RefillPlayerGrenades(world + layout::kWorldPlayer);
        }
        game::mp::audio::VoiceManager::Get().OnMatchStart();
        game::mp::support_banner::Show();
    } else if (prev_phase != uint32_t(MatchPhase::Finished) && state.phase == uint32_t(MatchPhase::Finished)) {
        game::mp::audio::VoiceManager::Get().OnMatchEnd(static_cast<uint8_t>(state.winner));
    }
}
void PublishMatch(bool force=false) {
    const uint64_t now=Now();
    if(!force&&now<match_publish_at)return;
    match_publish_at=now+500;
    MatchState state;
    state.id=current_match;state.revision=++match_revision;
    state.phase=uint32_t(preparing?MatchPhase::Idle:match.Phase());
    state.end=preparing?0:uint32_t(match.End());
    state.winner=preparing?0:uint32_t(match.Winner()+1);state.ready=rematch_ready;
    state.starting_grenades=uint16_t(std::min<uint32_t>(rules.starting_grenades,9u));
    state.remaining_ms=preparing?0:uint32_t(match.RemainingMs());
    state.result_wait_ms=uint32_t(result_until>now&&result_until!=UINT64_MAX?result_until-now:0);
    state.frag_limit=rules.frag_limit;state.duration_ms=uint32_t(rules.duration_ms);
    state.countdown_ms=uint32_t(rules.countdown_ms);
    if(!preparing)for(int i=0;i<2;++i){state.frags[i]=match.Scores()[i].frags;state.deaths[i]=match.Scores()[i].deaths;}
    net::coop::Event event;
    event.state.start_epoch=active_epoch;event.state.event_type=uint8_t(net::coop::EventType::PvpMatch);
    std::memcpy(event.state.text,&state,sizeof state);
    Adapter::Get().Session().PublishEvent(event);StoreMatch(state);
    if(force)LOGI("pvp: match side=host id=%u phase=%u reason=%u winner=%u score=%d,%d ready=%u grenades=%u remaining=%u",state.id,state.phase,state.end,state.winner,state.frags[0],state.frags[1],state.ready,state.starting_grenades,state.remaining_ms);
}
void PrepareMatch() {
    ClearKillFeed();
    if (game::mp::ActiveMode()->IsTeamBased()) {
        auto& net = net::NetworkManager::Get();
        const uint8_t active_mask = net.GetPresentMask();
        const uint8_t pinned_mask = net.HostIsDedicated() ? 0u : 1u;
        if (game::mp::ActiveMode()->RebalanceTeams(active_mask, pinned_mask)) {
            net.RequestRosterBroadcast();
            LOGI("pvp: teams rebalanced between matches mask=%02X active=%02X",
                 game::mp::ActiveMode()->GetTeamMask(), active_mask);
        }
    }
    rules.frag_limit=ConfigValue("BLACK_PVP_FRAG_LIMIT",game::mp::ActiveMode()->GetFragLimit(),1,1000);
    rules.duration_ms=uint64_t(ConfigValue("BLACK_PVP_TIME_LIMIT",static_cast<uint32_t>(game::mp::ActiveMode()->GetDurationMs()/1000),1,86400))*1000;
    rules.suicide_penalty=!game::mp::ActiveMode()->IsTeamBased();
    rules.starting_grenades=ConfigValue("BLACK_PVP_GRENADES",game::mp::ActiveMode()->GetStartingGrenades(),0,9);
    ++current_match;preparing=true;prepare_at=Now();result_until=0;rematch_ready=0;
    rematch_request.store(0);can_play.store(false);retry_at=0;
    // Preserve life counters across rematches as an additional stale-shot guard.
    for(uint8_t i=0;i<net::kMaxPlayers;++i){auto generation=players[i].generation;players[i]={};
        players[i].generation=generation;players[i].hp=0;players[i].respawn_at=prepare_at;View(i);}
    ready_view.store(false);last_hit.store(0);last_hit_at.store(0);
    PublishMatch(true); // must precede all spawn events of this match
}
void LoadoutReply(uint8_t id,uint32_t generation,uint32_t request,uint32_t weapon,uint16_t status);
void UpdateMatch() {
    if (s_host_reset_requested.exchange(false, std::memory_order_acq_rel)) {
        game::mp::ActiveMode()->ResetMatch(current_match + 1);
        PrepareMatch();
        return;
    }
    const uint64_t now=Now();
    const uint8_t present_mask = net::NetworkManager::Get().GetPresentMask();
    const bool present = (present_mask != 0);
    // In play: present with the level loaded. A player still loading is in
    // the session but cannot be ready yet; waiting for them stalled the start.
    const uint8_t in_play = present_mask & Adapter::Get().Session().GetLoadedMask();
    const auto before=match.Phase();
    bool all_ready = in_play != 0;
    uint32_t team_players[2] = {0, 0}, playing = 0;
    for (uint8_t i = 0; i < net::kMaxPlayers; ++i) {
        if (!(in_play & (1u << i))) continue;
        if (net::NetworkManager::Get().IsDedicated() && i == 0) continue;
        ++playing;
        ++team_players[game::mp::ActiveMode()->GetTeam(i) & 1];
        const auto& p = players[i];
        if (p.hp <= 0 || p.awaiting_spawn || !p.loadout.ready) all_ready = false;
    }
    // A match needs someone to play against: both teams in TDM, two players otherwise.
    const bool enough = game::mp::ActiveMode()->IsTeamBased() ? (team_players[0] && team_players[1]) : playing >= 2;
    if(preparing){
        if(!enough){
            prepare_at=now; // waiting for players: the 30 s below start when there are enough
        }else if(all_ready||now-prepare_at>=30000){
            // after 30 s, start with whoever is ready: the others spawn into the match
            if(!all_ready)LOGI("pvp: match id=%u start=forced reason=not_all_ready_after_30s",current_match);
            preparing=false;match.Begin(current_match,now,rules);g_match_short_since=0;
            // Protection starts at the end of countdown, symmetrically.
            // the clients refill their grenades when play starts (StoreMatch): so does the host's count
            for(auto& player:players){player.protect_until=now+rules.countdown_ms+2000;player.grenades=CurrentStartingGrenades();}
            PublishMatch(true);
        }
    }else if(!present)match.Abandon(current_match,now);
    else {
        match.Tick(now);
        // nobody left to play against for 30 s: end it, the rematch waits for players
        if(match.Phase()==MatchPhase::Playing&&!enough){
            if(!g_match_short_since)g_match_short_since=now;
            else if(now-g_match_short_since>=30000){
                LOGI("pvp: match id=%u result=abandoned reason=not_enough_players",current_match);
                match.Abandon(current_match,now);
            }
        }else g_match_short_since=0;
    }
    if(!preparing&&match.Phase()==MatchPhase::Finished&&!result_until){
        result_until=now+10000;rematch_ready=0;PublishMatch(true);
        // the server's rotation (server.toml maps): say where the next match is
        if(const uint8_t next=game::mp::server::NextMap()){
            const auto* map=game::mp::map::MapRegistry::Get().Find(next);
            const auto* current=game::mp::map::ActiveMap();
            if(map&&current&&map->id!=current->id)net::NetworkManager::Get().SendServerMessage(255,std::string("Next map: ")+map->name);
        }
    }else if(!preparing&&before!=match.Phase()){
        PublishMatch(true);
    }
    // The armory opened at the spawn, during the wait and the countdown,
    // which ate most of its 5 s: open it again as play starts.
    // A shot can move the phase on (ResolveShot ticks the match) before this
    // runs: the last phase UpdateMatch saw, not this frame's "before", decides.
    if(!preparing&&g_match_last_phase==MatchPhase::Countdown&&match.Phase()==MatchPhase::Playing){
        for(uint8_t i=0;i<net::kMaxPlayers;++i){
            auto& p=players[i];
            if(!(in_play&(1u<<i))||!p.loadout.ready||p.hp<=0)continue;
            p.armory.Reset(now);ArmoryFeet(i,p.armory_anchor);
            LoadoutReply(i,p.generation,0,0,5);
        }
    }
    g_match_last_phase=preparing?MatchPhase::Idle:match.Phase();
    const uint32_t request=rematch_request.exchange(0);
    static const bool test_rematch=[] {const char* v=dev::Env("BLACK_PVP_TEST_REMATCH");return v&&v[0]=='1';}();
    if(!preparing&&match.Phase()==MatchPhase::Finished){
        if(request==current_match||test_rematch){
            const uint8_t host_mask = (1u << LocalId());
            if(!(rematch_ready&host_mask)){rematch_ready|=host_mask;PublishMatch(true);}
        }
        // The next match starts after the 10 s of results once most players
        // voted (F6), and 5 s later in any case: one idle player kept the
        // server on the result screen for good.
        const int voters = std::popcount(uint32_t(rematch_ready & in_play));
        // half the players is enough: alone with one other player, your own F6 starts it
        const bool majority = playing && voters * 2 >= int(playing);
        if(present&&result_until!=UINT64_MAX&&now>=result_until&&(majority||now>=result_until+5000)){
            LOGI("pvp: rematch id=%u votes=%d/%u reason=%s",current_match,voters,playing,majority?"vote":"timer");
            // Map rotation: everyone loads the next map; the new round (a new
            // epoch) starts the match from scratch. Held until then.
            const uint8_t next=game::mp::server::NextMap();
            const auto* current=game::mp::map::ActiveMap();
            if(next&&current&&next!=current->id&&Adapter::Get().RequestHostMapChange(next)){
                game::mp::server::AdvanceMap();
                result_until=UINT64_MAX;
                return;
            }
            if(next)game::mp::server::AdvanceMap();  // the same map next in the list
            PrepareMatch();return;
        }
    }
    PublishMatch();
}
// The host's rifle butt: the nearest enemy whose chest is within reach, in a
// cone in front of the swing, with no wall between. ResolveShot has already
// checked the match, the life, the sequence and the spawn protection.
void ResolveMelee(uint8_t attacker, const net::coop::EventState& s, uint64_t now) {
    auto reject=[&](const char* reason){LOGI("pvp: melee attacker=%u result=rejected reason=%s",attacker,reason);};
    auto& a = players[attacker];
    if (a.last_melee && now - a.last_melee < kMeleeIntervalMs) { reject("cadence"); return; }
    a.last_melee = now;
    float own[3];
    if (!Feet(attacker, own)) { reject("pose"); return; }
    float d2 = 0;
    for (int i = 0; i < 3; ++i) { const float d = s.pos[i] - own[i]; d2 += d*d; }
    if (!std::isfinite(d2) || d2 > 9) { reject("origin"); return; }
    float forward[2] = {s.dir[0], s.dir[2]};
    const float forward_length = std::sqrt(forward[0]*forward[0] + forward[1]*forward[1]);
    if (!std::isfinite(forward_length) || forward_length < 0.1f) { reject("direction"); return; }
    forward[0] /= forward_length; forward[1] /= forward_length;

    uint8_t best = 255;
    float best_distance = kMeleeRange, best_feet[3]{};
    const uint8_t present_mask = net::NetworkManager::Get().GetPresentMask();
    for (uint8_t victim = 0; victim < net::kMaxPlayers; ++victim) {
        if (victim == attacker || !(present_mask & (1u << victim))) continue;
        if (net::NetworkManager::Get().IsDedicated() && victim == 0) continue;
        if (!game::mp::ActiveMode()->CanDamage(attacker, victim)) continue;
        const auto& b = players[victim];
        if (!b.generation || b.hp <= 0 || b.awaiting_spawn || now < b.protect_until) continue;
        float feet[3];
        if (!Feet(victim, feet)) continue;
        const float chest[3] = {feet[0], feet[1] + 1.1f, feet[2]};
        const float dx = chest[0] - s.pos[0], dy = chest[1] - s.pos[1], dz = chest[2] - s.pos[2];
        const float flat = std::sqrt(dx*dx + dz*dz);
        const float distance = std::sqrt(dx*dx + dy*dy + dz*dz);
        if (!std::isfinite(distance) || distance >= best_distance || std::fabs(dy) > 1.2f) continue;
        // up close the chest can sit beside the eye: no direction to judge, a hit
        if (flat > 0.25f && (dx*forward[0] + dz*forward[1]) / flat < kMeleeCone) continue;
        uint32_t actor = 0;
        if (auto* body = BodyManager::GetBodyForPlayer(victim)) actor = body->Actor();
        float obstruction[3]{};
        if (Trace(s.pos, chest, obstruction, actor)) {
            float span2 = 0;
            for (int i = 0; i < 3; ++i) { const float d = obstruction[i] - s.pos[i]; span2 += d*d; }
            if (span2 < (distance - 0.2f) * (distance - 0.2f)) continue; // a wall in between
        }
        best = victim;
        best_distance = distance;
        std::copy_n(feet, 3, best_feet);
    }
    if (best == 255) { reject("miss"); return; }

    auto& b = players[best];
    b.hp = std::max(0.f, b.hp - kMeleeDamage);
    b.regeneration.Damaged(now);
    b.last_attacker = attacker; b.last_damaged_at = now;
    game::mp::audio::VoiceManager::Get().OnPlayerDamaged(best, b.hp, kMeleeDamage, best_feet);
    LOGI("pvp: melee attacker=%u target=%u result=hit damage=%.0f hp=%.1f range=%.2f match=%u",
         attacker, best, kMeleeDamage, b.hp, best_distance, current_match);
    if (b.hp == 0) {
        match.Eliminate(current_match, attacker, best, b.generation, now);
        b.has_death = true;
        std::copy_n(best_feet, 3, b.death_position);
        a.kills++;
        b.deaths++;
        b.respawn_at = now + game::mp::ActiveMode()->GetRespawnDelayMs(best);
        game::mp::ActiveMode()->OnPlayerKilled(attacker, best, kMeleeWeapon, false);
        Publish(attacker, false);
        RecordKill(attacker, best, kMeleeWeapon, false, current_match);
    }
    if (attacker == LocalId()) {
        last_hit.store(uint8_t(HitRegion::Torso));
        last_hit_at.store(now);
    }
    Publish(best, false, HitRegion::Torso, attacker, kMeleeWeapon);
}

// Why the host refuses a guest's grenade, or null. A throw is a native
// projectile spawned on every machine, so it is checked like a shot: the
// thrower alive in play, the hand near the body, a sane velocity, a grenade
// left from this life and not two in under a second.
const char* GrenadeRefusal(uint8_t thrower, const net::coop::EventState& s) {
    constexpr float kMaxThrowSpeed = 60.0f; // m/s
    constexpr uint64_t kGrenadeIntervalMs = 800;
    if (thrower >= net::kMaxPlayers || (net::NetworkManager::Get().IsDedicated() && thrower == 0)) return "thrower";
    if (preparing || match.Phase() != MatchPhase::Playing || s.native_b != current_match) return "match_phase_or_id";
    auto& p = players[thrower];
    if (!p.generation || p.hp <= 0 || p.awaiting_spawn) return "life";
    float speed2 = 0;
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(s.pos[i]) || !std::isfinite(s.dir[i])) return "not_finite";
        speed2 += s.dir[i] * s.dir[i];
    }
    if (speed2 > kMaxThrowSpeed * kMaxThrowSpeed) return "speed";
    float feet[3];
    if (!Feet(thrower, feet)) return "pose";
    float d2 = 0;
    for (int i = 0; i < 3; ++i) { const float d = s.pos[i] - feet[i]; d2 += d * d; }
    if (d2 > 3.5f * 3.5f) return "origin";
    const uint64_t now = Now();
    if (p.last_grenade && now - p.last_grenade < kGrenadeIntervalMs) return "cadence";
    if (!p.grenades) return "none_left";
    --p.grenades;
    p.last_grenade = now;
    return nullptr;
}

void ResolveShot(uint8_t shooter,const net::coop::EventState& s) {
    auto reject=[&](const char* reason){LOGI("pvp: shot shooter=%u result=rejected reason=%s",shooter,reason);};
    const uint64_t now=Now();
    match.Tick(now);
    if(preparing||match.Phase()!=MatchPhase::Playing||s.native_b!=current_match){reject("match_phase_or_id");return;}
    if (shooter >= net::kMaxPlayers) { reject("invalid_shooter"); return; }
    auto& a = players[shooter];
    if (s.start_epoch != active_epoch || !a.generation || s.generation != a.generation || a.hp <= 0) {
        reject("life_or_epoch"); return;
    }
    if (!a.shot_sequence.Consume(s.event_id)) { reject("shot_sequence"); return; }
    if (!a.loadout.ready) { reject("loadout_pending"); return; }
    if (a.awaiting_spawn) { reject("spawn_protection"); return; }
    if (now < a.protect_until) {
        // Attacking ends the shooter's own protection, as it already does on
        // the shooter's machine: rejecting the shot here threw away every shot
        // of the first two seconds while the enemy shot at stayed immune.
        a.protect_until = 0;
        protect_until_view[shooter].store(0);
        LOGI("pvp: spawn_protection cancelled by attack id=%u", shooter);
    }
    if (s.native_a == kMeleeShot) { ResolveMelee(shooter, s, now); return; }
    // Only the weapons the host granted in the player's 2-slot match inventory:
    // a client cannot fire a gun it never received or already retired.
    if (!a.granted_slots.Contains(s.extra)) { reject("not_granted"); return; }
    const uint32_t entry = WeaponEntryFromWire(s.extra);
    if (!entry) { reject("weapon"); return; }
    const uint32_t def = R32(entry + 8);
    const float maximum=def?G<float>(def+0x14):0, base=def?G<float>(def+0x18):0, minimum=def?G<float>(def+0x1C):0;
    if (!std::isfinite(maximum)||!std::isfinite(base)||!std::isfinite(minimum)||maximum<=0||base<=0||minimum<0||minimum>1) {
        reject("weapon_data"); return;
    }
    uint32_t equipped = 0;
    if (shooter > 0) {
        net::PlayerSample sample;
        const uint32_t state_weapon =
            (net::NetworkManager::Get().GetPlayerState(shooter, &sample) && sample.has_state) ? sample.state.weapon_id : 0;
        equipped = ResolveRemoteEquippedWeapon(a.equipped_weapon, state_weapon);
    } else {
        const uint32_t world = R32(layout::kWorld);
        if (world) equipped = WeaponWireId(R32(world+layout::kWorldPlayer+0x29C));
    }
    if (!EquippedShotMatches(s.extra, equipped)) { reject("equipped_weapon"); return; }
    // A bucket of a few shots refilled at the weapon's fastest rate: shots that
    // arrive together in one host frame (jitter, the guest's command batch) are
    // the weapon's real cadence, not a cheat; a faster stream runs it dry.
    // Checked after weapon/equipped validation and never mutates on rejection.
    if (!a.cadence.Consume(now, MinShotIntervalMs(s.extra))) { reject("cadence"); return; }
    float own[3];
    if (!Feet(shooter, own)) { reject("pose"); return; }
    float d2 = 0;
    for (int i = 0; i < 3; ++i) { const float d = s.pos[i] - own[i]; d2 += d*d; }
    if (!std::isfinite(d2) || d2 > 9) { reject("origin"); return; }

    uint8_t best_victim = 255;
    HitRegion best_region = HitRegion::None;
    float best_range = maximum;
    float best_feet[3]{};

    const uint8_t present_mask = net::NetworkManager::Get().GetPresentMask();
    for (uint8_t victim = 0; victim < net::kMaxPlayers; ++victim) {
        if (victim == shooter) continue;
        if (net::NetworkManager::Get().IsDedicated() && victim == 0) continue;
        if (!(present_mask & (1u << victim))) continue;
        if (!game::mp::ActiveMode()->CanDamage(shooter, victim)) continue; // Friendly fire disabled in team modes
        auto& b = players[victim];
        if (!b.generation || b.hp <= 0 || b.awaiting_spawn || now < b.protect_until) continue;

        float feet[3];
        if (!Feet(victim, feet)) continue;

        float bones[25][3];
        bool rig = false;
        if (victim == LocalId()) {
            const uint32_t world = R32(layout::kWorld);
            rig = world && Body::Get().LocalHitBones(world + layout::kWorldPlayer, bones);
        } else {
            rig = BodyManager::HitBones(victim, bones);
        }

        HitRegion region = HitRegion::None;
        float range = maximum;

        if (rig) {
            region = RayBones(s.pos, s.dir, bones, best_range, &range);
        } else {
            // Synthesize proxy hit volumes (Head, Torso, Legs) around feet
            float head_a[3] = {feet[0], feet[1] + 1.52f, feet[2]};
            float head_b[3] = {feet[0], feet[1] + 1.75f, feet[2]};
            float torso_a[3] = {feet[0], feet[1] + 0.85f, feet[2]};
            float torso_b[3] = {feet[0], feet[1] + 1.45f, feet[2]};
            float legs_a[3] = {feet[0], feet[1] + 0.05f, feet[2]};
            float legs_b[3] = {feet[0], feet[1] + 0.85f, feet[2]};

            float t = 0;
            if (RayCapsule(s.pos, s.dir, head_a, head_b, 0.13f, best_range, &t)) {
                range = t; region = HitRegion::Head;
            } else if (RayCapsule(s.pos, s.dir, torso_a, torso_b, 0.24f, best_range, &t)) {
                range = t; region = HitRegion::Torso;
            } else if (RayCapsule(s.pos, s.dir, legs_a, legs_b, 0.20f, best_range, &t)) {
                range = t; region = HitRegion::Leg;
            }
        }

        if (region != HitRegion::None && range < best_range) {
            // Check wall occlusion
            float impact[3];
            for (int i = 0; i < 3; ++i) impact[i] = s.pos[i] + s.dir[i] * range;
            float obstruction[3]{};
            uint32_t victim_actor = 0;
            if (auto* b = BodyManager::GetBodyForPlayer(victim)) victim_actor = b->Actor();
            if (Trace(s.pos, impact, obstruction, victim_actor)) {
                float span2 = 0;
                for (int i = 0; i < 3; ++i) { float d = obstruction[i] - s.pos[i]; span2 += d*d; }
                if (span2 < (range - 0.2f) * (range - 0.2f)) continue; // Obstructed by wall
            }
            best_range = range;
            best_region = region;
            best_victim = victim;
            std::copy_n(feet, 3, best_feet);
        }
    }

    if (best_victim == 255 || best_region == HitRegion::None) {
        reject("miss");
        return;
    }

    auto& b = players[best_victim];
    const float damage = std::clamp(base * (minimum + (1 - minimum) * std::clamp(1 - best_range / maximum, 0.f, 1.f)) * RegionDamage(best_region), 1.f, 100.f);
    b.hp = std::max(0.f, b.hp - damage);
    b.regeneration.Damaged(now);
    b.last_attacker = shooter; b.last_damaged_at = now;
    game::mp::audio::VoiceManager::Get().OnPlayerDamaged(best_victim, b.hp, damage, best_feet);
    LOGI("pvp: shot shooter=%u target=%u result=hit weapon=%u damage=%.2f hp=%.2f range=%.2f region=%s multiplier=%.2f match=%u shot=%u",
         shooter, best_victim, s.extra, damage, b.hp, best_range, RegionName(best_region), RegionDamage(best_region), current_match, s.event_id);
    if (b.hp == 0) {
        match.Eliminate(current_match, shooter, best_victim, b.generation, now);
        b.has_death = true;
        std::copy_n(best_feet, 3, b.death_position);
        a.kills++;
        b.deaths++;
        b.respawn_at = now + game::mp::ActiveMode()->GetRespawnDelayMs(best_victim);
        game::mp::ActiveMode()->OnPlayerKilled(shooter, best_victim, s.extra, best_region == HitRegion::Head);
        Publish(shooter, false);
        RecordKill(shooter, best_victim, s.extra, best_region == HitRegion::Head, current_match);
    }
    if (shooter == LocalId()) {
        last_hit.store(uint8_t(best_region));
        last_hit_at.store(now);
    }
    Publish(best_victim, false, best_region, shooter, s.extra);
}

bool LoadoutAvailable(uint32_t id) {
    const auto* spec=LoadoutWeaponOf(id);
    const uint32_t entry=spec?WeaponEntryFromWire(id):0;
    return entry&&R32(entry)==spec->key_a&&R32(entry+4)==spec->key_b&&R32(entry+8);
}
void LocalArmoryReply(uint16_t status,uint32_t remaining) {
    if(status==3){
        if(!armory_moved.load()){armory_until.store(Now()+remaining);loadout_visible.store(true);loadout_stage.store(1);}
    }else if(status==5){
        loadout_visible.store(false);
        if(!armory_moved.load())armory_until.store(remaining?Now()+remaining:0);
    }else if(status==2){sent_loadout_request=players[LocalId()].loadout.confirmed_request;loadout_stage.store(4);}
}
void LoadoutReply(uint8_t id,uint32_t generation,uint32_t request,uint32_t weapon,uint16_t status) {
    net::coop::Event event;
    event.state.start_epoch=active_epoch;event.state.event_type=uint8_t(net::coop::EventType::PvpLoadoutState);
    event.state.native_b=current_match;event.state.event_id=id;event.state.generation=generation;
    event.state.native_a=request;event.state.extra=weapon;event.state.flags=status;
    event.state.radius=float(players[id].armory.Remaining(Now()));
    Adapter::Get().Session().PublishEvent(event);
    if(id==LocalId())LocalArmoryReply(status,uint32_t(event.state.radius));
}
void CheckArmoryMovement(uint8_t id) {
    auto& p=players[id];if(!p.loadout.ready||p.armory.moved)return;
    float feet[3];if(!ArmoryFeet(id,feet))return;
    const float dx=feet[0]-p.armory_anchor[0],dz=feet[2]-p.armory_anchor[2];
    if(dx*dx+dz*dz>.0016f){
        p.armory.Move();LoadoutReply(id,p.generation,0,0,5);
        LOGI("pvp: armory result=disabled id=%u generation=%u reason=movement",id,p.generation);
    }
}
void LoadoutCommand(uint8_t id,const net::coop::EventState& command) {
    auto& p=players[id];
    if(command.start_epoch!=active_epoch||command.native_b!=current_match||command.generation!=p.generation||p.hp<=0||
       (!preparing&&match.Phase()!=MatchPhase::Playing&&match.Phase()!=MatchPhase::Countdown))return;
    if(p.awaiting_spawn && command.generation == p.generation) {
        p.awaiting_spawn = false;
        p.protect_until = Now() + 2000;
        p.spawn_retries = 0;
        LOGI("pvp: spawn result=loadout_confirmed id=%u generation=%u", id, p.generation);
    }
    CheckArmoryMovement(id);
    if(command.flags==2){
        const bool allowed=p.loadout.ready&&p.armory.Open(Now());
        LoadoutReply(id,p.generation,0,0,allowed?3:5);
        LOGI("pvp: armory result=%s id=%u generation=%u remaining=%u",allowed?"opened":"refused",id,p.generation,p.armory.Remaining(Now()));
        return;
    }
    if(command.flags==3||command.flags==4){
        if(command.flags==3)p.armory.Move();else p.armory.Close();
        LoadoutReply(id,p.generation,0,0,5);
        LOGI("pvp: armory result=closed id=%u generation=%u reason=%s",id,p.generation,command.flags==3?"movement":"key");return;
    }
    if(command.flags==0){
        // A new life keeps the weapons carried in this match's 2-slot native
        // inventory; any other gun the client claims falls back to the starting kit.
        uint32_t weapon=command.extra;
        if(!p.loadout.ready&&weapon!=kStartingWeapon&&
           !p.granted_slots.Contains(weapon)&&weapon!=p.last_authorized_weapon){
            LOGI("pvp: loadout result=reset id=%u generation=%u asked=%u weapon=%u",id,p.generation,weapon,kStartingWeapon);
            weapon=kStartingWeapon;
        }
        if((p.loadout.ready&&!p.armory.CanSelect())||!LoadoutAvailable(weapon)||
           !p.loadout.Select(command.generation,command.native_a,weapon,p.armory.CanSelect())){
            LoadoutReply(id,p.generation,command.native_a,weapon,2);return;
        }
        p.last_authorized_weapon=p.loadout.weapon;
        p.loadout_ack=false;
        LoadoutReply(id,p.generation,p.loadout.request,p.loadout.weapon,0);
        LOGI("pvp: loadout result=granted id=%u generation=%u request=%u weapon=%u",id,p.generation,p.loadout.request,p.loadout.weapon);
    }else if(command.flags==1&&p.loadout.Matches(command.generation,command.native_a,command.extra)){
        p.loadout_ack=true;
        p.kept_weapon_hint=command.reserved;
        p.granted_slots.Equip(p.loadout.weapon,p.kept_weapon_hint);
        p.equipped_weapon=p.loadout.weapon;
    }else if(command.flags==5&&(p.loadout.ready||p.loadout_ack)&&p.granted_slots.Contains(command.extra)){
        p.equipped_weapon=command.extra;
        LOGI("pvp: loadout result=switched id=%u generation=%u weapon=%u",id,p.generation,command.extra);
    }
}
void ConfirmLoadouts() {
    const uint8_t present_mask = net::NetworkManager::Get().GetPresentMask();
    for(uint8_t id=0;id<net::kMaxPlayers;++id){
        if (!(present_mask & (1u << id))) continue;
        auto& p=players[id];if(!p.loadout_ack||p.loadout.confirmed_request==p.loadout.request||p.hp<=0||p.awaiting_spawn)continue;
        p.granted_slots.Equip(p.loadout.weapon,p.kept_weapon_hint);
        if(!p.equipped_weapon)p.equipped_weapon=p.loadout.weapon;
        const bool initial=!p.loadout.ready;
        p.loadout.Confirm(p.generation,p.loadout.request,p.loadout.weapon);
        if(initial){
            p.protect_until=Now()+2000;p.armory.Reset(Now());ArmoryFeet(id,p.armory_anchor);
            if(id==LocalId())armory_until.store(p.armory.until);
        }
        p.armory.Close();
        LoadoutReply(id,p.generation,p.loadout.request,p.loadout.weapon,1);
        LOGI("pvp: loadout result=confirmed id=%u generation=%u request=%u weapon=%u",id,p.generation,p.loadout.request,p.loadout.weapon);
    }
}
// Use the native asynchronous resource/equip state machine. It owns both
// first-person buffers and the weapon pool; no fabricated actor or pickup.
void BeginNativeLoadout(uint32_t player,uint32_t id) {
    game::coop::BeginNativeLoadout(player, id);
}
bool NativeLoadoutReady(uint32_t player,uint32_t id) {
    return game::coop::NativeLoadoutReady(player, id);
}
void SyncLocalEquippedWeapon(uint32_t player, uint8_t id, const Player& p, uint32_t explicit_weapon = 0) {
    if (!p.loadout.ready || p.hp <= 0 || !p.generation || !player) return;
    const uint32_t held = explicit_weapon ? explicit_weapon : WeaponWireId(R32(player + 0x29C));
    if (!held || !LoadoutWeaponOf(held)) return;
    if (synced_equipped_life == p.generation && synced_equipped_weapon == held) return;
    net::coop::Event event;
    auto& s = event.state;
    s.start_epoch = active_epoch;
    s.event_type = uint8_t(net::coop::EventType::PvpLoadoutCommand);
    s.flags = 5;
    s.native_b = current_match;
    s.generation = p.generation;
    s.extra = held;
    s.damage_type = id;
    if (id == 0) {
        LoadoutCommand(0, s);
        synced_equipped_life = p.generation;
        synced_equipped_weapon = held;
    } else if (Adapter::Get().Session().SubmitCommand(event)) {
        synced_equipped_life = p.generation;
        synced_equipped_weapon = held;
    }
}
void TickLocalLoadout(uint32_t player) {
    if(!Enabled())return;
    const uint8_t id=LocalId();auto& p=players[id];
    if(p.hp<=0||!p.generation||(!preparing&&MatchStatus().phase==uint32_t(MatchPhase::Finished))){
        loadout_stage.store(0);loadout_visible.store(false);equipment_pending.store(false);armory_until.store(0);return;
    }
    game::coop::ArenaStartingKit(player,active_epoch^(current_match<<16));
    if(ui_life!=p.generation){
        ui_life=p.generation;loadout_choice.store(0);loadout_stage.store(2);
        loadout_visible.store(false);equipment_pending.store(true);armory_moved.store(false);
        armory_until.store(0);armory_command.store(0);sent_loadout_request=0;applied_loadout_request=acked_loadout_request=0;
        synced_equipped_life=0;synced_equipped_weapon=0;
        RefillPlayerGrenades(player);
        game::coop::RefillInventory(player); // a new life: both guns full again
        stand_after_spawn.store(Now()+1500); // a life never starts crouched
    }
    {
        float feet[3];
        local_crouched.store(Feet(id,feet)&&!coop::jump::IsAirborne()&&
                             G<float>(player+0x104)-feet[1]<coop::stance::kCrouchEyeHeight);
    }
    if(id==0)for(uint8_t peer=0;peer<net::kMaxPlayers;++peer)CheckArmoryMovement(peer);
    uint32_t command=armory_command.exchange(0);
    if(command){
        net::coop::Event event;auto& s=event.state;
        s.start_epoch=active_epoch;s.event_type=uint8_t(net::coop::EventType::PvpLoadoutCommand);
        s.native_b=current_match;s.generation=p.generation;s.flags=uint16_t(command);
        s.damage_type=id;
        if(id==0)LoadoutCommand(0,s);else if(!Adapter::Get().Session().SubmitCommand(event))armory_command.store(command);
    }
    if(p.loadout.ready&&p.loadout.confirmed_request==p.loadout.request&&
       (!sent_loadout_request||sent_loadout_request==p.loadout.confirmed_request)){
        equipment_pending.store(false);equipped_loadout.store(p.loadout.weapon);
        if(loadout_stage.load()!=1&&loadout_stage.load()!=4){loadout_stage.store(0);loadout_visible.store(false);}
        SyncLocalEquippedWeapon(player,id,p);
    }
    uint32_t selected=loadout_choice.exchange(0);
    static const std::array<uint32_t,2> test=[] {
        std::array<uint32_t,2> ids{};const char* v=dev::Env("BLACK_PVP_TEST_LOADOUT");
        if(v){if(std::sscanf(v,"%u,%u",&ids[0],&ids[1])==1)ids[1]=ids[0];}return ids;
    }();
    // A spawn is playable without opening the optional menu. A match's first
    // life starts with the pistol (TDM's kit; the cemetery's level hands out
    // an Uzi and a gun bought last match would carry over); later lives keep
    // the current allowed weapon, as in 0.4.1. Tests may force a default kit.
    if(!selected&&!p.loadout.request&&!sent_loadout_request&&loadout_stage.load()==2){
        const uint32_t match_key=active_epoch^(current_match<<16);
        const bool first_life=pistol_match_key!=match_key;
        selected=test[0]?test[(p.generation-1)%2]:first_life?1u:WeaponWireId(R32(player+0x29C));
        if(!LoadoutWeaponOf(selected))selected=1;
        pistol_match_key=match_key;
    }
    if(selected){
        if(++local_loadout_sequence==0)++local_loadout_sequence;
        net::coop::Event event;auto& s=event.state;
        s.start_epoch=active_epoch;s.event_type=uint8_t(net::coop::EventType::PvpLoadoutCommand);
        s.native_b=current_match;s.generation=p.generation;s.native_a=local_loadout_sequence;s.extra=selected;
        s.damage_type=id;
        sent_loadout_request=local_loadout_sequence;loadout_stage.store(2);equipment_pending.store(true);
        if(id==0)LoadoutCommand(0,s);
        else if(!Adapter::Get().Session().SubmitCommand(event)){loadout_choice.store(selected);}
    }
    if(!p.loadout.request||p.loadout.confirmed_request==p.loadout.request)return;
    if(applied_loadout_request!=p.loadout.request){
        applied_loadout_request=p.loadout.request;acked_loadout_request=0;equip_started_at=Now();loadout_stage.store(3);
    }
    if(acked_loadout_request==p.loadout.request)return;
    BeginNativeLoadout(player,p.loadout.weapon);
    if(!NativeLoadoutReady(player,p.loadout.weapon)){
        if(Now()-equip_started_at>15000){loadout_stage.store(4);loadout_visible.store(true);}
        return;
    }
    net::coop::Event event;auto& s=event.state;
    s.start_epoch=active_epoch;s.event_type=uint8_t(net::coop::EventType::PvpLoadoutCommand);s.flags=1;
    s.native_b=current_match;s.generation=p.generation;s.native_a=p.loadout.request;s.extra=p.loadout.weapon;
    s.reserved=static_cast<uint16_t>(game::coop::NativeOtherWeaponWireId(player,p.loadout.weapon));
    s.damage_type=id;
    if(id==0)LoadoutCommand(0,s);else if(!Adapter::Get().Session().SubmitCommand(event))return;
    synced_equipped_life=p.generation;synced_equipped_weapon=p.loadout.weapon;
    acked_loadout_request=p.loadout.request;loadout_stage.store(2);
    LOGI("pvp: loadout result=equipped id=%u generation=%u request=%u weapon=%u",id,p.generation,p.loadout.request,p.loadout.weapon);
}

}

bool StandPulse() {
    if(!Enabled())return false;
    const uint64_t until=stand_after_spawn.load();
    if(!until)return false;
    const uint64_t now=Now();
    // the player crouching on purpose, or the window over: nothing to undo
    if(now>until||input::CrouchHeld()){stand_after_spawn.store(0);return false;}
    if(!local_crouched.load())return false;
    if(now-g_stand_pulse_last<400)return false; // one tap, then give the stand-up time to show
    g_stand_pulse_last=now;
    LOGI("pvp: stance result=stand reason=spawn");
    return true;
}

bool Queue(const net::coop::Event& event) {
    const auto type=net::coop::EventType(event.state.event_type);
    if(type!=net::coop::EventType::PvpShot && type!=net::coop::EventType::PvpPlayer &&
       type!=net::coop::EventType::PvpMatch && type!=net::coop::EventType::PvpRematch &&
       type!=net::coop::EventType::PvpLoadoutCommand && type!=net::coop::EventType::PvpLoadoutState &&
       type!=net::coop::EventType::GrenadeThrow && type!=net::coop::EventType::PvpSpawnAck &&
       type!=net::coop::EventType::PvpTeamSwitch)return false;
    if(!Enabled())return true;
    if (type != net::coop::EventType::GrenadeThrow) {
        const bool command=type==net::coop::EventType::PvpShot||type==net::coop::EventType::PvpRematch||
                           type==net::coop::EventType::PvpLoadoutCommand||type==net::coop::EventType::PvpSpawnAck||
                           type==net::coop::EventType::PvpTeamSwitch;
        if ((LocalId()==0)!=command) return true;
    }
    std::lock_guard<std::mutex> lock(inbox_mutex);
    if(inbox.size()<128)inbox.push_back(event);
    return true;
}
uint32_t LocalShotCount(){return local_shot_count.load(std::memory_order_acquire);}
void LocalShot(uint32_t player,uint32_t definition) {
    if(!Enabled()||!definition||!CanPlay()||!Ready())return;
    std::lock_guard<std::recursive_mutex> state_lock(g_pvp_state_mutex);
    if(!Enabled()||!definition||!CanPlay()||!Ready()||active_epoch!=Adapter::Get().Session().GetStartEpoch())return;
    uint32_t shot_id = local_shot_count.load(std::memory_order_relaxed) + 1;
    if (shot_id == 0) ++shot_id; // zero is never a shot identity
    local_shot_count.store(shot_id, std::memory_order_release);
    const uint8_t id=LocalId();
    if(players[id].protect_until > 0) {
        players[id].protect_until = 0;
        protect_until_view[id].store(0);
        LOGI("pvp: spawn_protection cancelled by weapon discharge id=%u", id);
    }
    const uint32_t manager=kernel::R32(0x002D12D0),catalogue=manager?kernel::R32(manager):0;
    const uint32_t count=catalogue?kernel::G<uint8_t>(catalogue+1):0,entries=catalogue?kernel::R32(catalogue+4):0;
    uint32_t weapon=0;
    for(uint32_t i=0;entries&&i<count;++i)if(kernel::R32(entries+i*0x20+8)==definition){weapon=i+1;break;}
    if(!weapon){
        LOGW("pvp: fire result=rejected reason=unknown_definition definition=%08X",definition);
        return;
    }
    net::coop::Event e;
    e.state.start_epoch=active_epoch;e.state.event_type=uint8_t(net::coop::EventType::PvpShot);
    e.state.native_b=current_match;e.state.event_id=shot_id;
    e.state.damage_type=id;
    e.state.generation=players[id].generation;e.state.native_a=0;e.state.extra=weapon;
    float norm=0;
    for(int i=0;i<3;++i){e.state.pos[i]=kernel::G<float>(player+0x100+4*i);e.state.dir[i]=kernel::G<float>(player+0xF0+4*i);norm+=e.state.dir[i]*e.state.dir[i];}
    if(!std::isfinite(norm)||norm<0.5f)return;
    for(float& v:e.state.dir)v/=std::sqrt(norm);
    float spread_dir[3];
    game::coop::jump::ApplyShotSpread(e.state.dir, spread_dir);
    std::copy_n(spread_dir, 3, e.state.dir);
    if(id>0)SyncLocalEquippedWeapon(player,id,players[id],WeaponWireId(kernel::R32(player+0x29C)));
    if(id==0)ResolveShot(0,e.state);else Adapter::Get().Session().SubmitCommand(e);
    LOGI("pvp: fire side=%s weapon=%u generation=%u shot=%u",id==0?"host":"guest",weapon,e.state.generation,e.state.event_id);
}
static std::atomic<bool> melee_request{false};
void LocalMelee(){if(Enabled())melee_request.store(true);}
namespace {
// Engine thread: the swing the input saw, as a command to the host.
void SubmitMelee(uint32_t player) {
    if(!melee_request.exchange(false)||!CanPlay()||!Ready()||Health(LocalId())<=0||
       active_epoch!=Adapter::Get().Session().GetStartEpoch())return;
    uint32_t shot_id = local_shot_count.load(std::memory_order_relaxed) + 1;
    if (shot_id == 0) ++shot_id;
    local_shot_count.store(shot_id, std::memory_order_release);
    const uint8_t id=LocalId();
    net::coop::Event e;
    e.state.start_epoch=active_epoch;e.state.event_type=uint8_t(net::coop::EventType::PvpShot);
    e.state.native_b=current_match;e.state.event_id=shot_id;
    e.state.damage_type=id;e.state.generation=players[id].generation;
    e.state.native_a=kMeleeShot;e.state.extra=WeaponWireId(R32(player+0x29C));
    float norm=0;
    for(int i=0;i<3;++i){e.state.pos[i]=G<float>(player+0x100+4*i);e.state.dir[i]=G<float>(player+0xF0+4*i);norm+=e.state.dir[i]*e.state.dir[i];}
    if(!std::isfinite(norm)||norm<0.5f)return;
    for(float& v:e.state.dir)v/=std::sqrt(norm);
    if(id==0)ResolveShot(0,e.state);else Adapter::Get().Session().SubmitCommand(e);
    LOGI("pvp: melee side=%s generation=%u shot=%u",id==0?"host":"guest",e.state.generation,e.state.event_id);
}
}
float Health(uint8_t id){return id<net::kMaxPlayers?health_view[id].load():0;}
uint32_t ProtectionRemaining(uint8_t id){
    if(id>=net::kMaxPlayers)return 0;
    const uint64_t now=Now();
    const uint64_t until=protect_until_view[id].load();
    return (now<until)?static_cast<uint32_t>(until-now):0;
}
uint32_t Kills(uint8_t id){return id<net::kMaxPlayers?kills_view[id].load():0;}
uint32_t Deaths(uint8_t id){return id<net::kMaxPlayers?deaths_view[id].load():0;}
uint32_t Generation(uint8_t id){return id<net::kMaxPlayers?generations_view[id].load():0;}
static std::atomic<bool> enemy_los{false};
static std::atomic<uint8_t> enemy_visible_mask{0};
bool EnemyLineOfSight(){return enemy_los.load(std::memory_order_relaxed);}
bool EnemyVisible(uint8_t id){return id<net::kMaxPlayers&&(enemy_visible_mask.load(std::memory_order_relaxed)&(1u<<id));}
bool DeathPosition(uint8_t id,float out[3]){
    std::lock_guard<std::recursive_mutex> state_lock(g_pvp_state_mutex);
    if(id>=net::kMaxPlayers||players[id].hp>0||!players[id].generation||!players[id].has_death)return false;
    std::copy_n(players[id].death_position,3,out);return true;
}
void RequestSlay(uint8_t player){g_slay_requested_at.store(Now());g_slay_request.store(int(player));}
bool LocalDeathActive(){
    std::lock_guard<std::recursive_mutex> state_lock(g_pvp_state_mutex);
    float feet[3];
    return Enabled()&&Ready()&&active_epoch==Adapter::Get().Session().GetStartEpoch()&&
           DeathPosition(LocalId(),feet);
}
uint32_t BeginDeathCamera(uint32_t camera,float saved[16]){
    std::lock_guard<std::recursive_mutex> state_lock(g_pvp_state_mutex);
    if(!LocalDeathActive()){
        if(g_death_view.active)LOGI("pvp: death_camera state=restored id=%u generation=%u",LocalId(),Generation(LocalId()));
        g_death_view={};return 0;
    }
    // Same world-perspective filter as CaptureMultiplayerCamera. Viewmodel
    // and HUD camera passes must keep their own transforms/projections.
    if(!camera||!mem::IsCommitted(camera+0x88)||
       kernel::R32(camera+0x14)==2||kernel::G<float>(camera+0x70)>2.5f)return 0;
    auto& ctx=kernel::CurrentContext();const auto original=ctx;
    const uint32_t frame=kernel::R32(camera+4);
    if(!frame||!mem::IsCommitted(frame+0xA0))return 0;
    const uint32_t matrix=kernel::CallGuest(ctx,0x0002F760,{frame});ctx=original;
    if(!matrix||!mem::IsCommitted(matrix+63))return 0;
    std::memcpy(saved,kernel::HostPtr(matrix),64);
    for(int i=0;i<16;++i)if(!std::isfinite(saved[i]))return 0;
    const uint32_t world=kernel::R32(layout::kWorld),life=Generation(LocalId());
    if(!g_death_view.active||g_death_view.epoch!=active_epoch||g_death_view.world!=world||g_death_view.life!=life){
        g_death_view={};g_death_view.active=true;g_death_view.epoch=active_epoch;g_death_view.world=world;g_death_view.life=life;g_death_view.since=Now();
        std::copy_n(saved,16,g_death_view.start.begin());
        float feet[3],hit[3],bottom[3]={saved[12],saved[13]-4.f,saved[14]};
        DeathPosition(LocalId(),feet);g_death_view.floor_eye=feet[1]+0.24f;
        if(Trace(saved+12,bottom,hit))g_death_view.floor_eye=hit[1]+0.24f;
        LOGI("pvp: death_camera state=falling id=%u generation=%u eye_y=%.3f floor_eye=%.3f",LocalId(),life,saved[13],g_death_view.floor_eye);
    }
    const float seconds=float(Now()-g_death_view.since)*0.001f;
    const auto pose=DeathCameraPose(g_death_view.start,g_death_view.floor_eye,seconds);
    std::memcpy(kernel::HostPtr(matrix),pose.data(),64);
    if(!g_death_view.settled&&seconds>=kDeathCameraFallSeconds){
        g_death_view.settled=true;LOGI("pvp: death_camera state=settled id=%u generation=%u eye_y=%.3f",LocalId(),life,pose[13]);
    }
    return matrix;
}
const char* HitFeedback(){
    if(Now()-last_hit_at.load()>1400)return nullptr;
    switch(HitRegion(last_hit.load())){case HitRegion::Head:return "HEADSHOT  x2";
        case HitRegion::Torso:return "TORSO  x1";case HitRegion::Arm:return "ARM  x0.75";
        case HitRegion::Leg:return "LEG  x0.75";default:return nullptr;}
}
bool LastHit(bool* headshot,uint32_t* age_ms){
    const uint64_t at=last_hit_at.load();
    const uint8_t region=last_hit.load();
    if(!at||region==uint8_t(HitRegion::None))return false;
    const uint64_t age=Now()-at;
    if(age>5000)return false;
    if(headshot)*headshot=region==uint8_t(HitRegion::Head);
    if(age_ms)*age_ms=uint32_t(age);
    return true;
}
bool ChoosingLoadout(){return loadout_visible.load()&&Enabled()&&net::NetworkManager::Get().IsConnected()&&
    Adapter::Get().Session().GetPhase()==net::coop::Phase::InMission;}
void RequestArmory(){
    if(!Enabled()||equipment_pending.load())return;
    if(loadout_visible.load()){loadout_visible.store(false);armory_command.store(4);}
    else if(!armory_moved.load()&&Now()<armory_until.load())armory_command.store(2);
}
void ArmoryMovement(){
    if(!Enabled()||!can_play.load()||(!armory_until.load()&&!loadout_visible.load())||armory_moved.exchange(true))return;
    armory_until.store(0);loadout_visible.store(false);armory_command.store(3);
}
uint32_t ArmoryRemaining(){const uint64_t now=Now(),until=armory_until.load();return !armory_moved.load()&&now<until?uint32_t(until-now):0;}
bool SelectLoadout(uint32_t weapon){
 const auto stage=loadout_stage.load();
 if(!ChoosingLoadout()||(stage!=1&&stage!=4)||!LoadoutWeaponOf(weapon))return false;
 loadout_stage.store(2);loadout_choice.store(weapon);return true;
}
uint32_t LoadoutStage(){return loadout_stage.load();}
void DrawLoadoutMenu(){
    if(Enabled()&&input::ActionPressed("armory"))RequestArmory();
    const bool open=ChoosingLoadout();
    if(!open){if(g_loadout_menu_was_open)ImGui::GetIO().MouseDrawCursor=false;g_loadout_menu_was_open=false;return;}
    if(!g_loadout_menu_was_open)input::ReleaseCursor();g_loadout_menu_was_open=true;
    ImGui::GetIO().MouseDrawCursor=true;
    const auto* viewport=ImGui::GetMainViewport();
    // Subtle tactical veil matching the F10 menu identity.
    ImGui::GetBackgroundDrawList()->AddRectFilled(
        viewport->Pos, ImVec2(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y),
        ImGui::ColorConvertFloat4ToU32(app::theme::kBgVeil));
    const float width=std::min(980.f,viewport->WorkSize.x-32.f);
    const float height=std::min(580.f,viewport->WorkSize.y-32.f);
    ImGui::SetNextWindowPos(viewport->GetWorkCenter(),ImGuiCond_Always,ImVec2(.5f,.5f));
    ImGui::SetNextWindowSize(ImVec2(width,height),ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg,app::theme::kPanel);
    ImGui::PushStyleColor(ImGuiCol_Border,app::theme::kLine);
    ImGui::PushStyleColor(ImGuiCol_Separator,app::theme::kLine);
    ImGui::PushStyleColor(ImGuiCol_Text,app::theme::kText);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,1.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(22,18));
    if(ImGui::Begin("Arsenal PvP",nullptr,ImGuiWindowFlags_NoCollapse|ImGuiWindowFlags_NoResize|ImGuiWindowFlags_NoMove|ImGuiWindowFlags_NoTitleBar)){
        const uint32_t stage=loadout_stage.load();
        const uint32_t pending_choice=loadout_choice.load();
        const uint32_t equipped_id=equipped_loadout.load();
        const bool selecting=stage==1||stage==4;
        const std::string armory_key=input::ActionKeys("armory");
        ImGui::TextColored(app::theme::kGold,"%s",app::Ui("ARSENAL / TEAM DEATHMATCH").c_str());
        ImGui::SameLine();
        ImGui::TextColored(app::theme::kMuted,"  ·  %s",app::Ui("FREE LOADOUT").c_str());
        ImGui::TextColored(app::theme::kMuted,"[%s] %s",armory_key.c_str(),
            app::Ui("Buy a weapon at spawn · closes when you move",false).c_str());
        ImGui::Separator();ImGui::Spacing();
        if(stage==4)ImGui::TextColored(app::theme::kDanger,"%s",app::Ui("Unable to equip. Choose another weapon.",false).c_str());
        else if(!selecting)ImGui::TextColored(app::theme::kAlly,"%s",app::Ui(stage==3?"Preparing weapon...":"Waiting for host confirmation...",false).c_str());
        else ImGui::TextColored(app::theme::kMuted,"%s",app::Ui("The same arsenal is available to both teams.",false).c_str());
        ImGui::Spacing();
        const float list_height=std::max(90.f,height-ImGui::GetCursorPosY()-86.f);
        constexpr const char* names[]={"PISTOLS","SMGs","RIFLES"};
        if(ImGui::BeginTable("armory_categories",3,ImGuiTableFlags_SizingStretchSame)){
            for(uint32_t category=0;category<3;++category){
                ImGui::TableNextColumn();ImGui::PushID(int(category));
                uint32_t count=0;for(const auto& weapon:kLoadoutWeapons)if(uint32_t(weapon.category)==category)++count;
                ImGui::TextColored(app::theme::kGold,"%s",app::Ui(names[category]).c_str());
                ImGui::SameLine();ImGui::TextColored(app::theme::kMuted,"(%u)",count);
                ImGui::Separator();
                ImGui::BeginChild("weapons",ImVec2(0,list_height),false);
                for(const auto& spec:kLoadoutWeapons){
                    if(uint32_t(spec.category)!=category)continue;
                    ImGui::PushID(int(spec.id));
                    const ImVec2 pos=ImGui::GetCursorScreenPos(),size(ImGui::GetContentRegionAvail().x,74);
                    ImGui::BeginDisabled(!selecting);
                    const bool pressed=ImGui::InvisibleButton("equip",size);
                    const bool hovered=ImGui::IsItemHovered();
                    ImGui::EndDisabled();
                    const bool equipped=spec.id==equipped_id;
                    const bool pending=!selecting&&spec.id==pending_choice;
                    auto* draw=ImGui::GetWindowDrawList();
                    const ImVec2 max(pos.x+size.x,pos.y+size.y);
                    const ImU32 fill=hovered&&selecting?IM_COL32(46,55,41,255):app::theme::kRaisedU32;
                    const ImU32 border=equipped?app::theme::kGoldU32:pending?app::theme::kAllyU32:hovered&&selecting?app::theme::kGoldU32:app::theme::kLineU32;
                    draw->AddRectFilled(pos,max,fill,2.0f);
                    draw->AddRect(pos,max,border,2.0f);
                    if(equipped||pending){
                        draw->AddRectFilled(pos,ImVec2(pos.x+3.0f,max.y),equipped?app::theme::kGoldU32:app::theme::kAllyU32,0.0f);
                    }
                    // Weapon catalog names stay authentic and untranslated.
                    draw->AddText(ImVec2(pos.x+14,pos.y+13),selecting||equipped||pending?IM_COL32(241,239,228,255):IM_COL32(140,145,134,255),spec.name);
                    const std::string status_label=equipped?app::Ui("EQUIPPED")
                        :pending?app::Ui(stage==3?"PREPARING...":"CONFIRMING...")
                        :app::Ui("SELECT");
                    const ImU32 status_col=equipped?app::theme::kGoldU32:pending?app::theme::kAllyU32:IM_COL32(176,181,164,255);
                    draw->AddText(ImVec2(pos.x+14,pos.y+44),status_col,status_label.c_str());
                    const std::string free_label=app::Ui("FREE");
                    const float label_width=ImGui::CalcTextSize(free_label.c_str()).x;
                    if(size.x>210)draw->AddText(ImVec2(pos.x+size.x-label_width-14,pos.y+44),IM_COL32(147,163,143,220),free_label.c_str());
                    if(pressed&&selecting)SelectLoadout(spec.id);
                    ImGui::PopID();ImGui::Spacing();
                }
                ImGui::EndChild();ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::Separator();
        if(const uint32_t remaining=ArmoryRemaining()) {
            ImGui::TextColored(app::theme::kMuted,"%s: %u s",app::Ui("ARMORY",false).c_str(),(remaining+999)/1000);
        } else {
            ImGui::TextColored(app::theme::kMuted,"%s",app::Ui("The opening window has expired. You may finish this selection.",false).c_str());
        }
    }
    ImGui::End();ImGui::PopStyleVar(3);ImGui::PopStyleColor(4);
}
bool Ready(){return ready_view.load();}
bool CanPlay(){return can_play.load()&&!ChoosingLoadout()&&!equipment_pending.load();}
MatchState MatchStatus(){
    std::lock_guard<std::mutex> lock(match_view_mutex);
    auto state=match_view;const uint64_t elapsed=Now()-match_view_at;
    state.remaining_ms=elapsed>=state.remaining_ms?0:state.remaining_ms-uint32_t(elapsed);
    state.result_wait_ms=elapsed>=state.result_wait_ms?0:state.result_wait_ms-uint32_t(elapsed);
    return state;
}
void RequestRematch(){const auto state=MatchStatus();if(state.phase==uint32_t(MatchPhase::Finished))rematch_request.store(state.id);}
void RequestHostResetMatch(){if(LocalId()==0)s_host_reset_requested.store(true,std::memory_order_release);}

static uint8_t ActiveTeamPlayerMask() {
    auto& net = net::NetworkManager::Get();
    uint8_t mask = 0;
    for (const auto& pl : net.GetPlayers()) {
        if (!pl.active || pl.id >= net::kMaxPlayers) continue;
        if (net.IsDedicated() && pl.id == 0) continue;
        mask |= static_cast<uint8_t>(1u << pl.id);
    }
    const uint8_t local = net.GetLocalPlayerId();
    if (net.GetMode() != net::NetMode::Offline && local < net::kMaxPlayers && !(net.IsDedicated() && local == 0)) {
        mask |= static_cast<uint8_t>(1u << local);
    }
    return mask;
}

bool CanLocalSwitchTeam(int* out_team0, int* out_team1) {
    auto* mode = game::mp::ActiveMode();
    auto& net = net::NetworkManager::Get();
    const uint8_t active_mask = ActiveTeamPlayerMask();
    const uint8_t team_mask = mode ? mode->GetTeamMask() : game::mp::kDefaultTeamMask;
    int t0 = 0, t1 = 0;
    game::mp::CountActiveTeams(active_mask, team_mask, t0, t1);
    if (out_team0) *out_team0 = t0;
    if (out_team1) *out_team1 = t1;
    if (!Enabled() || !mode || !mode->IsTeamBased()) return false;
    if (net.GetMode() == net::NetMode::Offline || (net.IsDedicated() && net.GetLocalPlayerId() == 0)) return false;
    const auto state = MatchStatus();
    if (state.phase == uint32_t(MatchPhase::Finished)) return false;
    return game::mp::CanSwitchTeam(active_mask, team_mask, net.GetLocalPlayerId());
}

bool RequestTeamSwitch() {
    if (!CanLocalSwitchTeam()) return false;
    team_switch_request.store(true, std::memory_order_release);
    return true;
}

static bool TryApplyTeamSwitch(uint8_t player_id) {
    auto* mode = game::mp::ActiveMode();
    auto& net = net::NetworkManager::Get();
    if (!mode || !mode->IsTeamBased() || player_id >= net::kMaxPlayers) return false;
    if (net.IsDedicated() && player_id == 0) return false;
    if (!preparing && match.Phase() == MatchPhase::Finished) return false;
    const uint64_t now = Now();
    auto& p = players[player_id];
    constexpr uint64_t kTeamSwitchCooldownMs = 5000;
    if (p.last_team_switch_at && now < p.last_team_switch_at + kTeamSwitchCooldownMs) {
        LOGI("pvp: team_switch id=%u result=rejected reason=cooldown", player_id);
        return false;
    }
    const uint8_t active_mask = ActiveTeamPlayerMask();
    const uint8_t team_mask = mode->GetTeamMask();
    if (!game::mp::CanSwitchTeam(active_mask, team_mask, player_id)) {
        LOGI("pvp: team_switch id=%u result=rejected reason=imbalance active=0x%02X teams=0x%02X",
             player_id, active_mask, team_mask);
        return false;
    }
    const uint8_t new_team = static_cast<uint8_t>(1u - (mode->GetTeam(player_id) & 1u));
    mode->SetTeam(player_id, new_team);
    net.RequestRosterBroadcast();
    p.last_team_switch_at = now;
    p.hp = 0;
    p.has_death = false;
    p.awaiting_spawn = false;
    p.respawn_at = now;
    p.protect_until = 0;
    p.loadout.Reset(p.generation);
    p.loadout_ack = false;
    p.armory = {};
    p.cadence = {};
    View(player_id);
    std::string pname = (player_id == 0) ? net.GetLocalPlayerName() : std::string("Player ") + std::to_string(player_id);
    for (const auto& pl : net.GetPlayers()) {
        if (pl.id == player_id && !pl.name.empty()) { pname = pl.name; break; }
    }
    net.SendServerMessage(255, pname + " switched to " + mode->GetTeamName(new_team));
    LOGI("pvp: team_switch id=%u team=%u result=ok", player_id, new_team);
    return true;
}

// Sprint changes the measured ground speed. Airborne movement carries that
// actual takeoff velocity, compensating only the displacement the engine lost.
static void ApplySprint(uint32_t player, uint64_t now) {
    float pos[3];
    for (int k = 0; k < 3; ++k) pos[k] = G<float>(player + layout::coop::kActorPosition + k * 4);
    // Use the exact simulation step dt that the native world update just integrated
    // so horizontal velocities (dx / dt) never spike or reset on high-FPS frames.
    float dt = G<float>(layout::kGameFrameTime);
    if (const uint32_t world = R32(layout::kWorld)) {
        const float timer_dt = G<float>(world + layout::kTimerDt);
        if (std::isfinite(timer_dt) && timer_dt > 0.001f && timer_dt <= 0.1f) dt = timer_dt;
    }
    if (!std::isfinite(dt) || dt <= 0.0f || dt > 0.1f) dt = 1.0f / 30.0f;
    dt = std::clamp(dt, 0.001f, 0.05f);
    const uint32_t life = Generation(LocalId());
    auto remember = [&](bool air_now) {
        std::copy_n(pos, 3, g_sprint_state.last);
        g_sprint_state.last_at = now;
        g_sprint_state.last_player = player;
        g_sprint_state.last_epoch = active_epoch;
        g_sprint_state.last_life = life;
        g_sprint_state.was_airborne = air_now;
    };
    const float dx = pos[0] - g_sprint_state.last[0], dz = pos[2] - g_sprint_state.last[2];
    if (!CanPlay() || Health(LocalId()) <= 0 || app::MenuOpen() || !g_sprint_state.last_at || now - g_sprint_state.last_at > 150 ||
        g_sprint_state.last_player != player || g_sprint_state.last_epoch != active_epoch || g_sprint_state.last_life != life ||
        !std::isfinite(dt) || dt <= 0 || dt > .1f || !std::isfinite(dx) || !std::isfinite(dz) ||
        dx * dx + dz * dz > 144.f * dt * dt) {
        g_sprint_state.carry.Reset(); remember(false); return;
    }
    const bool air = game::coop::jump::IsAirborne();
    const bool sprinting = input::SprintHeld() && !input::CrouchHeld() &&
                           !game::g_scope_zoomed.load(std::memory_order_relaxed);
    float ex = 0, ez = 0;
    if (air) {
        if (!g_sprint_state.was_airborne) {
            g_sprint_state.carry.OnTakeoff(dx, dz, dt, sprinting);
        }
        g_sprint_state.carry.BlendAirControl(dx, dz, dt, sprinting);
        g_sprint_state.carry.Missing(dx, dz, dt, ex, ez);
    } else if (sprinting && G<uint8_t>(player + 0x3A0)) {
        const float speed = std::hypot(dx, dz) / dt;
        const float yaw = G<float>(player + 0x508) * 3.14159265f / 180.0f;
        const float facing = speed > 0 ? (dx * std::sin(yaw) + dz * std::cos(yaw)) / (speed * dt) : 0;
        if (speed >= 2.2f && facing >= .65f) { ex = dx * .70f; ez = dz * .70f; }
    }
    auto path_clear = [&](float step_x, float step_z) -> bool {
        const float len = std::hypot(step_x, step_z);
        if (len <= .00001f) return true;
        // Airborne traces start above ankle/curb height (0.48 m) so jumping over
        // rubble/curbs never cancels horizontal momentum mid-air.
        const float h0 = air ? .48f : .22f;
        const float heights[3] = {h0, 1.0f, 1.55f};
        const float reach = (len + .42f) / len;
        for (float height : heights) {
            const float from[3] = {pos[0], pos[1] + height, pos[2]};
            const float to[3] = {pos[0] + step_x * reach, pos[1] + height, pos[2] + step_z * reach};
            if (Trace(from, to)) return false;
        }
        return true;
    };
    const float length = std::hypot(ex, ez);
    if (length > .00001f) {
        float apply_x = 0.0f, apply_z = 0.0f;
        if (path_clear(ex, ez)) {
            apply_x = ex; apply_z = ez;
        } else if (air) {
            // Slide along walls per-axis instead of stopping dead in mid-air.
            const bool x_ok = std::abs(ex) > .00001f && path_clear(ex, 0.0f);
            const bool z_ok = std::abs(ez) > .00001f && path_clear(0.0f, ez);
            if (x_ok) apply_x = ex; else g_sprint_state.carry.x = 0.0f;
            if (z_ok) apply_z = ez; else g_sprint_state.carry.z = 0.0f;
        }
        if (std::abs(apply_x) > .00001f || std::abs(apply_z) > .00001f) {
            pos[0] += apply_x; pos[2] += apply_z;
            G<float>(player + layout::coop::kActorPosition) = pos[0];
            G<float>(player + layout::coop::kActorPosition + 8) = pos[2];
            if (const uint32_t world = R32(layout::kWorld)) {
                const float p4[4] = {pos[0], pos[1], pos[2], 1};
                std::memcpy(HostPtr(world + 0x1C0), p4, 16);
            }
        }
    }
    if (!air) g_sprint_state.carry.CaptureSmooth(pos[0] - g_sprint_state.last[0], pos[2] - g_sprint_state.last[2], dt);
    remember(air);
}

static void ResolvePlayerCollisions(uint32_t player, uint64_t now) {
    const uint8_t me = LocalId();
    if (me >= net::kMaxPlayers) return;
    auto& my_state = players[me];

    // Local player must be alive, non-dead, and in the active match
    if (my_state.hp <= 0 || !my_state.generation || my_state.has_death || my_state.awaiting_spawn) return;

    // During respawn/spawn protection, the character has NO collision (ghosting/noclip)
    if (now < my_state.protect_until) return;

    float lx = kernel::G<float>(player + layout::coop::kActorPosition);
    float ly = kernel::G<float>(player + layout::coop::kActorPosition + 4);
    float lz = kernel::G<float>(player + layout::coop::kActorPosition + 8);

    if (!std::isfinite(lx) || !std::isfinite(ly) || !std::isfinite(lz)) return;

    constexpr float kPlayerRadius = 0.40f;               // 40cm character radius
    constexpr float kMinDistance = kPlayerRadius * 2.0f; // 80cm collision diameter
    constexpr float kMinDistanceSq = kMinDistance * kMinDistance;
    constexpr float kPlayerHeight = 1.80f;

    const uint8_t present_mask = net::NetworkManager::Get().GetPresentMask();
    bool modified = false;

    for (uint8_t other_id = 0; other_id < net::kMaxPlayers; ++other_id) {
        if (other_id == me) continue;
        if (!(present_mask & (1u << other_id))) continue;

        const auto& other = players[other_id];
        // Dead or awaiting spawn players have no collision
        if (other.hp <= 0 || !other.generation || other.has_death || other.awaiting_spawn) continue;

        // If the other player is in respawn/spawn protection, NO collision with them (ghost)
        if (now < other.protect_until) continue;

        float other_feet[3]{};
        if (!Feet(other_id, other_feet)) continue;
        if (!std::isfinite(other_feet[0]) || !std::isfinite(other_feet[1]) || !std::isfinite(other_feet[2])) continue;

        const float dx = lx - other_feet[0];
        const float dy = ly - other_feet[1];
        const float dz = lz - other_feet[2];

        // Vertical overlap check
        if (std::abs(dy) > kPlayerHeight) continue;

        // Player Stacking / Boosting: if local player is jumping or standing on top of another player
        if (dy >= 1.30f && dy <= 2.10f) {
            const float h_dist2 = dx * dx + dz * dz;
            if (h_dist2 < (kPlayerRadius * 1.5f) * (kPlayerRadius * 1.5f)) {
                const float support_y = other_feet[1] + 1.75f;
                if (ly < support_y) {
                    ly = support_y;
                    kernel::G<float>(player + layout::coop::kActorPosition + 4) = ly;
                    kernel::G<float>(player + 0x2E4) = 0.0f; // cancel fall velocity
                    kernel::G<uint8_t>(player + 0x3A0) = 1;  // grounded on teammate/enemy head
                    modified = true;
                }
                continue;
            }
        }

        // Horizontal capsule-to-capsule collision
        const float dist_sq = dx * dx + dz * dz;
        if (dist_sq < kMinDistanceSq) {
            const float dist = std::sqrt(dist_sq);
            const float penetration = kMinDistance - dist;
            float nx = 0.0f, nz = 0.0f;

            if (dist > 0.001f) {
                nx = dx / dist;
                nz = dz / dist;
            } else {
                // Exactly overlapping: separate using player yaw direction
                const float yaw_rad = kernel::G<float>(player + 0x508) * (3.14159265f / 180.0f);
                nx = -std::sin(yaw_rad);
                nz = std::cos(yaw_rad);
            }

            // Push local player away along collision normal
            lx += nx * penetration;
            lz += nz * penetration;
            modified = true;
        }
    }

    if (modified) {
        kernel::G<float>(player + layout::coop::kActorPosition) = lx;
        kernel::G<float>(player + layout::coop::kActorPosition + 8) = lz;

        const uint32_t world = kernel::R32(layout::kWorld);
        if (world) {
            const float p[4] = { lx, ly, lz, 1.0f };
            std::memcpy(kernel::HostPtr(world + 0x1C0), p, 16);
        }
    }
}

void Frame() {
    if(!Enabled())return;
    std::lock_guard<std::recursive_mutex> state_lock(g_pvp_state_mutex);
    if(!Enabled())return;
    if(Adapter::Get().IsReloading()||!Adapter::Get().LevelLoaded())return;
    auto& session=Adapter::Get().Session();
    if(session.GetPhase()!=net::coop::Phase::InMission)return;
    const uint32_t epoch=session.GetStartEpoch(),world=kernel::R32(layout::kWorld);
    if(!world)return;
    if (recorder_warp_requested.exchange(false)) ApplyRecorderWarp();
    const uint32_t player=world+layout::kWorldPlayer;
    if (recorder_record_requested.exchange(false) && SpawnRecorderActive())
        RecordSpawnPointOnJump(player);
    if (recorder_boundary_requested.exchange(false) && SpawnRecorderActive())
        RecordBoundaryPoint(player);
    {
        const auto* arena = game::mp::map::ActiveMap();
        const float x = kernel::G<float>(player + layout::coop::kActorPosition);
        const float z = kernel::G<float>(player + layout::coop::kActorPosition + 8);
        const bool alive = kernel::G<float>(player + layout::coop::kActorHealth) > 0 && CanPlay();
        if (!arena || !alive || arena->InsideArena(x, z)) local_outside_since.store(0);
        else if (!local_outside_since.load()) local_outside_since.store(Now());
    }
    if(kernel::G<float>(player+layout::coop::kActorHealth)<=0)return;
    float eye[3];
    for (int i = 0; i < 3; ++i) eye[i] = kernel::G<float>(player + 0x100 + i * 4);
    const float yaw = kernel::G<float>(player + 0x508) * 3.14159265f / 180.0f;
    const float front[3] = {std::sin(yaw), 0.0f, std::cos(yaw)};
    sound::SetEmitterListener(eye, front);
    game::coop::pickups::PurgeMapPickups();
    EnsureRemoteWeaponBanks();
    static const bool probe_weapons=[] {const char* v=std::getenv("BLACK_PVP_PROBE_WEAPONS");return v&&v[0]=='1';}();
    if(probe_weapons&&g_probed_weapons_epoch!=epoch){
        const uint32_t manager=R32(0x002D12D0),catalogue=manager?R32(manager):0;
        const uint32_t entries=catalogue?R32(catalogue+4):0,count=catalogue?G<uint8_t>(catalogue+1):0;
        if(entries&&count){
            g_probed_weapons_epoch=epoch;
            const uint32_t items=R32(0x002D0D64),tables=items?R32(items+0x5844):0;
            if(tables){const uint32_t count=G<uint8_t>(tables),weapons=R32(tables+8);
                for(uint32_t i=0;weapons&&i<count;++i)LOGI("pvp: arsenal what=map_weapon index=%u wire=%u key=%08X/%08X",i,uint32_t(G<uint8_t>(weapons+i*24+0x10))+1,R32(weapons+i*24),R32(weapons+i*24+4));
                for(uint32_t i=0;weapons&&i<64;++i){const uint32_t item=items+i*0x160;
                    if(R32(item+0xC4)!=7||!G<uint8_t>(item+0x13B)||R32(item+0x140)!=2)continue;
                    const uint32_t index=G<uint8_t>(item+0x148);
                    if(index<count)LOGI("pvp: arsenal what=placed_weapon slot=%u wire=%u",i,uint32_t(G<uint8_t>(weapons+index*24+0x10))+1);
                }

            }

            LOGI("pvp: arsenal what=inventory player=%08X manager=%08X slots=%08X equipped=%08X capacity=%u current=%u",player,player+0x278,R32(player+0x298),R32(player+0x29C),G<uint8_t>(player+0x2BA),G<uint8_t>(player+0x2BB));
            for(uint32_t i=0;i<count;++i){
                const uint32_t entry=entries+i*0x20,def=R32(entry+8),model=R32(entry+0xC);
                char name[33]{};
                if(model&&mem::IsCommitted(model+0x10))for(int j=0;j<32;++j){const char c=G<char>(model+0x10+j);if(c<32||c>126)break;name[j]=c;}
                LOGI("pvp: arsenal what=entry id=%u key=%08X/%08X def=%08X model=%s kind=%u magazine=%u ammo=%u",i+1,R32(entry),R32(entry+4),def,name,def?R32(def):0,def?R32(def+0x60):0,def?R32(def+0x64):0);
                auto& ctx=CurrentContext();const auto saved=ctx;
                const uint64_t ai_key=CallGuest64(ctx,0x000C09F0,{R32(entry),R32(entry+4),0x48000000,0xE69A1DD7});
                const uint32_t ai_a=uint32_t(ai_key),ai_b=uint32_t(ai_key>>32);
                const uint32_t ai=CallGuest(ctx,0x001F83E0,{R32(0x002D45D8),ai_a,ai_b});ctx=saved;
                LOGI("pvp: arsenal what=ai_model id=%u key=%08X/%08X model=%08X",i+1,ai_a,ai_b,ai);

            }
        }
    }

    if(active_epoch!=epoch){
        ClearKillFeed();
        killmark::Reset(); // match ids start over with the epoch
        game::mp::audio::announcer::Reset();
        local_outside_since.store(0);
        active_epoch=epoch;players={};seen_in_play=0;ui_life=0;pistol_match_key=0;synced_equipped_life=0;synced_equipped_weapon=0;game::coop::ResetArenaStartingKit();
        loadout_stage.store(0);loadout_choice.store(0);loadout_visible.store(false);equipment_pending.store(false);armory_until.store(0);match={};current_match=0;match_revision=0;sent_rematch_for=0;preparing=false;
        result_until=0;rematch_ready=0;rematch_request.store(0);can_play.store(false);StoreMatch({});ready_view.store(false);retry_at=0;magazines.clear();last_hit.store(0);last_hit_at.store(0);
        if(LocalId()==0){
            const char* fixed=std::getenv("BLACK_PVP_SEED");
            seed=fixed?uint32_t(std::strtoul(fixed,nullptr,10)):std::random_device{}();
            LOGI("pvp: round epoch=%u seed=%u",epoch,seed);
            rules={};rules.frag_limit=ConfigValue("BLACK_PVP_FRAG_LIMIT",game::mp::ActiveMode()->GetFragLimit(),1,1000);
            rules.duration_ms=uint64_t(ConfigValue("BLACK_PVP_TIME_LIMIT",static_cast<uint32_t>(game::mp::ActiveMode()->GetDurationMs()/1000),1,86400))*1000;
            rules.suicide_penalty=!game::mp::ActiveMode()->IsTeamBased();
            rules.starting_grenades=ConfigValue("BLACK_PVP_GRENADES",game::mp::ActiveMode()->GetStartingGrenades(),0,9);
            game::mp::ActiveMode()->ResetMatch(current_match);
            PrepareMatch();
        }
        for(uint8_t i=0;i<net::kMaxPlayers;++i)View(i);
    }
    std::vector<net::coop::Event> pending;
    {std::lock_guard<std::mutex> lock(inbox_mutex);pending.swap(inbox);}
    for(const auto& e:pending){
        const auto& s=e.state;
        if(s.start_epoch!=active_epoch)continue;
        if(LocalId()==0){
            const uint8_t sender = (s.damage_type > 0 && s.damage_type < net::kMaxPlayers) ? s.damage_type : 1;
            if(s.event_type==uint8_t(net::coop::EventType::PvpLoadoutCommand)){LoadoutCommand(sender,s);continue;}
            if(s.event_type==uint8_t(net::coop::EventType::PvpSpawnAck)){
                // only the sender's own spawn, of its current life: a guest
                // could end another player's spawn wait with a made-up id
                const uint8_t player_id = sender;
                auto& p = players[player_id];
                if(p.awaiting_spawn && s.generation == p.generation){
                    p.awaiting_spawn = false;
                    p.protect_until = Now() + 2000;
                    p.spawn_retries = 0;
                    protect_until_view[player_id].store(p.protect_until);
                    LOGI("pvp: spawn result=ack id=%u generation=%u", player_id, s.generation);
                }
                continue;
            }
            if(s.event_type==uint8_t(net::coop::EventType::PvpTeamSwitch)){
                TryApplyTeamSwitch(sender);
                continue;
            }
            if(s.event_type==uint8_t(net::coop::EventType::PvpRematch)){
                if(!preparing&&match.Phase()==MatchPhase::Finished&&s.event_id==current_match){
                    const uint8_t mask = (1u << sender);
                    if(!(rematch_ready & mask)){
                        rematch_ready |= mask;
                        PublishMatch(true);
                    }
                }
            }else if(s.event_type==uint8_t(net::coop::EventType::GrenadeThrow)){
                if (const char* why = GrenadeRefusal(sender, s)) {
                    LOGI("pvp: grenade thrower=%u result=rejected reason=%s", sender, why);
                    continue; // neither spawned here nor passed on
                }
                players[sender].protect_until = 0;
                protect_until_view[sender].store(0);
                float tform[16]{};
                float vel[4]{s.dir[0], s.dir[1], s.dir[2], 0.0f};
                float fwd[3] = {s.dir[0], s.dir[1], s.dir[2]};
                float len = std::sqrt(fwd[0]*fwd[0] + fwd[1]*fwd[1] + fwd[2]*fwd[2]);
                if (len > 0.01f) {
                    fwd[0] /= len; fwd[1] /= len; fwd[2] /= len;
                    float right[3] = {fwd[2], 0.0f, -fwd[0]};
                    float rlen = std::sqrt(right[0]*right[0] + right[2]*right[2]);
                    if (rlen > 0.01f) {
                        right[0] /= rlen; right[2] /= rlen;
                        float up[3] = {
                            -right[2] * fwd[1],
                            right[2] * fwd[0] - right[0] * fwd[2],
                            right[0] * fwd[1]
                        };
                        tform[0] = right[0]; tform[1] = right[1]; tform[2] = right[2];
                        tform[4] = up[0];    tform[5] = up[1];    tform[6] = up[2];
                        tform[8] = fwd[0];   tform[9] = fwd[1];   tform[10] = fwd[2];
                    } else {
                        tform[0] = 1.0f; tform[5] = 1.0f; tform[10] = 1.0f;
                    }
                } else {
                    tform[0] = 1.0f; tform[5] = 1.0f; tform[10] = 1.0f;
                }
                tform[15] = 1.0f;
                tform[12] = s.pos[0]; tform[13] = s.pos[1]; tform[14] = s.pos[2];

                // Spawn native grenade on Host
                SpawnNativeGrenade(tform, vel, sender);

                // Trigger throw animation on sender's puppet
                game::coop::Body* b = game::coop::BodyManager::GetBodyForPlayer(sender);
                if (b) b->TriggerGrenadeThrow();

                // Broadcast to other guests
                net::coop::Event bcast = e;
                Adapter::Get().Session().PublishEvent(bcast);
            }else ResolveShot(sender,s);
            continue;
        }
        if(s.event_type==uint8_t(net::coop::EventType::GrenadeThrow)){
            const uint8_t sender = (s.damage_type < net::kMaxPlayers) ? s.damage_type : 0;
            if (sender != LocalId()) {
                float tform[16]{};
                float vel[4]{s.dir[0], s.dir[1], s.dir[2], 0.0f};
                float fwd[3] = {s.dir[0], s.dir[1], s.dir[2]};
                float len = std::sqrt(fwd[0]*fwd[0] + fwd[1]*fwd[1] + fwd[2]*fwd[2]);
                if (len > 0.01f) {
                    fwd[0] /= len; fwd[1] /= len; fwd[2] /= len;
                    float right[3] = {fwd[2], 0.0f, -fwd[0]};
                    float rlen = std::sqrt(right[0]*right[0] + right[2]*right[2]);
                    if (rlen > 0.01f) {
                        right[0] /= rlen; right[2] /= rlen;
                        float up[3] = {
                            -right[2] * fwd[1],
                            right[2] * fwd[0] - right[0] * fwd[2],
                            right[0] * fwd[1]
                        };
                        tform[0] = right[0]; tform[1] = right[1]; tform[2] = right[2];
                        tform[4] = up[0];    tform[5] = up[1];    tform[6] = up[2];
                        tform[8] = fwd[0];   tform[9] = fwd[1];   tform[10] = fwd[2];
                    } else {
                        tform[0] = 1.0f; tform[5] = 1.0f; tform[10] = 1.0f;
                    }
                } else {
                    tform[0] = 1.0f; tform[5] = 1.0f; tform[10] = 1.0f;
                }
                tform[15] = 1.0f;
                tform[12] = s.pos[0]; tform[13] = s.pos[1]; tform[14] = s.pos[2];

                SpawnNativeGrenade(tform, vel, sender);

                game::coop::Body* b = game::coop::BodyManager::GetBodyForPlayer(sender);
                if (b) b->TriggerGrenadeThrow();
            }
            continue;
        }
        if(s.event_type==uint8_t(net::coop::EventType::PvpMatch)){
            MatchState state;std::memcpy(&state,s.text,sizeof state);
            if(!ValidMatchState(state)||state.id<current_match||state.revision<=match_revision)continue;
            if(state.id>current_match){players={};for(uint8_t i=0;i<net::kMaxPlayers;++i)View(i);last_hit.store(0);last_hit_at.store(0);rematch_request.store(0);}
            current_match=state.id;match_revision=state.revision;StoreMatch(state);
            LOGI("pvp: match side=guest id=%u phase=%u reason=%u winner=%u score=%d,%d ready=%u remaining=%u",state.id,state.phase,state.end,state.winner,state.frags[0],state.frags[1],state.ready,state.remaining_ms);
            continue;
        }
        if(s.event_type==uint8_t(net::coop::EventType::PvpLoadoutState)){
            if(s.native_b!=current_match||s.event_id>=net::kMaxPlayers)continue;
            auto& state=players[s.event_id];
            if(s.generation!=state.generation)continue;
            if(s.flags==0){state.loadout.Select(s.generation,s.native_a,s.extra,true);}
            else if(s.flags==1){
                const bool initial=!state.loadout.ready;
                state.loadout.Confirm(s.generation,s.native_a,s.extra);
                if(initial&&s.event_id==LocalId()&&!armory_moved.load())armory_until.store(Now()+uint32_t(std::clamp(s.radius,0.f,5000.f)));
            }
            else if((s.flags==3||s.flags==5)&&s.event_id==LocalId())LocalArmoryReply(s.flags,uint32_t(std::clamp(s.radius,0.f,5000.f)));
            else if(s.flags==2&&s.event_id==LocalId()&&s.native_a==local_loadout_sequence)LocalArmoryReply(2,0);
            continue;
        }
        if(s.native_a!=current_match)continue;
        if(s.event_id>=net::kMaxPlayers||!s.generation||!std::isfinite(s.value)||s.value<0||s.value>100)continue;
        auto& p=players[s.event_id];
        if(s.generation<p.generation)continue;
        // our own hit on someone (native_b is the shooter + 1): it was slot 1 only
        if((s.flags&2)&&s.native_b==uint32_t(LocalId())+1&&s.event_id!=LocalId()&&s.object_type>=1&&s.object_type<=4){
            last_hit.store(uint8_t(s.object_type));last_hit_at.store(Now());
            // our bullet in someone's head that did not kill (the kill has its own sound)
            if(HitRegion(s.object_type)==HitRegion::Head&&s.value>0)game::mp::audio::announcer::OnLocalHeadHit();
        }
        const bool spawn=(s.flags&1)&&s.generation>p.generation;
        const bool was_alive = p.hp > 0;
        if(s.value<=0){
            std::copy_n(s.pos,3,p.death_position);
            p.has_death=true;
            if (was_alive && (s.flags & 2) && s.native_b > 0 && LocalId() != 0) {
                uint8_t shooter = uint8_t(s.native_b - 1);
                uint8_t victim = uint8_t(s.event_id);
                HitRegion region = HitRegion(s.object_type);
                uint32_t weapon = s.reserved;
                if (!weapon && shooter < net::kMaxPlayers && players[shooter].loadout.weapon) {
                    weapon = players[shooter].loadout.weapon;
                }
                if (!weapon) weapon = 1;
                RecordKill(shooter, victim, weapon, region == HitRegion::Head, s.native_a);
            }
        }else p.has_death=false;
        const float old_hp = p.hp;
        p.generation=s.generation;p.hp=s.value;p.kills=s.hit_state;p.deaths=s.extra;
        if (was_alive && p.hp > 0.f && p.hp < old_hp && LocalId() != 0) {
            float victim_feet[3]{};
            const bool has_feet = Feet(uint8_t(s.event_id), victim_feet);
            game::mp::audio::VoiceManager::Get().OnPlayerDamaged(uint8_t(s.event_id), p.hp, old_hp - p.hp, has_feet ? victim_feet : nullptr);
        }
        if(spawn){
            p.loadout.Reset(p.generation);p.loadout_ack=false;
            if(!scratch)scratch=mem::AllocSystem(0x100,16);
            std::copy_n(s.pos,3,p.spawn);
            const float yaw = (std::isfinite(s.radius) && s.radius != 0.0f) ? s.radius : game::mp::ActiveMode()->GetSpawnYaw(LocalId());
            p.spawn_yaw = yaw;
            if(s.event_id == LocalId()) {
                Teleport(p.spawn, yaw, true, true);

                // Send fast PvpSpawnAck command to Host
                net::coop::Event ack;
                ack.state.start_epoch = active_epoch;
                ack.state.event_type = uint8_t(net::coop::EventType::PvpSpawnAck);
                ack.state.event_id = LocalId();
                ack.state.generation = s.generation;
                ack.state.damage_type = LocalId();
                ack.state.native_b = current_match;
                Adapter::Get().Session().SubmitCommand(ack);
            }
            LOGI("pvp: spawn result=received id=%u generation=%u pos=%.2f,%.2f,%.2f yaw=%.1f",s.event_id,s.generation,s.pos[0],s.pos[1],s.pos[2],yaw);
        }
        View(uint8_t(s.event_id));
    }
    TickLocalLoadout(player);
    SubmitMelee(player);
    if(LocalId()==0){
        if(team_switch_request.exchange(false,std::memory_order_acq_rel)){TryApplyTeamSwitch(0);}
        ConfirmLoadouts();UpdateMatch();
    }
    else {
        const auto state=MatchStatus();
        if(team_switch_request.exchange(false,std::memory_order_acq_rel)){
            if(CanLocalSwitchTeam()){
                net::coop::Event sw;
                sw.state.start_epoch=active_epoch;
                sw.state.event_type=uint8_t(net::coop::EventType::PvpTeamSwitch);
                sw.state.event_id=LocalId();
                sw.state.damage_type=LocalId();
                sw.state.native_b=current_match;
                sw.state.flags=uint8_t(1u-(game::mp::ActiveMode()->GetTeam(LocalId())&1u));
                if(!session.SubmitCommand(sw))team_switch_request.store(true,std::memory_order_release);
            }
        }
        static const bool test_rematch=[] {const char* v=dev::Env("BLACK_PVP_TEST_REMATCH");return v&&v[0]=='1';}();
        const uint32_t request=rematch_request.exchange(0);
        const uint8_t me_mask = (1u << LocalId());
        if(state.phase==uint32_t(MatchPhase::Finished)&&sent_rematch_for!=current_match&&!(state.ready&me_mask)&&(request==current_match||test_rematch)){
            net::coop::Event e;e.state.event_type=uint8_t(net::coop::EventType::PvpRematch);e.state.event_id=current_match;
            e.state.damage_type=LocalId();
            if(session.SubmitCommand(e))sent_rematch_for=current_match;else rematch_request.store(current_match);
        }
    }
    if(Health(LocalId())>0){float warm[25][3];Body::Get().LocalHitBones(player,warm);}
    Body::Get().TraceHitRig(player);
    const uint64_t now=Now();
    if(LocalId()==0&&(preparing||match.Phase()==MatchPhase::Playing)){
        const uint8_t present_mask = net::NetworkManager::Get().GetPresentMask();
        // A slot that comes back (a player who left and joined again, or a new
        // player in a used slot) still holds the old life: start it over with
        // a respawn. Kills and deaths stay, so the team score keeps adding up.
        // In play means present with the level loaded: a spawn sent while the
        // level is still loading is lost on the other side.
        const uint8_t in_play = present_mask & Adapter::Get().Session().GetLoadedMask();
        const uint8_t arrived = in_play & ~seen_in_play;
        seen_in_play = in_play;
        for(uint8_t i=1;i<net::kMaxPlayers;++i){
            if(!(arrived&(1u<<i)))continue;
            auto& p=players[i];
            if(!p.generation)continue;
            p.hp=0;p.has_death=false;p.awaiting_spawn=false;p.respawn_at=now;p.protect_until=0;
            p.loadout.Reset(p.generation);p.loadout_ack=false;p.armory={};
            p.granted_slots.ResetForMatch();p.last_authorized_weapon=0;p.equipped_weapon=0;p.kept_weapon_hint=0;p.cadence={};
            View(i);
            LOGI("pvp: rejoin id=%u generation=%u result=respawn",i,p.generation);
        }
        if(arrived&0xFE)PublishMatch(true); // the match state goes ahead of the new spawn
        for(uint8_t i=0;i<net::kMaxPlayers;++i) {
            if (net::NetworkManager::Get().IsDedicated() && i == 0) continue;
            if (!(in_play & (1u << i))) continue;
            auto& p=players[i];
            if(!p.generation||(p.respawn_at&&now>=p.respawn_at))Spawn(i);
        }
        // Fast spawn confirmation: check telemetry every frame
        for(uint8_t i=0;i<net::kMaxPlayers;++i) {
            if (!(present_mask & (1u << i))) continue;
            auto& p=players[i];
            if (!p.awaiting_spawn) continue;
            float pos[3];
            const bool seen=Feet(i,pos);
            if (seen && std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2])) {
                const float dx = pos[0] - p.spawn[0];
                const float dz = pos[2] - p.spawn[2];
                const float dy = pos[1] - p.spawn[1];
                if ((dx * dx + dz * dz < 9.0f) && std::abs(dy) < 4.0f) {
                    p.awaiting_spawn = false;
                    p.protect_until = now + 2000;
                    p.spawn_retries = 0;
                    protect_until_view[i].store(p.protect_until);
                    LOGI("pvp: spawn result=fast_observed id=%u generation=%u dx=%.2f dz=%.2f", i, p.generation, dx, dz);
                }
            }
        }
        if(now>=retry_at){
            retry_at=now+1000;
            for(uint8_t i=0;i<net::kMaxPlayers;++i) {
                if (!(present_mask & (1u << i))) continue;
                auto& p=players[i];float pos[3];
                if(p.awaiting_spawn){
                    const bool seen=Feet(i,pos);
                    if(p.awaiting_since<=now&&now-p.awaiting_since>=kSpawnObserveMs){ // Spawn() may have set it after now was read
                        // in the arena and near the point drawn (12 m), or anywhere in the arena
                        // once the new draws ran out: a guest whose teleport keeps failing still plays
                        const float sx=pos[0]-p.spawn[0],sz=pos[2]-p.spawn[2];
                        if(seen && pos[1] >= -35.0f && pos[1] <= 20.0f && std::isfinite(pos[0]) && std::isfinite(pos[2]) && (sx*sx+sz*sz < 144.0f || p.spawn_retries >= kSpawnRetries)){
                            // Telemetry present in arena: accept client position immediately without forced respawn/teleport
                            std::copy_n(pos,3,p.spawn);
                            p.awaiting_spawn=false;p.protect_until=now+2000;p.spawn_retries=0;
                            protect_until_view[i].store(p.protect_until);
                            LOGI("pvp: spawn result=accepted id=%u generation=%u reason=telemetry_present pos=%.2f,%.2f,%.2f",
                                 i,p.generation,pos[0],pos[1],pos[2]);
                        } else if(p.spawn_retries<kSpawnRetries){
                            ++p.spawn_retries;
                            LOGI("pvp: spawn result=retry id=%u generation=%u reason=not_observed try=%u pos=%.2f,%.2f,%.2f",
                                 i,p.generation,p.spawn_retries,seen?pos[0]:0.f,seen?pos[1]:0.f,seen?pos[2]:0.f);
                            const uint32_t tries=p.spawn_retries; // Spawn() starts a life's count over: this is the same wait
                            if(!Spawn(i))p.awaiting_since=now;  // no safe point: try again later
                            else p.spawn_retries=tries;
                        } else {
                            p.spawn_retries=0;p.awaiting_since=now;
                        }
                    }
                    continue;
                }
                // The server console's "slay <id>": the death of the environment, credited to nobody.
                if(const uint64_t asked=g_slay_requested_at.load();g_slay_request.load()>=0&&now>asked&&now-asked>10000){
                    LOGI("pvp: slay id=%d result=expired",g_slay_request.exchange(-1));
                }
                if(int expected=int(i);!preparing&&p.generation&&p.hp>0&&Feet(i,pos)&&
                   g_slay_request.compare_exchange_strong(expected,-1)) {
                    if(!match.Eliminate(current_match,i,i,p.generation,now))continue;
                    p.has_death=true;std::copy_n(pos,3,p.death_position);p.hp=0;p.deaths++;
                    p.respawn_at=now+game::mp::ActiveMode()->GetRespawnDelayMs(i);
                    Publish(i,false,HitRegion::None,255,0xFFFF);
                    RecordKill(255, i, 0xFFFF, false, current_match);
                    LOGI("pvp: slay id=%u pos=%.2f,%.2f,%.2f",i,pos[0],pos[1],pos[2]);
                    continue;
                }
                // Outside the arena's outline for kArenaGraceMs: the death of the
                // environment, the kill to the last enemy who hurt this life (as a fall).
                bool out_of_arena=false;
                if(const auto* arena=game::mp::map::ActiveMap();arena&&!preparing&&p.loadout.ready&&p.generation&&
                   p.hp>0&&Feet(i,pos)&&!arena->InsideArena(pos[0],pos[2])){
                    if(!p.outside_since)p.outside_since=now;
                    out_of_arena=now-p.outside_since>=kArenaGraceMs;
                }else p.outside_since=0;
                if(!preparing&&p.loadout.ready&&p.generation&&p.hp>0&&now>=p.protect_until&&Feet(i,pos)&&
                   (pos[1] < -35.0f||out_of_arena)) {
                    // Pushed or shot over the edge: the last enemy who hurt this
                    // life in the past 5 s gets the kill. Falling is no escape
                    // either: the respawn waits the normal delay.
                    const uint8_t by = p.last_attacker;
                    const bool credited = by < net::kMaxPlayers && by != i && now - p.last_damaged_at < 5000 &&
                                          game::mp::ActiveMode()->CanDamage(by, i);
                    if(!match.Eliminate(current_match,credited?by:i,i,p.generation,now))continue;
                    p.has_death=true;std::copy_n(pos,3,p.death_position);p.hp=0;p.deaths++;
                    p.respawn_at=now+game::mp::ActiveMode()->GetRespawnDelayMs(i);
                    if(credited){
                        players[by].kills++;
                        game::mp::ActiveMode()->OnPlayerKilled(by, i, 0xFFFF, false);
                        Publish(by,false);
                    }
                    Publish(i,false,HitRegion::None,credited?by:255,0xFFFF);
                    RecordKill(credited?by:255, i, 0xFFFF, false, current_match);
                    LOGI("pvp: %s id=%u result=respawn pos=%.2f,%.2f,%.2f",out_of_arena?"out_of_arena":"abyss_fall",i,pos[0],pos[1],pos[2]);
                    p.outside_since=0;
                }
            }
        }
    }
    if (LocalId() == 0) {
        // Only the host's TDM lives heal. Consume the clock even while off,
        // waiting or unloaded so enabling/resuming never grants stored time.
        const bool enabled = g_health_regeneration.load(std::memory_order_relaxed) &&
            session.GetGameMode() == net::coop::GameMode::Tdm &&
            !preparing && match.Phase() == MatchPhase::Playing;
        const auto& network = net::NetworkManager::Get();
        const uint8_t in_play = network.GetPresentMask() & session.GetLoadedMask();
        for (uint8_t id = 0; id < net::kMaxPlayers; ++id) {
            auto& p = players[id];
            const bool eligible = enabled && (in_play & (1u << id)) &&
                !(network.IsDedicated() && id == 0) && p.generation &&
                !p.awaiting_spawn && p.loadout.ready && !p.has_death;
            const float healed = p.regeneration.Advance(now, p.hp, eligible);
            if (healed != p.hp) {
                p.hp = healed;
                View(id);
            }
            // Reuse the authoritative health event without a damage flag;
            // healing must not trigger hitmarkers, pain or a new spawn.
            // Flush a pending fractional gain when the setting/phase changes.
            if (p.generation && (in_play & (1u << id)) && p.hp != p.published_hp &&
                (!eligible || p.hp >= 100.f || now - p.regeneration_published_at >= 250)) {
                p.regeneration_published_at = now;
                Publish(id, false);
            }
        }
    }
    float death[3];
    if(DeathPosition(LocalId(),death))Teleport(death,0.0f,false,false);
    else { ApplySprint(player, now); ResolvePlayerCollisions(player, now); }
    // the wheel zooms a scope while aiming (mouse_keyboard): is this one zoomed in
    // only the sniper rifle: on the other guns that button is the firing mode
    game::g_scope_zoomed.store(kernel::G<float>(player + 0x2A4) > 1.05f &&
                                   WeaponWireId(kernel::R32(player + 0x29C)) == 3 /* Walther 2000 */,
                               std::memory_order_relaxed);
    // Check line of sight from local player's eye to any enemy head
    // Every enemy, not only the first: the HUD's enemy tag needs to know which
    // ones are in sight (it ran a ray at the bones and showed names through walls).
    uint8_t visible_mask = 0;
    float local_eye[3];
    for (int k = 0; k < 3; ++k) local_eye[k] = kernel::G<float>(player + 0x100 + k * 4);
    for (uint8_t e = 0; e < net::kMaxPlayers; ++e) {
        if (e == LocalId()) continue;
        if (game::mp::ActiveMode()->IsTeammate(LocalId(), e)) continue; // Teammate
        if (Health(e) <= 0) continue;
        float target[3];
        bool has_target = BodyManager::PartnerHead(e, target);
        if (!has_target) {
            float feet[3]{};
            if (Feet(e, feet)) {
                target[0] = feet[0]; target[1] = feet[1] + 1.6f; target[2] = feet[2];
                has_target = true;
            }
        }
        if (has_target) {
            uint32_t actor = 0;
            if (auto* b = BodyManager::GetBodyForPlayer(e)) actor = b->Actor();
            float obstruction[3]{};
            bool hit = Trace(local_eye, target, obstruction, actor);
            bool seen = !hit;
            if (hit) {
                float dist2 = 0.0f, obs2 = 0.0f;
                for (int k = 0; k < 3; ++k) {
                    float d = target[k] - local_eye[k]; dist2 += d * d;
                    float o = obstruction[k] - local_eye[k]; obs2 += o * o;
                }
                seen = obs2 >= dist2 - 0.5f;
            }
            if (seen) visible_mask |= uint8_t(1u << e);
        }
    }
    const bool any_enemy_visible = visible_mask != 0;
    enemy_visible_mask.store(visible_mask, std::memory_order_relaxed);
    enemy_los.store(any_enemy_visible, std::memory_order_relaxed);

    // Tactical audio hooks: Enemy Spotted, Authoritative Grenade Throw (only when grenades > 0), and Reloading
    {
        const uint8_t me = LocalId();
        const bool alive_and_playing = CanPlay() && Health(me) > 0.0f;

        if (any_enemy_visible && !g_tactical_audio.prev_enemy_visible && alive_and_playing) {
            game::mp::audio::VoiceManager::Get().OnEnemySpotted(me, nullptr);
        }
        g_tactical_audio.prev_enemy_visible = any_enemy_visible;

        const uint32_t cur_life = Generation(me);
        if (mem::IsCommitted(player + 0x8E1)) {
            const uint16_t cur_grenades = kernel::G<uint16_t>(player + 0x286);
            const uint8_t cur_grenade_state = kernel::G<uint8_t>(player + 0x8E1);
            if (cur_life != g_tactical_audio.prev_grenade_life || !alive_and_playing) {
                g_tactical_audio.prev_grenade_life = cur_life;
                g_tactical_audio.prev_grenades = cur_grenades;
                g_tactical_audio.prev_grenade_state = cur_grenade_state;
            } else {
                const bool throw_started = (cur_grenade_state != 0 && g_tactical_audio.prev_grenade_state == 0 && cur_grenades > 0);
                const bool count_dropped = (cur_grenades < g_tactical_audio.prev_grenades && g_tactical_audio.prev_grenade_state == 0);
                if (throw_started || count_dropped) {
                    game::mp::audio::VoiceManager::Get().OnGrenadeThrow(me, nullptr);
                }
                g_tactical_audio.prev_grenades = cur_grenades;
                g_tactical_audio.prev_grenade_state = cur_grenade_state;
            }
        }

        const uint32_t local_weapon = kernel::R32(player + 0x29C);
        const uint32_t local_weapon_state = (local_weapon && mem::IsCommitted(local_weapon + 0xD8))
                                                ? kernel::R32(local_weapon + 0xD8)
                                                : 0;
        const bool local_reloading = alive_and_playing && (local_weapon_state == 4 || local_weapon_state == 5);
        if (local_reloading && !g_tactical_audio.prev_local_reloading) {
            game::mp::audio::VoiceManager::Get().OnReload(me, nullptr);
        }
        g_tactical_audio.prev_local_reloading = local_reloading;

        for (uint8_t r = 0; r < net::kMaxPlayers; ++r) {
            if (r == me || Health(r) <= 0.0f) {
                g_tactical_audio.prev_remote_reloading[r] = false;
                continue;
            }
            net::PlayerSample r_sample{};
            if (net::NetworkManager::Get().GetPlayerState(r, &r_sample) && r_sample.has_state) {
                const bool r_reloading = (r_sample.state.flags & (1u << 3)) != 0;
                if (r_reloading && !g_tactical_audio.prev_remote_reloading[r]) {
                    game::mp::audio::VoiceManager::Get().OnReload(r, r_sample.state.pos);
                }
                g_tactical_audio.prev_remote_reloading[r] = r_reloading;
            }
        }
    }

    // Native death belongs to campaign. Keep the local controller alive and
    // display authoritative PvP life in our HUD; no native corpse/restart.
    kernel::G<float>(player+layout::coop::kActorHealth)=std::max(12.f,Health(LocalId())*12.f);
}

static KillFeedManager g_kill_feed;
std::vector<KillFeedEntry> KillFeedSnapshot(){return g_kill_feed.Snapshot();}

void RecordKill(uint8_t killer_id, uint8_t victim_id, uint32_t weapon_wire_id, bool is_headshot, uint32_t match_id) {
    std::string killer_name;
    std::string victim_name;
    for (const auto& pl : net::NetworkManager::Get().GetPlayers()) {
        if (pl.id == killer_id && pl.active) killer_name = pl.name;
        if (pl.id == victim_id && pl.active) victim_name = pl.name;
    }
    if (killer_name.empty()) killer_name = (killer_id < net::kMaxPlayers ? TeamName(killer_id) : "World");
    if (victim_name.empty()) victim_name = (victim_id < net::kMaxPlayers ? TeamName(victim_id) : "Unknown");

    const std::string weapon_name=LookupWeaponName(weapon_wire_id);

    g_kill_feed.Add(killer_id, victim_id, killer_name, victim_name, weapon_name, is_headshot, match_id);
    killmark::OnKill(killer_id, victim_id, weapon_wire_id, is_headshot, match_id);
    LOGI("pvp: killfeed killer=%s (%u) victim=%s (%u) weapon=%s headshot=%d match=%u",
         killer_name.c_str(), killer_id, victim_name.c_str(), victim_id, weapon_name.c_str(), is_headshot ? 1 : 0, match_id);

    float victim_pos[3]{};
    const bool has_pos = (victim_id < net::kMaxPlayers && DeathPosition(victim_id, victim_pos));
    game::mp::audio::announcer::OnKill(killer_id, victim_id, weapon_wire_id, is_headshot, match_id);
    game::mp::audio::VoiceManager::Get().OnKill(killer_id, victim_id, is_headshot, has_pos ? victim_pos : nullptr);
}

void UpdateKillFeed(float dt) {
    g_kill_feed.Update(dt);
}

void ClearKillFeed() {
    g_kill_feed.Clear();
}

static thread_local bool s_in_remote_grenade_spawn = false;
static uint32_t s_last_grenade_thrower = 0xFF;
// Who threw the grenades in flight, by the time of the throw. The projectile
// slot the spawn hook read was not the grenade (EAX after the call), so every
// explosion on the dedicated server came from slot 0, the server itself: its
// team took no damage and the thrower's own team did.
std::mutex grenade_spawns_mutex;
std::deque<std::pair<uint8_t, uint64_t>> grenade_spawns;

void Reset() {
    std::lock_guard<std::recursive_mutex> state_lock(g_pvp_state_mutex);
    recorder_warp_requested.store(false);
    recorder_record_requested.store(false);
    recorder_boundary_requested.store(false);
    ClearKillFeed();
    killmark::Reset();
    game::mp::audio::announcer::Reset();
    g_voice_active.store(false, std::memory_order_release);
    game::mp::audio::VoiceManager::Get().Shutdown();
    g_health_regeneration.store(false, std::memory_order_relaxed);
    local_outside_since.store(0);
    g_slay_request.store(-1);
    g_slay_requested_at.store(0);
    game::g_scope_zoomed.store(false);
    blocked = 0;
    seen_in_play = 0;
    {
        std::lock_guard lock(inbox_mutex);
        inbox.clear();
    }
    active_epoch = 0;
    seed = 0;
    players = {};
    for (uint8_t i = 0; i < net::kMaxPlayers; ++i) View(i);
    ui_life = 0;
    pistol_match_key = 0;
    synced_equipped_life = 0;
    synced_equipped_weapon = 0;
    local_shot_count.store(0, std::memory_order_release);
    equipped_loadout.store(0);
    armory_command.store(0);
    stand_after_spawn.store(0);
    local_crouched.store(false);
    armory_moved.store(false);
    sent_loadout_request = 0;
    local_loadout_sequence = 0;
    applied_loadout_request = 0;
    acked_loadout_request = 0;
    equip_started_at = 0;
    game::coop::ResetArenaStartingKit();
    game::coop::ResetRemoteWeaponBanks();
    loadout_stage.store(0);
    loadout_choice.store(0);
    loadout_visible.store(false);
    equipment_pending.store(false);
    armory_until.store(0);
    match = {};
    rules = {};
    current_match = 0;
    match_revision = 0;
    sent_rematch_for = 0;
    preparing = false;
    prepare_at = 0;
    result_until = 0;
    match_publish_at = 0;
    rematch_ready = 0;
    rematch_request.store(0);
    team_switch_request.store(false);
    s_host_reset_requested.store(false);
    can_play.store(false);
    StoreMatch({});
    ready_view.store(false);
    retry_at = 0;
    magazines.clear();
    last_hit.store(0);
    last_hit_at.store(0);
    melee_request.store(false);
    enemy_los.store(false, std::memory_order_relaxed);
    enemy_visible_mask.store(0, std::memory_order_relaxed);
    g_audit_last_frame = 0;
    g_audit_last_world = 0;
    g_audit_have_frame = false;
    g_audit_probed_manager = 0;
    g_match_short_since = 0;
    g_match_last_phase = MatchPhase::Idle;
    g_stand_pulse_last = 0;
    g_death_view = {};
    // Leave g_loadout_menu_was_open untouched: loadout_visible=false makes DrawLoadoutMenu()
    // restore ImGui::GetIO().MouseDrawCursor=false on the render thread without a data race.
    g_sprint_state = {};
    g_probed_weapons_epoch = 0;
    g_tactical_audio = {};
    {
        std::lock_guard lock(grenade_spawns_mutex);
        grenade_spawns.clear();
    }
    s_last_grenade_thrower = 0xFF;
    s_in_remote_grenade_spawn = false;
    LOGI("pvp: reset complete");
}

void RecordGrenadeSpawn(uint8_t thrower) {
    std::lock_guard lock(grenade_spawns_mutex);
    const uint64_t now = Now();
    while (!grenade_spawns.empty() && now - grenade_spawns.front().second > 10000) grenade_spawns.pop_front();
    if (grenade_spawns.size() < 64) grenade_spawns.push_back({thrower, now});
}

uint32_t GetLastGrenadeThrower() {
    return s_last_grenade_thrower;
}

// The thrower of the grenade exploding now: the one thrown closest to a fuse ago.
uint32_t TakeGrenadeThrower() {
    constexpr int64_t kFuseMs = 2000;
    std::lock_guard lock(grenade_spawns_mutex);
    const uint64_t now = Now();
    auto best = grenade_spawns.end();
    int64_t best_error = 1500;  // further from a fuse than this: not this grenade
    for (auto it = grenade_spawns.begin(); it != grenade_spawns.end(); ++it) {
        const int64_t error = std::llabs(int64_t(now - it->second) - kFuseMs);
        if (error < best_error) { best_error = error; best = it; }
    }
    if (best == grenade_spawns.end()) return 0xFF;
    const uint32_t thrower = best->first;
    grenade_spawns.erase(best);
    return thrower;
}

void OnLocalGrenadeThrown(const float transform[16], const float velocity[4], uint32_t thrower_kind) {
    if (s_in_remote_grenade_spawn || !Enabled()) return;
    std::lock_guard<std::recursive_mutex> state_lock(g_pvp_state_mutex);
    if (!Enabled() || active_epoch != Adapter::Get().Session().GetStartEpoch()) return;
    const uint8_t me = LocalId();
    if (me == 0) RecordGrenadeSpawn(me);  // the host's own throw: it resolves the explosion

    // Cancel spawn invulnerability upon attacking
    if (me < net::kMaxPlayers) {
        players[me].protect_until = 0;
        protect_until_view[me].store(0);
    }

    net::coop::Event event;
    auto& s = event.state;
    s.start_epoch = active_epoch;
    s.event_type = uint8_t(net::coop::EventType::GrenadeThrow);
    s.native_b = current_match;
    s.damage_type = me;
    s.generation = me; // thrower player ID
    s.pos[0] = transform[12];
    s.pos[1] = transform[13];
    s.pos[2] = transform[14];
    s.dir[0] = velocity[0];
    s.dir[1] = velocity[1];
    s.dir[2] = velocity[2];

    LOGI("pvp: grenade_thrown side=%s me=%u pos=(%.2f,%.2f,%.2f) vel=(%.2f,%.2f,%.2f)",
         me == 0 ? "host" : "guest", me, s.pos[0], s.pos[1], s.pos[2], s.dir[0], s.dir[1], s.dir[2]);

    if (me == 0) {
        // Host broadcast to guests
        Adapter::Get().Session().PublishEvent(event);
    } else {
        // Guest submits command to Host
        Adapter::Get().Session().SubmitCommand(event);
    }
}

void SpawnNativeGrenade(const float transform[16], const float velocity[4], uint32_t thrower_id) {
    const uint32_t manager = R32(0x002D1998);
    if (!manager) return;

    if (!scratch) scratch = mem::AllocSystem(0x100, 16);
    if (!scratch) return;

    // scratch + 0x00: 64-byte 4x4 matrix
    // scratch + 0x40: 16-byte velocity vector
    std::memcpy(HostPtr(scratch), transform, 64);
    std::memcpy(HostPtr(scratch + 0x40), velocity, 16);

    auto& ctx = CurrentContext();
    const auto saved = ctx;

    ctx.edi = manager;
    s_in_remote_grenade_spawn = true;
    s_last_grenade_thrower = thrower_id;
    // Call native sub_001DD000(transform, velocity, thrower_actor, flag_trail)
    // Pass thrower = 3 (native player grenade), trail = 1 (smoke trail)
    CallGuest(ctx, 0x001DD000, {scratch, scratch + 0x40, 3, 1});
    s_last_grenade_thrower = 0xFF;
    s_in_remote_grenade_spawn = false;
    if (LocalId() == 0 && thrower_id < net::kMaxPlayers) RecordGrenadeSpawn(uint8_t(thrower_id));

    ctx = saved;
    LOGI("pvp: spawn_native_grenade thrower=%u pos=(%.2f,%.2f,%.2f) vel=(%.2f,%.2f,%.2f)",
         thrower_id, transform[12], transform[13], transform[14], velocity[0], velocity[1], velocity[2]);
}

void ResolveRadialExplosion(const float origin[3], float radius, float max_damage, uint32_t thrower_id) {
    if (LocalId() != 0 || !Enabled()) return;
    std::lock_guard<std::recursive_mutex> state_lock(g_pvp_state_mutex);
    if (LocalId() != 0 || !Enabled() || active_epoch != Adapter::Get().Session().GetStartEpoch()) return;
    const uint64_t now = Now();
    if (preparing || match.Phase() != MatchPhase::Playing) return;

    LOGI("pvp: radial_explosion at=(%.2f,%.2f,%.2f) radius=%.2f damage=%.2f thrower=%u",
         origin[0], origin[1], origin[2], radius, max_damage, thrower_id);

    const uint8_t present_mask = net::NetworkManager::Get().GetPresentMask();
    const uint8_t shooter = (thrower_id < net::kMaxPlayers) ? static_cast<uint8_t>(thrower_id) : 0;

    for (uint8_t victim = 0; victim < net::kMaxPlayers; ++victim) {
        if (!(present_mask & (1u << victim))) continue;
        if (shooter != victim && !game::mp::ActiveMode()->CanDamage(shooter, victim)) continue;

        auto& b = players[victim];
        if (!b.generation || b.hp <= 0 || b.awaiting_spawn || now < b.protect_until) continue;

        float feet[3]{};
        if (!Feet(victim, feet)) continue;

        // Distance from explosion origin to victim chest
        const float target_pt[3] = {feet[0], feet[1] + 1.0f, feet[2]};
        const float dx = target_pt[0] - origin[0];
        const float dy = target_pt[1] - origin[1];
        const float dz = target_pt[2] - origin[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);

        if (dist > radius) continue;

        // Line-of-sight check against world collision
        float obstruction[3]{};
        uint32_t victim_actor = 0;
        if (auto* body = BodyManager::GetBodyForPlayer(victim)) victim_actor = body->Actor();
        if (Trace(origin, target_pt, obstruction, victim_actor)) {
            const float odx = obstruction[0] - origin[0];
            const float ody = obstruction[1] - origin[1];
            const float odz = obstruction[2] - origin[2];
            const float obs_dist = std::sqrt(odx * odx + ody * ody + odz * odz);
            if (obs_dist < dist - 0.4f) {
                // Obstructed by solid wall
                continue;
            }
        }

        // Linear radial falloff: 100% damage at epicenter, 0% at edge
        const float falloff = std::clamp(1.0f - (dist / radius), 0.0f, 1.0f);
        const float damage = std::clamp(max_damage * falloff, 5.0f, 150.0f);

        b.hp = std::max(0.0f, b.hp - damage);
        b.regeneration.Damaged(now); // self-inflicted grenades also restart the delay
        if (shooter != victim && shooter < net::kMaxPlayers) { b.last_attacker = shooter; b.last_damaged_at = now; }
        game::mp::audio::VoiceManager::Get().OnPlayerDamaged(victim, b.hp, damage, feet);

        LOGI("pvp: grenade_hit shooter=%u victim=%u dist=%.2f dmg=%.1f hp=%.1f",
             shooter, victim, dist, damage, b.hp);

        constexpr uint16_t kGrenadeWeaponWireId = 14;

        if (b.hp == 0.0f) {
            match.Eliminate(current_match, shooter, victim, b.generation, now);
            b.has_death = true;
            std::copy_n(feet, 3, b.death_position);
            if (shooter != victim) {
                players[shooter].kills++;
            }
            b.deaths++;
            b.respawn_at = now + game::mp::ActiveMode()->GetRespawnDelayMs(victim);
            game::mp::ActiveMode()->OnPlayerKilled(shooter, victim, kGrenadeWeaponWireId, false);
            Publish(shooter, false);
            RecordKill(shooter, victim, kGrenadeWeaponWireId, false, current_match);
        }

        if (shooter == LocalId()) {
            last_hit.store(uint8_t(HitRegion::Torso));
            last_hit_at.store(now);
        }
        Publish(victim, false, HitRegion::Torso, shooter, kGrenadeWeaponWireId);
    }
}

void DrawKillFeed(void* draw_list) {
    auto* draw = static_cast<ImDrawList*>(draw_list);
    if (!draw) return;

    const auto entries = g_kill_feed.Snapshot();
    if (entries.empty()) return;

    const ImGuiIO& io = ImGui::GetIO();
    const float screen_w = io.DisplaySize.x;
    const float screen_h = io.DisplaySize.y;
    if (screen_w <= 0.0f || screen_h <= 0.0f) return;

    // Calculate responsive game frame bounds (respects pillarboxing and aspect ratio)
    const float aspect = game::Aspect();
    const float frame_w = (aspect > 0.1f) ? std::min(screen_w, screen_h * aspect) : screen_w;
    const float frame_h = (aspect > 0.1f) ? (frame_w / aspect) : screen_h;
    const float frame_x = (screen_w - frame_w) * 0.5f;
    const float frame_y = (screen_h - frame_h) * 0.5f;

    // Right margin: aligns with the inside right edge of the game viewport
    const float right_margin = (screen_w - (frame_x + frame_w)) + std::max(20.0f, frame_w * 0.025f);

    // Responsive Y: Black's native weapon and ammo HUD takes the top ~22-23% of the rendered game frame.
    // Placing current_y below this threshold ensures it NEVER overlaps the ammo/grenades counter on any resolution.
    float current_y = frame_y + std::max(115.0f, frame_h * 0.245f);

    const float ui_scale = std::clamp(frame_h / 720.0f, 0.85f, 1.35f);
    const float row_h = std::round(28.0f * ui_scale);
    const float row_gap = std::round(6.0f * ui_scale);
    const uint8_t me = LocalId();

    auto draw_headshot_icon = [&](ImVec2 c, float r, ImU32 col) {
        draw->AddCircle(c, r, col, 16, 1.6f * ui_scale);
        draw->AddCircleFilled(c, r * 0.28f, col, 12);
        const float tick = r * 1.45f;
        const float inner = r * 0.65f;
        draw->AddLine(ImVec2(c.x - tick, c.y), ImVec2(c.x - inner, c.y), col, 1.4f * ui_scale);
        draw->AddLine(ImVec2(c.x + inner, c.y), ImVec2(c.x + tick, c.y), col, 1.4f * ui_scale);
        draw->AddLine(ImVec2(c.x, c.y - tick), ImVec2(c.x, c.y - inner), col, 1.4f * ui_scale);
        draw->AddLine(ImVec2(c.x, c.y + inner), ImVec2(c.x, c.y + tick), col, 1.4f * ui_scale);
    };
    auto draw_weapon_glyph = [&](ImVec2 c, float s, const std::string& wname, ImU32 col) {
        if (wname == "Grenade") {
            // Crisp radial burst icon for grenade kills
            draw->AddCircleFilled(c, s * 0.35f, col, 10);
            for (int k = 0; k < 6; ++k) {
                const float ang = k * 1.0471975f;
                draw->AddLine(ImVec2(c.x + std::cos(ang) * s * 0.45f, c.y + std::sin(ang) * s * 0.45f),
                              ImVec2(c.x + std::cos(ang) * s * 0.95f, c.y + std::sin(ang) * s * 0.95f),
                              col, 1.5f * ui_scale);
            }
        } else if (wname == "Melee") {
            // Diagonal impact slash icon for melee kills
            draw->AddLine(ImVec2(c.x - s * 0.8f, c.y + s * 0.6f), ImVec2(c.x + s * 0.8f, c.y - s * 0.6f), col, 2.0f * ui_scale);
            draw->AddLine(ImVec2(c.x - s * 0.3f, c.y - s * 0.5f), ImVec2(c.x + s * 0.4f, c.y + s * 0.5f), col, 1.3f * ui_scale);
        } else {
            // Compact directional bullet / chevron glyph
            const ImVec2 p0(c.x - s * 0.65f, c.y - s * 0.32f);
            const ImVec2 p1(c.x + s * 0.20f, c.y - s * 0.32f);
            const ImVec2 p2(c.x + s * 0.85f, c.y);
            const ImVec2 p3(c.x + s * 0.20f, c.y + s * 0.32f);
            const ImVec2 p4(c.x - s * 0.65f, c.y + s * 0.32f);
            ImVec2 pts[5] = {p0, p1, p2, p3, p4};
            draw->AddConvexPolyFilled(pts, 5, col);
        }
    };

    for (const auto& entry : entries) {
        float alpha_factor = 1.0f;
        if (entry.time_remaining < KillFeedManager::kFadeDuration) {
            alpha_factor = std::clamp(entry.time_remaining / KillFeedManager::kFadeDuration, 0.0f, 1.0f);
        }
        if (alpha_factor <= 0.0f) continue;

        // Smooth slide-in during the first 160 ms of display
        const float age = std::max(0.0f, entry.total_duration - entry.time_remaining);
        const float slide_t = std::clamp(age / 0.16f, 0.0f, 1.0f);
        const float slide_offset = (1.0f - slide_t) * (1.0f - slide_t) * 26.0f * ui_scale;
        const uint8_t a = static_cast<uint8_t>(alpha_factor * 255.0f);

        const bool self_or_env = (entry.killer_id == entry.victim_id || entry.killer_name.empty() || entry.killer_name == "Environment");
        const ImVec2 killer_sz = self_or_env ? ImVec2(0, 0) : ImGui::CalcTextSize(entry.killer_name.c_str());
        const ImVec2 weapon_sz = ImGui::CalcTextSize(entry.weapon_name.c_str());
        const ImVec2 victim_sz = ImGui::CalcTextSize(entry.victim_name.c_str());

        const float pad_x = 10.0f * ui_scale;
        const float gap = 7.0f * ui_scale;
        const float icon_w = 13.0f * ui_scale;
        const float pill_pad = 6.0f * ui_scale;
        const float pill_w = pill_pad * 2 + icon_w + 4.0f * ui_scale + weapon_sz.x;
        const float hs_icon_w = entry.is_headshot ? (15.0f * ui_scale) : 0.0f;

        float total_w = pad_x * 2 + pill_w + gap + victim_sz.x;
        if (!self_or_env) total_w += killer_sz.x + gap;
        if (entry.is_headshot) total_w += hs_icon_w + gap;

        const float x_max = screen_w - right_margin + slide_offset;
        const float x_min = x_max - total_w;
        const ImVec2 box_min(x_min, current_y);
        const ImVec2 box_max(x_max, current_y + row_h);

        const bool local_is_killer = !self_or_env && (entry.killer_id == me);
        const bool local_is_victim = (entry.victim_id == me);

        const ImU32 bg_col = local_is_killer
            ? IM_COL32(34, 38, 26, static_cast<uint32_t>(alpha_factor * 232.0f))
            : local_is_victim
                ? IM_COL32(42, 24, 22, static_cast<uint32_t>(alpha_factor * 232.0f))
                : IM_COL32(20, 25, 19, static_cast<uint32_t>(alpha_factor * 222.0f));
        const ImU32 border_col = local_is_killer
            ? IM_COL32(212, 177, 115, static_cast<uint32_t>(alpha_factor * 175.0f))
            : local_is_victim
                ? IM_COL32(232, 145, 119, static_cast<uint32_t>(alpha_factor * 175.0f))
                : IM_COL32(60, 72, 50, static_cast<uint32_t>(alpha_factor * 190.0f));
        const ImU32 accent_col = local_is_killer
            ? IM_COL32(212, 177, 115, a)
            : local_is_victim
                ? IM_COL32(232, 145, 119, a)
                : self_or_env
                    ? IM_COL32(170, 175, 160, a)
                    : game::mp::ActiveMode()->GetTeamColor(entry.killer_id, a);

        draw->AddRectFilled(box_min, box_max, bg_col, 4.0f);
        draw->AddRect(box_min, box_max, border_col, 4.0f, 0, 1.0f);
        draw->AddRectFilled(box_min, ImVec2(box_min.x + 3.0f, box_max.y), accent_col, 0.0f);

        float cur_x = x_min + pad_x + 2.0f;
        const float mid_y = current_y + row_h * 0.5f;
        const float text_y = mid_y - victim_sz.y * 0.5f;

        if (!self_or_env) {
            const ImU32 killer_col = local_is_killer
                ? IM_COL32(238, 210, 145, a)
                : game::mp::ActiveMode()->GetTeamColor(entry.killer_id, a);
            draw->AddText(ImVec2(cur_x + 1, text_y + 1), IM_COL32(0, 0, 0, static_cast<uint32_t>(alpha_factor * 190.0f)), entry.killer_name.c_str());
            draw->AddText(ImVec2(cur_x, text_y), killer_col, entry.killer_name.c_str());
            cur_x += killer_sz.x + gap;
        }

        // Styled weapon pill with category glyph (no raw brackets)
        const ImVec2 pill_min(cur_x, current_y + 3.5f * ui_scale);
        const ImVec2 pill_max(cur_x + pill_w, current_y + row_h - 3.5f * ui_scale);
        draw->AddRectFilled(pill_min, pill_max, IM_COL32(12, 15, 11, static_cast<uint32_t>(alpha_factor * 215.0f)), 3.0f);
        draw->AddRect(pill_min, pill_max, IM_COL32(72, 86, 62, static_cast<uint32_t>(alpha_factor * 180.0f)), 3.0f, 0, 1.0f);
        const ImU32 glyph_col = (entry.weapon_name == "Grenade")
            ? IM_COL32(245, 165, 85, a)
            : (entry.weapon_name == "Melee")
                ? IM_COL32(225, 225, 220, a)
                : IM_COL32(212, 177, 115, a);
        draw_weapon_glyph(ImVec2(cur_x + pill_pad + icon_w * 0.45f, mid_y), 5.5f * ui_scale, entry.weapon_name, glyph_col);
        draw->AddText(ImVec2(cur_x + pill_pad + icon_w + 4.0f * ui_scale, mid_y - weapon_sz.y * 0.5f),
                      IM_COL32(235, 232, 220, a), entry.weapon_name.c_str());
        cur_x += pill_w + gap;

        if (entry.is_headshot) {
            draw_headshot_icon(ImVec2(cur_x + hs_icon_w * 0.5f, mid_y), 5.2f * ui_scale, IM_COL32(245, 92, 78, a));
            cur_x += hs_icon_w + gap;
        }

        const ImU32 victim_col = local_is_victim
            ? IM_COL32(245, 170, 150, a)
            : game::mp::ActiveMode()->GetTeamColor(entry.victim_id, a);
        draw->AddText(ImVec2(cur_x + 1, text_y + 1), IM_COL32(0, 0, 0, static_cast<uint32_t>(alpha_factor * 190.0f)), entry.victim_name.c_str());
        draw->AddText(ImVec2(cur_x, text_y), victim_col, entry.victim_name.c_str());

        current_y += row_h + row_gap;
    }
}

// ---------------------------------------------------------------------------
// Interactive Spawn Recorder
// ---------------------------------------------------------------------------
namespace {
struct RecordedSpawn {
    uint8_t team;
    float x, y, z;
    float yaw;
};
static std::vector<RecordedSpawn> s_recorded_spawns;
static std::atomic<uint8_t> s_recorder_team{0}; // 0 = Black Ops, 1 = Seventh Wave
static std::atomic<bool> s_recorder_active{[] {
    const char* env = std::getenv("BLACK_SPAWN_RECORDER");
    return env && env[0] != '0' && env[0] != '\0';
}()};
static std::mutex s_recorder_mutex;
static std::string s_last_recorded_message;
static float s_last_recorded_timer = 0.0f;
} // namespace

void RequestRecordSpawnPoint() {
    recorder_record_requested.store(true);
}
void RecordSpawnPointOnJump(uint32_t player) {
    if (!player || !s_recorder_active.load(std::memory_order_relaxed)) return;
    const float x = kernel::G<float>(player + layout::coop::kActorPosition);
    const float y = kernel::G<float>(player + layout::coop::kActorPosition + 4);
    const float z = kernel::G<float>(player + layout::coop::kActorPosition + 8);
    const float yaw = kernel::G<float>(player + 0x508);
    const uint8_t team = s_recorder_team.load(std::memory_order_relaxed);

    size_t count_team = 0;
    {
        std::lock_guard<std::mutex> lock(s_recorder_mutex);
        s_recorded_spawns.push_back({team, x, y, z, yaw});
        for (const auto& s : s_recorded_spawns) {
            if (s.team == team) ++count_team;
        }
    }

    const char* team_name = (team == 0) ? "Black Ops" : "Seventh Wave";
    LOGI("[SPAWN_RECORDED] Team: %s (#%zu) -> pos={%.2ff, %.2ff, %.2ff} yaw=%.1ff",
         team_name, count_team, x, y, z, yaw);
    std::printf("\n======================================================\n");
    std::printf("[SPAWN GRAVADO COM SUCESSO] %s #%zu\n", team_name, count_team);
    std::printf("  Posicao: (X=%.2f, Y=%.2f, Z=%.2f) Yaw=%.1f deg\n", x, y, z, yaw);
    std::printf("  Codigo C++:\n    {%.2ff, %.2ff, %.2ff, %.1ff, \"%s Point %zu\"},\n",
                x, y, z, yaw, (team == 0) ? "BO" : "SW", count_team);
    std::printf("======================================================\n\n");
    std::fflush(stdout);

    std::filesystem::create_directories("out");
    FILE* f = std::fopen("out/recorded_spawns.txt", "a");
    if (f) {
        std::fprintf(f, "    {%.2ff, %.2ff, %.2ff, %.1ff, \"%s Point %zu\"},\n",
                     x, y, z, yaw, (team == 0) ? "BO" : "SW", count_team);
        std::fflush(f);
        std::fclose(f);
    }

    char buf[128];
    std::snprintf(buf, sizeof(buf), "PONTO REGISTRADO! %s #%zu em (%.1f, %.1f) yaw=%.0f deg",
                  team_name, count_team, x, z, yaw);
    {
        std::lock_guard<std::mutex> lock(s_recorder_mutex);
        s_last_recorded_message = buf;
        s_last_recorded_timer = 3.0f;
    }
}

void ToggleSpawnRecorderTeam() {
    uint8_t curr = s_recorder_team.load(std::memory_order_relaxed);
    uint8_t next = (curr == 0) ? 1 : 0;
    s_recorder_team.store(next, std::memory_order_relaxed);
    const char* team_name = (next == 0) ? "Black Ops (East base)" : "Seventh Wave (West base)";
    LOGI("[SPAWN_RECORDER] Time ativo alternado para: %s", team_name);
    std::printf("\n>>> [F7] TIME ATIVO ALTERNADO PARA: %s <<<\n\n", (next == 0) ? "BLACK OPS" : "SEVENTH WAVE");
    std::fflush(stdout);
    char buf[128];
    std::snprintf(buf, sizeof(buf), "TIME ATIVO: %s", (next == 0) ? "BLACK OPS" : "SEVENTH WAVE");
    {
        std::lock_guard<std::mutex> lock(s_recorder_mutex);
        s_last_recorded_message = buf;
        s_last_recorded_timer = 2.5f;
    }
}

void ResetSpawnRecorder() {
    {
        std::lock_guard<std::mutex> lock(s_recorder_mutex);
        s_recorded_spawns.clear();
        s_last_recorded_message = "MARCACAO REINICIADA! Todos os pontos foram apagados.";
        s_last_recorded_timer = 3.0f;
    }
    FILE* f = std::fopen("out/recorded_spawns.txt", "w");
    if (f) {
        std::fprintf(f, "// Spawn points recorded by jumping (reset)\n");
        std::fclose(f);
    }
    std::printf("\n======================================================\n");
    std::printf("[SPAWN RECORDER] MARCACAO REINICIADA COM SUCESSO!\n");
    std::printf("======================================================\n\n");
    std::fflush(stdout);
    LOGI("[SPAWN_RECORDER] Marcacao reiniciada.");
}

void WarpToStreet() {
    // Called by SDL/ImGui on the host thread; guest calls belong in Frame().
    recorder_warp_requested.store(true);
}
namespace {
void ApplyRecorderWarp() {
    const uint32_t world = kernel::R32(layout::kWorld);
    if (!world) return;
    static bool s_warp_bank = false;
    s_warp_bank = !s_warp_bank;
    // Alternate between East Street entrance (-42, 1, 30) and West Bank Plaza (-88, 1, 30)
    float pos[3] = {s_warp_bank ? -88.0f : -42.0f, 1.0f, 30.0f};
    float yaw = s_warp_bank ? 90.0f : -90.0f;
    if (CemeterySurvey()) {
        pos[0] = kCemeterySurveySpawn.x;
        pos[1] = kCemeterySurveySpawn.y;
        pos[2] = kCemeterySurveySpawn.z;
        yaw = kCemeterySurveySpawn.yaw;
    }
    Teleport(pos, yaw, true, true);
    char buf[128];
    std::snprintf(buf, sizeof(buf), "TELEPORTADO PARA: %s",
                  CemeterySurvey() ? "PONTO DE TESTE DO CEMITERIO" :
                  (s_warp_bank ? "PRACA DO BANCO (OESTE)" : "RUA PRINCIPAL (LESTE)"));
    {
        std::lock_guard<std::mutex> lock(s_recorder_mutex);
        s_last_recorded_message = buf;
        s_last_recorded_timer = 2.5f;
    }
    std::printf("\n>>> [F6] TELEPORTADO PARA: %s <<<\n\n",
                CemeterySurvey() ? "PONTO DE TESTE DO CEMITERIO" :
                (s_warp_bank ? "PRACA DO BANCO (OESTE)" : "RUA PRINCIPAL (LESTE)"));
    std::fflush(stdout);
}
} // namespace

uint8_t SpawnRecorderTeam() {
    return s_recorder_team.load(std::memory_order_relaxed);
}

size_t SpawnRecorderCount(uint8_t team) {
    std::lock_guard<std::mutex> lock(s_recorder_mutex);
    size_t count = 0;
    for (const auto& s : s_recorded_spawns) {
        if (s.team == team) ++count;
    }
    return count;
}

// F4 in the spawn recorder: a corner of the arena's outline, in order around it.
void RequestRecordBoundaryPoint() { recorder_boundary_requested.store(true); }
void RecordBoundaryPoint(uint32_t player) {
    if (!player || !s_recorder_active.load(std::memory_order_relaxed)) return;
    const float x = kernel::G<float>(player + layout::coop::kActorPosition);
    const float z = kernel::G<float>(player + layout::coop::kActorPosition + 8);
    static size_t corners = 0;
    ++corners;
    LOGI("[BOUNDARY_RECORDED] #%zu -> {%.2ff, %.2ff}", corners, x, z);
    std::filesystem::create_directories("out");
    if (FILE* f = std::fopen("out/recorded_boundary.txt", "a")) {
        std::fprintf(f, "    {%.2ff, %.2ff},  // corner %zu\n", x, z, corners);
        std::fclose(f);
    }
    char buf[128];
    std::snprintf(buf, sizeof(buf), "BORDA #%zu registrada em (%.1f, %.1f)", corners, x, z);
    std::lock_guard<std::mutex> lock(s_recorder_mutex);
    s_last_recorded_message = buf;
    s_last_recorded_timer = 3.0f;
}

// The local player outside the arena: a warning with the seconds left, at the top of the frame.
void DrawArenaWarning(void* draw_list) {
    auto* draw = static_cast<ImDrawList*>(draw_list);
    const uint64_t since = local_outside_since.load();
    if (!draw || !since) return;
    const uint64_t elapsed = Now() - since;
    const int left = elapsed >= kArenaGraceMs ? 0 : int((kArenaGraceMs - elapsed + 999) / 1000);
    char text[96];
    std::snprintf(text, sizeof(text), "VOLTE PARA A AREA DE COMBATE  %d", left);
    const ImGuiIO& io = ImGui::GetIO();
    const float size = ImGui::GetFontSize() * 1.6f;
    const ImVec2 extent = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    const ImVec2 at((io.DisplaySize.x - extent.x) * 0.5f, io.DisplaySize.y * 0.30f);
    const auto alpha = uint8_t(160 + 95 * ((elapsed / 250) % 2));  // blinks
    draw->AddRectFilled(ImVec2(at.x - 16, at.y - 8), ImVec2(at.x + extent.x + 16, at.y + extent.y + 8), IM_COL32(0, 0, 0, 150), 4.0f);
    draw->AddText(ImGui::GetFont(), size, at, IM_COL32(255, 70, 50, alpha), text);
}

bool SpawnRecorderActive() {
    return s_recorder_active.load(std::memory_order_relaxed);
}

void SetSpawnRecorderActive(bool active) {
    s_recorder_active.store(active, std::memory_order_relaxed);
}

const char* SpawnRecorderLastMessage() {
    static std::string msg_copy;
    std::lock_guard<std::mutex> lock(s_recorder_mutex);
    msg_copy = s_last_recorded_message;
    return msg_copy.c_str();
}

float SpawnRecorderMessageTimer() {
    std::lock_guard<std::mutex> lock(s_recorder_mutex);
    return s_last_recorded_timer;
}

void UpdateSpawnRecorder(float dt) {
    std::lock_guard<std::mutex> lock(s_recorder_mutex);
    if (s_last_recorded_timer > 0.0f) {
        s_last_recorded_timer = std::max(0.0f, s_last_recorded_timer - dt);
    }
}
}
