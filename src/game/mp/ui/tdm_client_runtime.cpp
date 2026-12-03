#include "tdm_client_runtime.h"
#include "core/log.h"
#include "imgui.h"
#include "common/menu.h"
#include "common/mouse_keyboard.h"

#if defined(BLACK_TDM_TLS)
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif
#include <toml++/toml.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>
#include "mp_puppet.h"
#include "mp_jump.h"
#include "mp_weapon.h"
#include "multiplayer.h"
#include "net/tdm/social_wire.h"
#include "net/tdm/arsenal_wire.h"
#include "layout.h"
#include "net/tdm/tls_client.h"
#include "net/tdm/motion_wire.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"
#include "mp_map_registry.h"

namespace game::tdm::client_runtime {
namespace {
namespace tdm = net::tdm;
namespace wire = net::tdm::gameplay;
namespace motion = net::tdm::motion;
using Body = coop::Body;
std::atomic<bool> enabled{false};
std::atomic<uint64_t> snapshots{0}, assignments{0}, replies{0}, failures{0}, ticks{0};
std::atomic<unsigned> connected{0}, admitted{0}, rendered{0}, visible{0}, stage{0};
std::unique_ptr<tdm::tls::Client> client;
struct ConnectRequest { std::string config, address; uint16_t port = 0; };
std::mutex request_mutex;
std::optional<ConnectRequest> pending_connect;
std::string status_error;
std::atomic<ConnectionState> connection_state{ConnectionState::Idle};
// Engine-thread state; the main loop only reads the atomics above.
std::array<std::unique_ptr<Body>, 8> bodies;
std::array<std::optional<tdm::ParticipantRef>, 8> owners;
std::array<std::optional<tdm::combat::LifeRef>, 8> lives;
std::optional<wire::Assigned> assignment;
std::optional<wire::SnapshotState> snapshot;
std::optional<motion::RootState> root;
std::optional<wire::SnapshotState> coherent_snapshot;
std::optional<motion::RootState> coherent_root;
std::optional<tdm::combat::LifeRef> input_life;
std::atomic<bool> input_ready{false}, view_ready{false};
std::atomic<float> view_yaw{0}, view_pitch{0};
std::mutex input_mutex;
int16_t pad_x=0,pad_y=0;
uint32_t pad_flags=0;
bool fire_held=false;
uint32_t held_actions=0,pressed_actions=0;
namespace aw=tdm::arsenal_wire;
std::optional<aw::Inventory> inventory,hud_inventory;
// Match observation to the map selected for this session.
uint8_t ExpectedNativeLevel() {
    return game::mp::map::ActiveMap()->native_level_index;
}
std::optional<uint64_t> pending_action;
uint64_t action_sequence=0,action_at=0,next_action=0,next_inventory=0,inventory_at=0;
bool inventory_pending=false;
std::optional<uint32_t> chosen_weapon;
uint32_t local_equipped_weapon=0;
std::optional<tdm::combat::LifeRef> local_equipped_life;

uint64_t shot_sequence=0,next_shot=0,shot_at=0;
std::optional<uint64_t> pending_shot;
float look_x=0,look_y=0;
float local_yaw=0,local_pitch=0;
uint64_t input_sequence=0,next_input=0,root_at=0,next_root=0;
uint32_t camera_scratch=0;
bool root_pending=false;
bool started = false, failed = false, state_pending = false, ping_pending = false;
uint64_t opened_at = 0, request_at = 0, ping_at = 0, next_state = 0, next_ping = 0, nonce = 0;
namespace sw=tdm::social_wire;
std::mutex hud_mutex;
std::optional<sw::MatchState> match_state,hud_match;
std::optional<wire::SnapshotState> hud_combat;
std::optional<tdm::ParticipantRef> hud_owner;
std::deque<tdm::social::Message> hud_chat;
std::string hud_notice;
std::atomic<bool> ui_capturing{false},dismiss_ui{false};
struct UICommand {
    enum class Kind {Chat,Team,Stage,Reset} kind;
    uint64_t epoch=0,revision=0;
    tdm::social::Channel channel=tdm::social::Channel::Global;
    std::string text;
    tdm::combat::Team team=tdm::combat::Team::BlackOps;
    tdm::social::Rules rules;
};
std::deque<UICommand> ui_commands;
uint64_t social_sequence=0,next_match=0,match_at=0;
bool match_pending=false;
std::optional<uint64_t> chat_pending,admin_pending,team_pending;
uint64_t chat_at=0,admin_at=0,team_at=0;
void Notice(std::string value){std::lock_guard lock(hud_mutex);hud_notice=std::move(value);}
uint64_t next_report = 0; // Main-thread-only reporting schedule.

uint64_t Now() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
void ChangeStatus(ConnectionState value, std::string error = {}) {
    std::lock_guard lock(request_mutex);
    status_error = std::move(error);
    connection_state.store(value, std::memory_order_release);
}
void Retire(size_t slot) {
    if (bodies[slot]) bodies[slot]->RetireNativeBody();
    owners[slot].reset(); lives[slot].reset();
}
void RetireAll() {
    for (size_t slot = 0; slot < bodies.size(); ++slot) Retire(slot);
    rendered = visible = 0;
    local_equipped_weapon = 0;
    local_equipped_life.reset();
}
void ResetMotion(bool keep_request=false,bool preserve_input_identity=false) {
    input_ready=false;view_ready=false;
    root.reset();coherent_root.reset();coherent_snapshot.reset();
    if(!keep_request){
        root_pending=match_pending=inventory_pending=false;inventory.reset();pending_action.reset();root_at=next_root=match_at=next_match=0;
        match_state.reset();chat_pending.reset();admin_pending.reset();team_pending.reset();
        std::lock_guard lock(hud_mutex);hud_match.reset();hud_combat.reset();hud_owner.reset();hud_chat.clear();ui_commands.clear();hud_inventory.reset();chosen_weapon.reset();
    }
    next_input=0;
    if(!preserve_input_identity){input_life.reset();input_sequence=shot_sequence=0;local_yaw=local_pitch=0;}
    pending_shot.reset();next_shot=shot_at=0;
    std::lock_guard lock(input_mutex);pad_x=pad_y=0;pad_flags=0;fire_held=false;held_actions=pressed_actions=0;look_x=look_y=0;
}
void Fail(const char* category) {
    if (failed) return;
    failed = true; ++failures; stage = 7;
    connected = admitted = 0;
    assignment.reset(); snapshot.reset();
    ResetMotion();
    state_pending = ping_pending = false;
    RetireAll();
    if (client) client->Stop();
    ChangeStatus(ConnectionState::Failed, category);
    LOGE("tdm_client: result=failed reason=%s", category);
}
bool Send(wire::Kind kind, std::span<const uint8_t> payload) {
    const auto encoded = wire::Encode(kind, payload);
    return encoded && client->Send(*encoded);
}
void PairMotion() {
    if(!snapshot || !root || !assignment)return;
    const auto& current_own=root->entries[assignment->owner.slot];
    if(snapshot->run!=root->run || snapshot->map_epoch!=root->map_epoch || !current_own ||
       current_own->owner!=assignment->owner || current_own->life!=assignment->life){
        input_ready=false;view_ready=false;return;
    }
    for(size_t slot=0;slot<bodies.size();++slot){
        const auto& core=snapshot->entries[slot];const auto& pose=root->entries[slot];
        if(bool(core)!=bool(pose) || (core && (core->owner!=pose->owner || core->life!=pose->life)))return;
    }
    const auto& own=root->entries[assignment->owner.slot];
    const auto& health=snapshot->entries[assignment->owner.slot];
    if(!own || own->owner!=assignment->owner || own->life!=assignment->life)return;
    coherent_root=root;coherent_snapshot=snapshot;
    if(!input_life || *input_life!=own->life){
        input_life=own->life;input_sequence=shot_sequence=action_sequence=0;inventory.reset();next_input=next_shot=0;
        local_equipped_weapon=0;local_equipped_life.reset();
        local_yaw=own->yaw;local_pitch=own->pitch;
        std::lock_guard lock(input_mutex);look_x=look_y=0;
    }
    const bool alive=health && health->health>0;
    input_ready=alive;view_yaw=local_yaw;view_pitch=local_pitch;view_ready=alive;
}
void Apply(const wire::Frame& frame) {
    switch (frame.kind) {
    case wire::Kind::Assigned: {
        const auto value = wire::DecodeAssigned(frame.Payload());
        if (!value || (assignment && assignment->owner != value->owner)) { Fail("invalid_assignment"); return; }
        if (assignment && assignment->life != value->life) { snapshot.reset(); ResetMotion(true); RetireAll(); }
        assignment = value; admitted = 1; ++assignments; stage = 4;
        ChangeStatus(ConnectionState::Admitted);
        LOGI("tdm_client: assigned connection=%llu slot=%u entity=%llu life=%llu team=%u",
             static_cast<unsigned long long>(value->owner.connection), unsigned(value->owner.slot),
             static_cast<unsigned long long>(value->life.entity.value),
             static_cast<unsigned long long>(value->life.generation), unsigned(value->team));
        return;
    }
    case wire::Kind::Snapshot: {
        const auto value = wire::DecodeSnapshot(frame.Payload());
        if (!assignment || !state_pending || !value || value->run != assignment->owner.run) {
            Fail("invalid_snapshot"); return;
        }
        state_pending = false;
        if (snapshot && (value->map_epoch < snapshot->map_epoch ||
            (value->map_epoch == snapshot->map_epoch && value->revision < snapshot->revision))) return;
        const auto& own = value->entries[assignment->owner.slot];
        if (!own || own->owner != assignment->owner) { Fail("snapshot_missing_owner"); return; }
        if (snapshot && value->map_epoch != snapshot->map_epoch) {RetireAll();ResetMotion(true);}
        if(assignment->life!=own->life){input_ready=false;view_ready=false;input_life.reset();}
        snapshot = value; ++snapshots; stage = 5;
        // The authenticated authority owns the current life/team, including
        // respawns. The client never supplies those values to the server.
        assignment->life = own->life; assignment->team = own->team;
        PairMotion();
        return;
    }
    case wire::Kind::RootState: {
        const auto value=motion::DecodeRootState(frame.Payload());
        if(!assignment || !root_pending || !value || value->run!=assignment->owner.run){Fail("Invalid server root state.");return;}
        root_pending=false;
        if(root && (value->map_epoch<root->map_epoch || (value->map_epoch==root->map_epoch && value->revision<root->revision)))return;
        root=value;PairMotion();return;
    }
    case wire::Kind::MatchState: {
        const auto value=sw::DecodeMatchState(frame.Payload());
        if(!assignment||!match_pending||!value||value->run!=assignment->owner.run){Fail("Invalid match state.");return;}
        match_pending=false;
        if(match_state&&(value->epoch<match_state->epoch||(value->epoch==match_state->epoch&&value->revision<match_state->revision)))return;
        const auto& own=value->entries[assignment->owner.slot];
        if(!own||own->owner!=assignment->owner){Fail("Match state missing owner.");return;}
        match_state=value;
        {std::lock_guard lock(hud_mutex);hud_match=value;hud_owner=assignment->owner;}
        return;
    }
    case wire::Kind::TeamReply: {
        const auto value=sw::DecodeTeamReply(frame.Payload());
        if(!value||!team_pending||value->request_id!=*team_pending){Fail("Invalid team reply.");return;}
        team_pending.reset();
        Notice(value->status==sw::TeamStatus::Queued?"Team change queued for your next respawn.":
               value->status==sw::TeamStatus::Cancelled?"Pending team change cancelled.":"Team change refused: balance, capacity or match state.");return;
    }
    case wire::Kind::ChatAck: {
        const auto value=sw::DecodeChatAck(frame.Payload());
        if(!value||!chat_pending||value->request_sequence!=*chat_pending){Fail("Invalid chat acknowledgement.");return;}
        chat_pending.reset();
        if(value->ack.status!=tdm::social::ChatStatus::Accepted)Notice("Message refused by the server.");return;
    }
    case wire::Kind::ChatMessage: {
        const auto value=sw::DecodeChatMessage(frame.Payload());
        if(!assignment||!value||value->id.run!=assignment->owner.run){Fail("Invalid chat delivery.");return;}
        {std::lock_guard lock(hud_mutex);
            if(std::none_of(hud_chat.begin(),hud_chat.end(),[&](const auto& old){return old.id==value->id;})){
                hud_chat.push_back(*value);if(hud_chat.size()>32)hud_chat.pop_front();
            }
        }
        const auto receipt=sw::EncodeReceipt(value->id);
        if(!receipt||!Send(wire::Kind::ChatReceipt,*receipt))Fail("Chat receipt failed.");return;
    }
    case wire::Kind::AdminReply: {
        const auto value=sw::DecodeAdminReply(frame.Payload());
        if(!value||!admin_pending||value->request_id!=*admin_pending){Fail("Invalid Admin reply.");return;}
        admin_pending.reset();
        Notice(value->ack.status==tdm::social::AdminStatus::Applied?"Admin command applied.":
               value->ack.status==tdm::social::AdminStatus::Denied?"Administrator permission denied.":"Admin command refused; refresh match state and retry.");return;
    }
    case wire::Kind::Pong: {
        const auto value = wire::DecodeNonce(frame.Payload());
        if (!assignment || !ping_pending || !value || *value != nonce) { Fail("invalid_pong"); return; }
        ping_pending = false; return;
    }
    case wire::Kind::ArsenalReply:
    case wire::Kind::InventoryReply: {
        const auto value=aw::DecodeReply(frame.Payload());
        if(!assignment||!value){Fail("Invalid arsenal response.");return;}
        if(frame.kind==wire::Kind::ArsenalReply){
            if(!pending_action||value->sequence!=*pending_action){Fail("Unexpected arsenal response.");return;}
            pending_action.reset();
            if(value->status!=tdm::arsenal::Status::Committed&&value->status!=tdm::arsenal::Status::Cooldown)
                Notice("Action refused (status "+std::to_string(int(value->status))+").");
        }else {
            if(!inventory_pending||value->sequence){Fail("Unexpected inventory response.");return;}
            inventory_pending=false;
        }
        if(value->inventory&&value->inventory->life==assignment->life){
            inventory=value->inventory;
            action_sequence=std::max(action_sequence,inventory->last_sequence);
            std::lock_guard lock(hud_mutex);hud_inventory=inventory;
        }
        return;
    }
    case wire::Kind::ShotReply: {
        const auto reply=wire::DecodeReply(frame.Payload());
        if(!assignment || !reply || !pending_shot || reply->sequence!=*pending_shot){Fail("Invalid shot reply.");return;}
        pending_shot.reset();++replies;return;
    }
    case wire::Kind::Refused:
        LOGE("tdm_client: admission_refused code=%u", unsigned(frame.payload[0]));
        Fail("admission_refused"); return;
    default:
        Fail("unexpected_server_frame"); return;
    }
}
void Render() {
    unsigned count = 0, present = 0;
    for (size_t slot = 0; slot < bodies.size(); ++slot) {
        const auto* entry = coherent_snapshot && coherent_snapshot->entries[slot] ? &*coherent_snapshot->entries[slot] : nullptr;
        const auto* position=coherent_root && coherent_root->entries[slot]?&*coherent_root->entries[slot]:nullptr;
        if (entry) ++present;
        if(entry && assignment && entry->owner==assignment->owner) {Retire(slot);continue;}
        if (!entry || !position) { Retire(slot); continue; }
        if ((owners[slot] && *owners[slot] != entry->owner) ||
            (lives[slot] && *lives[slot] != entry->life)) Retire(slot);
        if (!bodies[slot]) bodies[slot] = Body::MakeNativeBody();
        if (!bodies[slot]) continue;
        Body::NativePose pose;
        std::copy(position->position.begin(),position->position.end(),pose.position);
        pose.yaw=position->yaw;
        pose.procedural = true;
        pose.motion.dead = entry->health <= 0;
        pose.motion.generation = 1; // Retire resets the pose context on every wire life change.
        pose.motion.pitch=position->pitch;
        pose.motion.crouch=(position->flags&motion::kCrouch)!=0;
        if (!bodies[slot]->TickNativeBody(pose)) continue;
        owners[slot] = entry->owner; lives[slot] = entry->life;
        Body::NativeSnapshot native;
        if (bodies[slot]->SnapshotNativeBody(&native)) ++count;
    }
    rendered = count; visible = present;
}
void MoveLocalCamera() {
    if(!Enabled() || !assignment || !coherent_root || !coherent_snapshot ||
       !root || !snapshot || root->map_epoch!=snapshot->map_epoch ||
       root->map_epoch!=coherent_root->map_epoch || coherent_root->map_epoch!=coherent_snapshot->map_epoch)return;
    const auto& own=coherent_root->entries[assignment->owner.slot];
    if(!own || own->owner!=assignment->owner || own->life!=assignment->life)return;
    using namespace kernel;
    const uint32_t world=R32(layout::kWorld);if(!world)return;
    const uint32_t player=world+layout::kWorldPlayer;

    static std::optional<tdm::combat::LifeRef> s_teleported_life;
    const float current_pos[3] = {G<float>(player + 0xA0), G<float>(player + 0xA4), G<float>(player + 0xA8)};
    const float dx = current_pos[0] - own->position[0];
    const float dz = current_pos[2] - own->position[2];
    const float dist2 = dx * dx + dz * dz;

    const bool needs_teleport = (!s_teleported_life || *s_teleported_life != own->life || dist2 > 64.0f);
    if (!needs_teleport) return;

    s_teleported_life = own->life;
    game::coop::jump::Reset();
    if(!camera_scratch)camera_scratch=mem::AllocSystem(16,16);
    if(!camera_scratch)return;
    const float feet[4]={own->position[0],own->position[1],own->position[2],1};
    std::memcpy(HostPtr(camera_scratch),feet,sizeof(feet));
    auto& ctx=CurrentContext();const auto saved=ctx;
    ctx.ecx=player;ctx.eax=camera_scratch;CallGuest(ctx,0x001CE660,{});ctx=saved;
    std::memcpy(HostPtr(world+0x1C0),feet,sizeof(feet));
    G<float>(player+0x2E4)=0;
    constexpr float degrees=180.0f/motion::kPi;
    G<float>(player+0x508)=-own->yaw*degrees;
    G<float>(player+0x50C)=-own->pitch*degrees;
}
void SendInput(uint64_t now) {
    if(!GameplayInputEnabled() || !assignment || !input_life || *input_life!=assignment->life || now<next_input)return;
    if(input_sequence==std::numeric_limits<uint64_t>::max()){Fail("Movement sequence exhausted.");return;}
    motion::Input intent;intent.expected_life=assignment->life;intent.sequence=++input_sequence;
    {
        std::lock_guard lock(input_mutex);
        intent.axes={float(pad_x)/32768.0f,float(pad_y)/32768.0f};intent.flags=pad_flags;
        const float norm=std::hypot(intent.axes[0],intent.axes[1]);
        if(norm>1)for(auto& axis:intent.axes)axis/=norm;
        constexpr float scale=.05f*motion::kPi/180.0f;
        local_yaw=std::remainder(local_yaw+look_x*scale,2*motion::kPi);
        local_pitch=std::clamp(local_pitch-look_y*scale,-motion::kPi/2,motion::kPi/2);
        look_x=look_y=0;
    }
    using namespace kernel;
    const uint32_t world = R32(layout::kWorld);
    const uint32_t player = world ? world + layout::kWorldPlayer : 0;
    if (player && mem::IsCommitted(player + 0xF8)) {
        const float fx = G<float>(player + 0xF0);
        const float fy = G<float>(player + 0xF4);
        const float fz = G<float>(player + 0xF8);
        const float norm = fx * fx + fz * fz;
        if (norm > 0.0001f) {
            local_yaw = std::atan2(fx, fz);
            local_pitch = std::asin(std::clamp(fy, -1.0f, 1.0f));
        }
    }
    intent.yaw=local_yaw;intent.pitch=local_pitch;view_yaw=local_yaw;view_pitch=local_pitch;
    const auto payload=motion::EncodeInput(intent);
    if(!payload || !Send(wire::Kind::Input,*payload)){Fail("Movement input send failed.");return;}
    next_input=now+50;
}

tdm::tls::ClientOptions Parse(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read TDM client config");
    std::string text(65537, '\0');
    input.read(text.data(), std::streamsize(text.size()));
    const size_t count = size_t(input.gcount());
    if (count > 65536) throw std::runtime_error("client config exceeds 65536 bytes");
    if (input.bad()) throw std::runtime_error("client config read failed");
    text.resize(count);
    const auto table = toml::parse(text);
    auto only = [](const toml::table& source, std::initializer_list<std::string_view> allowed) {
        for (const auto& [key, node] : source) {
            (void)node;
            if (std::find(allowed.begin(), allowed.end(), key.str()) == allowed.end())
                throw std::runtime_error("unknown client config field");
        }
    };
    auto integer = [](const toml::node_view<const toml::node>& node) {
        if (!node.is_integer()) throw std::runtime_error("client config expected integer");
        return *node.value<int64_t>();
    };
    auto string = [](const toml::node_view<const toml::node>& node) {
        if (!node.is_string()) throw std::runtime_error("client config expected string");
        auto value = *node.value<std::string>();
        if (value.empty() || value.size() > 1024 || std::any_of(value.begin(), value.end(),
            [](unsigned char c) { return c < 32 || c == 127; }))
            throw std::runtime_error("invalid client config string");
        return value;
    };
    only(table, {"config_version", "server", "identity"});
    if (integer(table["config_version"]) != 1) throw std::runtime_error("unsupported client config version");
    const auto* server = table["server"].as_table();
    const auto* identity = table["identity"].as_table();
    if (!server || !identity) throw std::runtime_error("client config requires server/identity tables");
    only(*server, {"address", "port", "hostname", "pin"});
    only(*identity, {"certificate", "private_key", "ca"});
    tdm::tls::ClientOptions result;
    result.address = string((*server)["address"]);
    in_addr address{};
    if (inet_pton(AF_INET, result.address.c_str(), &address) != 1)
        throw std::runtime_error("server.address must be numeric IPv4");
    const auto port = integer((*server)["port"]);
    if (port < 1 || port > 65535) throw std::runtime_error("server.port outside 1..65535");
    result.port = uint16_t(port);
    result.expected_hostname = string((*server)["hostname"]);
    const auto pin = string((*server)["pin"]);
    if (pin.size() != 64) throw std::runtime_error("server.pin must contain 64 hex digits");
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < result.expected_server_pin.bytes.size(); ++i) {
        const int high = nibble(pin[2 * i]), low = nibble(pin[2 * i + 1]);
        if (high < 0 || low < 0) throw std::runtime_error("server.pin contains invalid hex");
        result.expected_server_pin.bytes[i] = uint8_t(high * 16 + low);
    }
    if (!result.expected_server_pin.Valid()) throw std::runtime_error("server.pin must be nonzero");
    const auto base = std::filesystem::absolute(std::filesystem::path(path)).parent_path();
    auto resource = [&](std::string_view key) {
        const auto value = std::filesystem::path(string((*identity)[key]));
        return (value.is_absolute() ? value : base / value).lexically_normal().string();
    };
    result.certificate = resource("certificate");
    result.private_key = resource("private_key"); result.ca = resource("ca");
    return result;
}
void Reconnect(const ConnectRequest& request) {
    // Engine-thread-only state transition. Join the old worker before dropping
    // its queues; retire all old native identities before assigning a new one.
    if (client) client->Stop();
    RetireAll(); client.reset();
    assignment.reset(); snapshot.reset();
    owners = {}; lives = {};
    ResetMotion();
    started = failed = state_pending = ping_pending = false;
    opened_at = request_at = ping_at = next_state = next_ping = nonce = 0;
    connected = admitted = 0;
    snapshots = assignments = replies = failures = ticks = 0;
    stage = 3;
    enabled.store(true, std::memory_order_release);
    ChangeStatus(ConnectionState::Connecting);
    try {
        auto options = Parse(request.config);
        options.address = request.address; options.port = request.port;
        client = std::make_unique<tdm::tls::Client>(std::move(options));
    } catch (const toml::parse_error&) { Fail("invalid_client_TOML"); }
      catch (const std::filesystem::filesystem_error&) { Fail("invalid_client_resource_path"); }
      catch (const std::runtime_error& error) { Fail(error.what()); }
      catch (...) { Fail("client_configuration_failed"); }
}
} // namespace

bool Configure(const std::string& path, std::string& error) {
    error.clear();
    if (Enabled()) { error = "TDM client already configured"; return false; }
    try {
        auto options = Parse(path);
        client = std::make_unique<tdm::tls::Client>(std::move(options));
    } catch (const toml::parse_error&) { error = "invalid client TOML syntax"; return false; }
      catch (const std::filesystem::filesystem_error&) { error = "invalid client resource path"; return false; }
      catch (const std::runtime_error& failure) { error = failure.what(); return false; }
    enabled.store(true, std::memory_order_release);
    ChangeStatus(ConnectionState::Connecting);
    LOGI("tdm_client: configured role=native_client input=movement autonomous_shots=none "
         "root_pose=authoritative protagonist=retained");
    return true;
}
bool RequestConnect(std::string config_path, std::string numeric_address, uint16_t port, std::string& error) {
    error.clear();
    in_addr address{};
    if (config_path.empty() || config_path.size() > 4096 ||
        std::any_of(config_path.begin(), config_path.end(), [](unsigned char c) { return c < 32 || c == 127; }) ||
        numeric_address.empty() || numeric_address.size() > 15 || numeric_address.find('\0') != std::string::npos ||
        inet_pton(AF_INET, numeric_address.c_str(), &address) != 1 || !port) {
        error = "invalid client config path or numeric IPv4 endpoint"; return false;
    }
    std::lock_guard lock(request_mutex);
    if (pending_connect) { error = "a client connection request is already queued"; return false; }
    pending_connect = ConnectRequest{std::move(config_path), std::move(numeric_address), port};
    return true;
}
ClientStatus Status() {
    std::lock_guard lock(request_mutex);
    ClientStatus result;
    if (pending_connect) {
        result.state = ConnectionState::Queued; result.connecting = true;
        return result;
    }
    result.state = connection_state.load(std::memory_order_acquire);
    result.connecting = result.state == ConnectionState::Connecting || result.state == ConnectionState::Connected;
    result.connected = connected.load() != 0; result.admitted = admitted.load() != 0;
    result.participants = visible.load(); result.rigs = rendered.load(); result.error = status_error;
    return result;
}
bool Enabled() { return enabled.load(std::memory_order_acquire); }
void DismissUI(){dismiss_ui=true;ui_capturing=false;}
bool UICapturing(){return ui_capturing.load(std::memory_order_acquire);}
bool GameplayInputEnabled(){return Enabled() && !UICapturing() && input_ready.load(std::memory_order_acquire);}
void CapturePad(int16_t x,int16_t y,uint32_t flags,bool fire,uint32_t actions){
    std::lock_guard lock(input_mutex);
    pad_x=x;pad_y=y;pad_flags=flags&motion::kFlags;fire_held=fire;
    pressed_actions|=(actions&7)&~held_actions;held_actions=actions&7;
}
void CaptureLook(float dx,float dy){
    if(!GameplayInputEnabled() || !std::isfinite(dx) || !std::isfinite(dy))return;
    std::lock_guard lock(input_mutex);
    // Bounded raw counts prevent overflow when input arrives faster than a
    // temporarily stalled engine. Deltas are consumed once by SendInput.
    look_x=std::clamp(look_x+std::clamp(dx,-100000.f,100000.f),-100000.f,100000.f);
    look_y=std::clamp(look_y+std::clamp(dy,-100000.f,100000.f),-100000.f,100000.f);
}
void ApplyView(uint32_t controller){
    if(!GameplayInputEnabled() || !view_ready.load(std::memory_order_acquire) || !controller)return;
    using namespace kernel;
    const uint32_t world=R32(layout::kWorld);
    if(!world || !mem::IsCommitted(controller+0x8C) || R32(controller+0x8C)!=world+layout::kWorldPlayer)return;
    constexpr float degrees=180.0f/motion::kPi;
    G<float>(controller+0x18)=-view_yaw.load()*degrees;
    G<float>(controller+0x1C)=-view_pitch.load()*degrees;
}
void ObserveWorld() {
    bool queued = false;
    { std::lock_guard lock(request_mutex); queued = pending_connect.has_value(); }
    if ((!Enabled() || failed) && !queued) return;
    using namespace kernel;
    const uint32_t world = R32(layout::kWorld), game = R32(layout::kGame);
    if (!world || !game || !mem::IsCommitted(world + layout::kWorldPlayer + layout::coop::kActorHealth)) {
        stage = 1; return;
    }
    if (G<uint8_t>(game + 0x2020C) != ExpectedNativeLevel() || !R32(world + layout::coop::kObjectiveCount)) { stage = 2; return; }
    coop::EnsureRemoteWeaponBanks();
    std::optional<ConnectRequest> request;
    {
        std::lock_guard lock(request_mutex);
        if (pending_connect) { request = std::move(pending_connect); pending_connect.reset(); }
    }
    if (request) Reconnect(*request);
    if (failed || !Enabled()) return;
    ++ticks;
    const auto now = Now();
    if (!started) {
        std::string error;
        if (!client->Start(error)) { Fail("transport_start_failed"); return; }
        started = true; opened_at = now; stage = 3;
        ChangeStatus(ConnectionState::Connecting);
    }
    for (unsigned budget = 0; budget < 64; ++budget) {
        const auto event = client->Poll();
        if (!event) break;
        switch (event->kind) {
        case tdm::tls::ClientEventKind::Connected:
            connected = 1;
            ChangeStatus(ConnectionState::Connected);
            if (!Send(wire::Kind::Hello, wire::EncodeHello())) { Fail("hello_send_failed"); return; }
            LOGI("tdm_client: connected authenticated=1 hello=sent");
            break;
        case tdm::tls::ClientEventKind::Frame:
            Apply(event->frame); if (failed) return;
            break;
        case tdm::tls::ClientEventKind::Error:
            LOGE("tdm_client: transport_error category=%s", event->error.c_str());
            Fail("transport_error"); return;
        case tdm::tls::ClientEventKind::Disconnected:
            Fail("server_disconnected"); return;
        }
    }
    if (!assignment) {
        if (now - opened_at > 6000) Fail("admission_timeout");
        return;
    }
    if ((state_pending && now - request_at > 3000) || (ping_pending && now - ping_at > 3000) ||
        (root_pending && now-root_at>3000)) {
        Fail("server_response_timeout"); return;
    }
    if (!state_pending && now >= next_state) {
        const std::array<uint8_t, 1> payload{0};
        if (!Send(wire::Kind::StateRequest, payload)) { Fail("state_request_send_failed"); return; }
        state_pending = true; request_at = now; next_state = now + 50;
    }
    if (!ping_pending && now >= next_ping) {
        if (nonce == std::numeric_limits<uint64_t>::max()) { Fail("ping_counter_exhausted"); return; }
        if (!Send(wire::Kind::Ping, wire::EncodeNonce(++nonce))) { Fail("ping_send_failed"); return; }
        ping_pending = true; ping_at = now; next_ping = now + 1000;
    }
    if(!root_pending && now>=next_root){
        const std::array<uint8_t,1> payload{0};
        if(!Send(wire::Kind::RootRequest,payload)){Fail("Root state request failed.");return;}
        root_pending=true;root_at=now;next_root=now+50;
    }
    if((match_pending&&now-match_at>3000)||(chat_pending&&now-chat_at>3000)||
       (admin_pending&&now-admin_at>3000)||(team_pending&&now-team_at>3000)){Fail("Social response timed out.");return;}
    if(!match_pending&&now>=next_match){
        const std::array<uint8_t,1> payload{0};
        if(!Send(wire::Kind::MatchRequest,payload)){Fail("Match request failed.");return;}
        match_pending=true;match_at=now;next_match=now+250;
    }
    std::optional<UICommand> command;
    {std::lock_guard lock(hud_mutex);
        if(!ui_commands.empty()){
            const auto kind=ui_commands.front().kind;
            if((kind==UICommand::Kind::Chat&&!chat_pending)||(kind==UICommand::Kind::Team&&!team_pending)||
               ((kind==UICommand::Kind::Stage||kind==UICommand::Kind::Reset)&&!admin_pending)){
                command=std::move(ui_commands.front());ui_commands.pop_front();
            }
        }
        hud_combat=snapshot;
    }
    if(command){
        if(social_sequence==std::numeric_limits<uint64_t>::max()){Fail("Social sequence exhausted.");return;}
        const auto id=++social_sequence;
        if(command->kind==UICommand::Kind::Chat){
            const auto payload=sw::EncodeChatRequest({command->epoch,id,command->channel,command->text});
            if(!payload||!Send(wire::Kind::ChatSubmit,*payload)){Fail("Chat request failed.");return;}
            chat_pending=id;chat_at=now;
        }else if(command->kind==UICommand::Kind::Team){
            const auto payload=sw::EncodeTeamRequest({command->epoch,id,command->team});
            if(!payload||!Send(wire::Kind::TeamRequest,*payload)){Fail("Team request failed.");return;}
            team_pending=id;team_at=now;
        }else {
            tdm::social::AdminRequest request{command->epoch,id,command->kind==UICommand::Kind::Reset?
                tdm::social::AdminKind::Reset:tdm::social::AdminKind::StageRules,command->rules,command->epoch,command->revision};
            const auto payload=sw::EncodeAdminRequest(request);
            if(!payload||!Send(wire::Kind::AdminRequest,*payload)){Fail("Admin request failed.");return;}
            admin_pending=id;admin_at=now;
        }
    }
    SendInput(now);if(failed)return;
    if((pending_action&&now-action_at>3000)||(inventory_pending&&now-inventory_at>3000)){Fail("Arsenal response timed out.");return;}
    if(!inventory_pending&&now>=next_inventory){
        const std::array<uint8_t,1> payload{0};
        if(!Send(wire::Kind::InventoryRequest,payload)){Fail("Inventory request failed.");return;}
        inventory_pending=true;inventory_at=now;next_inventory=now+250;
    }
    bool firing=false;uint32_t buttons=0;std::optional<uint32_t> selection;
    {std::lock_guard lock(input_mutex);firing=fire_held;
        if(!pending_action){buttons=pressed_actions;pressed_actions=0;}}
    {std::lock_guard lock(hud_mutex);if(!pending_action){selection=chosen_weapon;chosen_weapon.reset();}}
    std::optional<aw::Action> action;
    if(selection)action=aw::Action::Select;
    else if(GameplayInputEnabled()&&inventory&&inventory->life==assignment->life){
        if(buttons&4)action=aw::Action::Throw;
        else if(buttons&2)action=aw::Action::Melee;
        else if(buttons&1)action=aw::Action::Reload;
        else if(firing&&inventory->weapon&&now>=next_action){
            if(inventory->magazine>0)action=aw::Action::Fire;
            else if(inventory->reserve>0&&!inventory->reload_remaining_ms)action=aw::Action::Reload;
        }
    }
    if(action&&!pending_action){
        if(action_sequence==std::numeric_limits<uint64_t>::max()){Fail("Arsenal sequence exhausted.");return;}
        const auto payload=aw::EncodeRequest({assignment->life,++action_sequence,*action,selection.value_or(0)});
        if(!payload||!Send(wire::Kind::ArsenalRequest,*payload)){Fail("Arsenal request failed.");return;}
        pending_action=action_sequence;action_at=now;next_action=now+100;
    }
    const uint32_t player = world ? world + layout::kWorldPlayer : 0;
    if (player && assignment && inventory && inventory->weapon && inventory->life == assignment->life) {
        if (!local_equipped_life || *local_equipped_life != assignment->life || local_equipped_weapon != inventory->weapon) {
            if (coop::WeaponWireId(R32(player + 0x29C)) != inventory->weapon) {
                coop::BeginNativeLoadout(player, inventory->weapon);
            }
            if (coop::NativeLoadoutReady(player, inventory->weapon)) {
                local_equipped_weapon = inventory->weapon;
                local_equipped_life = assignment->life;
                LOGI("tdm_client: equipped native weapon id=%u generation=%llu", inventory->weapon, static_cast<unsigned long long>(assignment->life.generation));
            }
        }
        const uint32_t cur_weapon = R32(player + 0x29C);
        if (cur_weapon && coop::WeaponWireId(cur_weapon) == inventory->weapon) {
            const uint32_t def = R32(cur_weapon + 0xEC);
            const uint32_t mag = R32(cur_weapon + 0xF4);
            const uint32_t reserve = R32(cur_weapon + 0xFC);
            if (def && mag && reserve) {
                const uint32_t ammo_slot = R32(def + 0x64);
                if (ammo_slot < 64) {
                    G<uint16_t>(mag + 0x18) = uint16_t(inventory->magazine);
                    G<uint16_t>(reserve + ammo_slot * 2) = uint16_t(inventory->reserve);
                }
            }
        }
    }
    MoveLocalCamera();
    Render();
}
void BeforeLevelTeardown(uint32_t manager) {
    if (!Enabled()) return;
    for (auto& body : bodies) if (body) body->OnLevelTeardown(manager);
    owners = {}; lives = {};
    snapshot.reset();
    // A local map reload does not revoke the authenticated server life. Keep
    // its input counter, or the authority would reject new input as replay.
    // PairMotion resets that counter when the server actually assigns a life.
    ResetMotion(true,true);
    rendered = visible = 0;
    local_equipped_weapon = 0;
    local_equipped_life.reset();
    // Keep authenticated transport/life state; fresh map bodies are rebuilt
    // only after map-ready. Authority snapshots remain the source of truth.
}
bool OwnsActor(uint32_t actor) {
    if (!Enabled() || !actor) return false;
    for (const auto& body : bodies) if (body && body->Actor() == actor) return true;
    return false;
}
void DrawHUD(){
    static int panel=0;
    if(dismiss_ui.exchange(false))panel=0;
    if(!Enabled()||(app::MenuOpen()&&!UICapturing()))return;
    static std::array<char,257> text{};
    static bool team_chat=false,focus=false;
    static std::optional<tdm::combat::LifeRef> offered_life;
    static int duration=600,kill_limit=50;
    std::optional<sw::MatchState> match;
    std::optional<wire::SnapshotState> combat;
    std::optional<tdm::ParticipantRef> owner;
    std::deque<tdm::social::Message> chat;
    std::optional<aw::Inventory> displayed_inventory;
    std::string notice;
    {std::lock_guard lock(hud_mutex);displayed_inventory=hud_inventory;match=hud_match;combat=hud_combat;owner=hud_owner;chat=hud_chat;notice=hud_notice;}
    if(!owner||!match){panel=0;ui_capturing=false;return;}
    const auto& own=match->entries[owner->slot];
    if(!own||own->owner!=*owner){ui_capturing=false;return;}
    auto queue=[&](UICommand command){
        std::lock_guard lock(hud_mutex);
        if(ui_commands.size()>=16){hud_notice="Command queue is busy.";return false;}
        ui_commands.push_back(std::move(command));return true;
    };
    if(displayed_inventory&&displayed_inventory->weapon==0&&displayed_inventory->selection_remaining_ms&&offered_life!=displayed_inventory->life){
        offered_life=displayed_inventory->life;panel=4;focus=true;input::ReleaseCursor();
    }
    auto open=[&](int value){panel=panel==value?0:value;focus=true;if(panel)input::ReleaseCursor();};
    if(ImGui::IsKeyPressed(ImGuiKey_Escape,false)&&panel)panel=0;
    if(!app::Capturing()&&(!app::MenuOpen()||UICapturing())){
        if(ImGui::IsKeyPressed(ImGuiKey_F8,false))open(2);
        if(panel!=3){
            if(ImGui::IsKeyPressed(ImGuiKey_M,false))open(1);
            if(ImGui::IsKeyPressed(ImGuiKey_B,false))open(4);
            if(ImGui::IsKeyPressed(ImGuiKey_Y,false)){team_chat=false;open(3);}
            if(ImGui::IsKeyPressed(ImGuiKey_U,false)){team_chat=true;open(3);}
        }
    }
    ui_capturing=panel!=0;
    const auto size=ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({12,12},ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(.65f);
    if(ImGui::Begin("##tdm_status",nullptr,ImGuiWindowFlags_NoDecoration|ImGuiWindowFlags_AlwaysAutoResize|ImGuiWindowFlags_NoInputs|ImGuiWindowFlags_NoSavedSettings)){
        const char* phases[]={"Waiting for an opponent","Match starts in","Playing","Match finished"};
        ImGui::Text("Black Ops %u  :  %u Seventh Wave",match->score[0],match->score[1]);
        ImGui::TextUnformatted(phases[int(match->phase)]);
        if(match->phase==tdm::match::Phase::Countdown)ImGui::Text("%u s",(match->countdown_remaining_ms+999)/1000);
        if(match->phase==tdm::match::Phase::Playing)ImGui::Text("%llu:%02llu",static_cast<unsigned long long>(match->remaining_ms/60000),static_cast<unsigned long long>((match->remaining_ms/1000)%60));
        ImGui::Text("Team: %s",own->team==tdm::combat::Team::BlackOps?"Black Ops":"Seventh Wave");
        if(combat&&combat->entries[owner->slot]){const auto& state=*combat->entries[owner->slot];ImGui::Text("HP %.0f   Ammo %u",state.health,state.ammo);}
        if(!own->alive)ImGui::Text("Respawn in %u s",(own->respawn_remaining_ms+999)/1000);
        else if(own->protection_remaining_ms)ImGui::TextUnformatted("Spawn protection: cannot deal or receive damage");
        if(displayed_inventory){
            const auto* weapon=tdm::arsenal::FindIdentity(displayed_inventory->weapon);
            ImGui::Text("%s   %u / %u   Grenades %u",weapon?weapon->name:"Choose loadout with B",displayed_inventory->magazine,displayed_inventory->reserve,displayed_inventory->grenades);
            if(displayed_inventory->reload_remaining_ms)ImGui::TextUnformatted("Reloading...");
        }
        if(own->pending_team)ImGui::Text("Next respawn: %s",*own->pending_team==tdm::combat::Team::BlackOps?"Black Ops":"Seventh Wave");
        if(match->phase==tdm::match::Phase::Finished){
            const char* winners[]={"No result","Black Ops wins","Seventh Wave wins","Draw"};ImGui::TextUnformatted(winners[int(match->winner)]);
        }
        ImGui::TextUnformatted("B Loadout   M Team   TAB Scores   Y Global   U Team");
        if(own->admin)ImGui::TextUnformatted("F8 Administrator");
        if(!notice.empty())ImGui::TextWrapped("%s",notice.c_str());
    }ImGui::End();
    if(panel==0&&own->alive){
        auto* draw=ImGui::GetForegroundDrawList();const ImVec2 center{size.x*.5f,size.y*.5f};
        draw->AddLine({center.x-5,center.y},{center.x+5,center.y},IM_COL32(255,255,255,220));
        draw->AddLine({center.x,center.y-5},{center.x,center.y+5},IM_COL32(255,255,255,220));
        if (coherent_snapshot && coherent_root) {
            for (size_t s = 0; s < 8; ++s) {
                if (s == owner->slot) continue;
                const auto* ent = coherent_snapshot->entries[s] ? &*coherent_snapshot->entries[s] : nullptr;
                const auto* pos = coherent_root->entries[s] ? &*coherent_root->entries[s] : nullptr;
                if (!ent || !pos || ent->health <= 0) continue;
                const Vec3 head(pos->position[0], pos->position[1] + 1.85f, pos->position[2]);
                float sx = 0.0f, sy = 0.0f, dist = 0.0f;
                if (MultiplayerManager::Get().WorldToScreen(head, sx, sy, dist) && dist > 0.1f && dist < 120.0f) {
                    if (ent->team == own->team) {
                        const ImU32 col = IM_COL32(80, 230, 100, 220);
                        draw->AddCircleFilled({sx, sy - 6.0f}, 3.5f, col);
                        char label[32];
                        std::snprintf(label, sizeof(label), "P%zu (Ally)", s + 1);
                        const ImVec2 text_size = ImGui::CalcTextSize(label);
                        draw->AddText({sx - text_size.x * 0.5f, sy - 22.0f}, col, label);
                    } else {
                        const float cross_dx = sx - center.x;
                        const float cross_dy = sy - center.y;
                        if (cross_dx * cross_dx + cross_dy * cross_dy < (90.0f * 90.0f)) {
                            const ImU32 col = IM_COL32(235, 70, 70, 220);
                            const char* faction = (ent->team == tdm::combat::Team::BlackOps) ? "Black Ops" : "Seventh Wave";
                            char label[48];
                            std::snprintf(label, sizeof(label), "Enemy: %s", faction);
                            const ImVec2 text_size = ImGui::CalcTextSize(label);
                            draw->AddText({center.x - text_size.x * 0.5f, center.y + 30.0f}, col, label);
                        }
                    }
                }
            }
        }
    }
    if(ImGui::IsKeyDown(ImGuiKey_Tab)&&panel!=3){
        ImGui::SetNextWindowPos({size.x*.5f,size.y*.5f},ImGuiCond_Always,{.5f,.5f});
        if(ImGui::Begin("Scoreboard",nullptr,ImGuiWindowFlags_AlwaysAutoResize|ImGuiWindowFlags_NoSavedSettings|ImGuiWindowFlags_NoInputs)){
            for(int team=0;team<2;++team){ImGui::SeparatorText(team==0?"Black Ops":"Seventh Wave");
                for(const auto& player:match->entries)if(player&&int(player->team)==team)
                    ImGui::Text("%sPlayer %u   K %u   D %u%s",player->owner==*owner?"> ":"",player->owner.slot+1,player->kills,player->deaths,player->alive?"":"  DEAD");}
        }ImGui::End();
    }
    if(!chat.empty()||panel==3){
    ImGui::SetNextWindowPos({12,size.y-12},ImGuiCond_Always,{0,1});
    ImGui::SetNextWindowSize({std::min(620.0f,size.x-24),0});
    ImGui::SetNextWindowBgAlpha(panel==3?.85f:.3f);
    if(ImGui::Begin("##tdm_chat",nullptr,ImGuiWindowFlags_NoDecoration|ImGuiWindowFlags_AlwaysAutoResize|ImGuiWindowFlags_NoSavedSettings|(panel==3?0:ImGuiWindowFlags_NoInputs))){
        const size_t begin=chat.size()>6?chat.size()-6:0;
        for(size_t i=begin;i<chat.size();++i){const auto& message=chat[i];ImGui::TextWrapped("%s%s: %s",message.channel==tdm::social::Channel::Team?"[Team] ":"",message.sender_name.c_str(),message.text.c_str());}
        if(panel==3){
            ImGui::TextUnformatted(team_chat?"Team message":"Global message");
            if(focus){ImGui::SetKeyboardFocusHere();focus=false;}
            if(ImGui::InputText("##message",text.data(),text.size(),ImGuiInputTextFlags_EnterReturnsTrue)){
                if(tdm::social::ValidText(text.data())){
                    UICommand command{UICommand::Kind::Chat};command.epoch=match->epoch;
                    command.channel=team_chat?tdm::social::Channel::Team:tdm::social::Channel::Global;command.text=text.data();
                    if(queue(std::move(command))){text.fill(0);panel=0;}
                }
            }
        }
    }ImGui::End();
    }
    if(panel==4){
        ImGui::SetNextWindowPos({size.x*.5f,size.y*.5f},ImGuiCond_Always,{.5f,.5f});
        bool showing=true;
        if(ImGui::Begin("Choose spawn loadout",&showing,ImGuiWindowFlags_AlwaysAutoResize|ImGuiWindowFlags_NoSavedSettings)){
            if(displayed_inventory&&displayed_inventory->weapon)ImGui::TextUnformatted("Loadout already chosen for this life.");
            else if(!displayed_inventory||!displayed_inventory->selection_remaining_ms)ImGui::TextUnformatted("Spawn selection window has closed.");
            else {
                ImGui::TextUnformatted("Free selection, once per life. Provisional weapon tuning.");
                for(const auto& identity:tdm::arsenal::kIdentities)if(identity.id!=7&&identity.id!=8){
                    if(ImGui::Button(identity.name,{220,0})){
                        std::lock_guard lock(hud_mutex);chosen_weapon=identity.id;panel=0;
                    }
                }
                ImGui::TextUnformatted("M240 is pending asset confirmation; M249 is a separate weapon.");
            }
            if(ImGui::Button("Close"))panel=0;
        }ImGui::End();if(!showing)panel=0;
    }
    if(panel==1||panel==2){
        ImGui::SetNextWindowPos({size.x*.5f,size.y*.5f},ImGuiCond_Always,{.5f,.5f});
        bool showing=true;
        if(ImGui::Begin(panel==1?"Choose team":"Server administration",&showing,ImGuiWindowFlags_AlwaysAutoResize|ImGuiWindowFlags_NoSavedSettings)){
            if(panel==1){
                ImGui::TextUnformatted("The server applies a valid change on your next respawn.");
                for(int team=0;team<2;++team)if(ImGui::Button(team==0?"Black Ops":"Seventh Wave")){
                    UICommand command{UICommand::Kind::Team};command.epoch=match->epoch;command.team=tdm::combat::Team(team);
                    if(queue(std::move(command)))panel=0;
                }
            }else if(!own->admin)ImGui::TextUnformatted("Your authenticated identity has no administrator permission.");
            else {
                ImGui::Text("Active: %llu seconds / %u kills",static_cast<unsigned long long>(match->active.duration_ms/1000),match->active.kill_limit);
                ImGui::Text("Pending: %llu seconds / %u kills",static_cast<unsigned long long>(match->pending.duration_ms/1000),match->pending.kill_limit);
                ImGui::InputInt("Duration (seconds)",&duration);ImGui::InputInt("Team kill limit",&kill_limit);
                if(ImGui::Button("Stage rules for next match")){
                    if(duration>=60&&duration<=7200&&kill_limit>=1&&kill_limit<=1000){
                        UICommand command{UICommand::Kind::Stage};command.epoch=match->epoch;command.revision=match->revision;
                        command.rules={uint32_t(duration),uint32_t(kill_limit)};queue(std::move(command));
                    }else Notice("Use 60-7200 seconds and 1-1000 kills.");
                }
                if(ImGui::Button("Reset match now")){
                    UICommand command{UICommand::Kind::Reset};command.epoch=match->epoch;command.revision=match->revision;queue(std::move(command));
                }
            }
            if(ImGui::Button("Close"))panel=0;
        }ImGui::End();if(!showing)panel=0;
    }
    ui_capturing=panel!=0;
}
void Pump() {
    if (!Enabled()) return;
    const auto now = Now();
    if (now < next_report) return;
    next_report = now + 2000; Summary();
}
void Summary() {
    if (Enabled()) LOGI("tdm_client: connected=%u admitted=%u snapshots=%llu participants=%u rigs=%u "
        "shot_replies=%llu assignments=%llu native_ticks=%llu failures=%llu stage=%u "
        "input=movement autonomous_shots=none root_pose=authoritative protagonist=retained",
        connected.load(), admitted.load(), static_cast<unsigned long long>(snapshots.load()), visible.load(),
        rendered.load(), static_cast<unsigned long long>(replies.load()),
        static_cast<unsigned long long>(assignments.load()), static_cast<unsigned long long>(ticks.load()),
        static_cast<unsigned long long>(failures.load()), stage.load());
}
void Stop() {
    if (client) client->Stop();
    ResetMotion();
    connected = admitted = 0;
    {
        std::lock_guard lock(request_mutex);
        pending_connect.reset(); status_error.clear();
        connection_state = ConnectionState::Idle;
    }
}
} // namespace game::tdm::client_runtime
#else
namespace game::tdm::client_runtime {
bool Configure(const std::string&, std::string& error) { error = "build requires BLACK_TDM_TLS=ON"; return false; }
bool RequestConnect(std::string, std::string, uint16_t, std::string& error) { error = "build requires BLACK_TDM_TLS=ON"; return false; }
ClientStatus Status() { return {}; }
bool Enabled() { return false; }
void DrawHUD(){} void DismissUI(){} bool UICapturing(){return false;}
bool GameplayInputEnabled(){return false;}
void CapturePad(int16_t,int16_t,uint32_t,bool,uint32_t){} void CaptureLook(float,float){} void ApplyView(uint32_t){}
void ObserveWorld() {} void BeforeLevelTeardown(uint32_t) {} bool OwnsActor(uint32_t) { return false; }
void Pump() {} void Summary() {} void Stop() {}
} // namespace game::tdm::client_runtime
#endif
