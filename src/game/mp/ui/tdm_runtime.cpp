#include "tdm_runtime.h"
#include "core/log.h"
#include "imgui.h"
#if defined(BLACK_TDM_TLS)
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <filesystem>
#include <limits>
#include <mutex>
#include <openssl/rand.h>
#include <vector>
#include "mp_puppet.h"
#include "mp_mode_manager.h"
#include "layout.h"
#include "tdm_hitscan.h"
#include "net/tdm/server_config.h"
#include "net/tdm/server_session.h"
#include "net/tdm/tls_transport.h"
#include "net/tdm/discovery.h"
#include "net/tdm/movement.h"
#include "net/tdm/motion_wire.h"
#include "net/tdm/social_log.h"
#include "net/tdm/social_wire.h"
#include "net/tdm/arsenal_wire.h"
#include "net/tdm/vertical_motion.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"
namespace game::tdm::runtime {
namespace {
namespace tdm=net::tdm;
namespace combat=tdm::combat;
using Vec=std::array<float,3>;
std::atomic<bool> enabled{false};
std::atomic<unsigned> peers{0},rigs{0},failures{0},shots{0},hits{0},moves{0};
std::unique_ptr<tdm::ServerSession> session;
std::unique_ptr<tdm::tls::Server> transport;
std::unique_ptr<tdm::discovery::Responder> discovery;
tdm::discovery::Metadata metadata;
std::unique_ptr<tdm::movement::MovementAuthority> movement;
tdm::AdminPolicy admin_policy;
std::unique_ptr<tdm::social::Social> social;
std::unique_ptr<tdm::social::LogWriter> social_log;
std::optional<tdm::social::LogRecord> pending_log;
uint64_t rules_revision=1,known_match_epoch=1;

struct ServerDashboardState {
    std::string server_name;
    uint16_t port = 0;
    tdm::match::View match{};
    tdm::gameplay::SnapshotState snapshot{};
    unsigned peer_count = 0;
    unsigned rig_count = 0;
    uint64_t shots_count = 0;
    uint64_t hits_count = 0;
    bool has_state = false;
};
std::mutex dashboard_mutex;
ServerDashboardState dashboard_state;
struct TeamHistory {
    std::optional<tdm::ParticipantRef> owner;
    uint64_t last=0,window=0;unsigned count=0;
    std::deque<std::pair<tdm::social_wire::TeamRequest,tdm::social_wire::TeamReply>> saved;
};
std::array<TeamHistory,8> team_history;
std::array<uint64_t,8> next_delivery{};


std::array<std::optional<tdm::motion::RootEntry>,8> roots;
std::array<bool,8> input_seen{};
std::array<tdm::movement::VerticalState,8> vertical_states{};
std::optional<tdm::movement::VerticalState> pending_vertical;
uint64_t server_tick=0;
bool diagnostic_targeting=false;
// Explicit integration values; final movement and equipment balance is pending.
constexpr tdm::movement::MoveProfile move_profile{6.5f,3.0f,3.5f,.35f,-tdm::motion::kPi/2,tdm::motion::kPi/2,.55f};
std::array<std::unique_ptr<coop::Body>,8> bodies;
std::array<std::optional<tdm::ParticipantRef>,8> body_owners;
std::array<std::optional<combat::LifeRef>,8> equipped_lives,body_lives;
std::array<uint64_t,10> tokens{};
bool started=false,failed=false;
uint32_t scratch=0;
uint64_t next_report=0;
uint64_t Now() {return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
std::optional<hitscan::Obstruction> Trace(const Vec& origin,const Vec& direction,float distance) {
    using namespace kernel;
    const uint32_t world=R32(layout::kWorld);if(!world)return {};
    if(!scratch)scratch=mem::AllocSystem(0x100,16);if(!scratch)return {};
    const float from[4]={origin[0],origin[1],origin[2],1};
    const float to[4]={origin[0]+direction[0]*distance,origin[1]+direction[1]*distance,origin[2]+direction[2]*distance,1};
    std::memcpy(HostPtr(scratch),from,sizeof from);std::memcpy(HostPtr(scratch+16),to,sizeof to);
    std::memset(HostPtr(scratch+32),0,64);G<float>(scratch+64)=std::numeric_limits<float>::quiet_NaN();
    auto& context=CurrentContext();const auto saved=context;context.eax=scratch;context.ecx=scratch+16;
    const bool hit=(CallGuest(context,0x001DAFF0,{world,3,0,1,scratch+32})&255)!=0;context=saved;
    if(!hit)return hitscan::Obstruction{};
    const float fraction=G<float>(scratch+64);
    if(!std::isfinite(fraction)||fraction<0||fraction>1)return {};
    return hitscan::Obstruction{true,fraction*distance};
}
Vec InitialFeet(size_t slot, tdm::combat::Team team) {
    // Production faction bases in Veblensk:
    // Black Ops Base at street entrance (X ~ -38 to -42), Seventh Wave Base at bank plaza (X ~ -88 to -94).
    static constexpr float kProductionBlackOps[4][2] = {
        {-38.0f, 28.0f},
        {-38.0f, 32.0f},
        {-42.0f, 26.0f},
        {-42.0f, 30.0f}
    };
    static constexpr float kProductionSeventhWave[4][2] = {
        {-88.0f, 30.0f},
        {-88.0f, 34.0f},
        {-92.0f, 28.0f},
        {-94.0f, 28.0f}
    };
    // Automated test harness fixture: positions within 1.8m melee range for regression test.
    static constexpr float kTestBlackOps[4][2] = {
        {-4.228f, 52.602f},
        {-4.228f, 50.802f},
        {-4.228f, 49.002f},
        {-4.228f, 54.402f}
    };
    static constexpr float kTestSeventhWave[4][2] = {
        {-2.428f, 52.602f},
        {-2.428f, 50.802f},
        {-2.428f, 54.402f},
        {-0.628f, 52.602f}
    };
    const size_t index = (slot / 2) % 4;
    const float (*table)[2] = diagnostic_targeting ?
        ((team == tdm::combat::Team::BlackOps) ? kTestBlackOps : kTestSeventhWave) :
        ((team == tdm::combat::Team::BlackOps) ? kProductionBlackOps : kProductionSeventhWave);
    const float x = table[index][0];
    const float z = table[index][1];
    float y = -0.191f;
    // Ground detection: cast downward ray to align feet with native floor geometry.
    if (const auto hit = Trace({x, 2.0f, z}, {0, -1, 0}, 40.0f)) {
        if (hit->hit) {
            const float ground_y = 2.0f - hit->distance + 0.08f;
            if (std::isfinite(ground_y) && ground_y > -35.0f && ground_y < 3.0f) {
                y = ground_y;
            }
        }
    }
    return Vec{x, y, z};
}
void EnsureRoots(uint64_t now) {
    const auto snapshot=session->Snapshot();
    for(size_t slot=0;slot<8;++slot) {
        const auto& entry=snapshot.entries[slot];
        if(roots[slot]&&(!entry||roots[slot]->owner!=entry->owner||roots[slot]->life!=entry->life)) {
            movement->Remove(roots[slot]->owner);roots[slot].reset();input_seen[slot]=false;
        }
        if(!entry)continue;
        if(entry->health>0&&!session->Inventory(entry->owner)) {
            const uint8_t start_grenades = static_cast<uint8_t>(std::min<uint32_t>(game::mp::ActiveMode()->GetStartingGrenades(), 9u));
            session->GrantArsenal(entry->owner,now,30000,start_grenades);
        }
        if(!roots[slot]) {
            vertical_states[slot]={};
            const float yaw = (entry->team == tdm::combat::Team::BlackOps) ? (tdm::motion::kPi / 2.0f) : (-tdm::motion::kPi / 2.0f);
            roots[slot]=tdm::motion::RootEntry{entry->owner,entry->life,InitialFeet(slot,entry->team),yaw,0,0};
            if(entry->health>0&&!movement->Spawn(entry->owner,entry->life,roots[slot]->position,roots[slot]->yaw,0,now,move_profile)) {
                failed=true;++failures;LOGE("tdm_runtime: movement spawn failed");return;
            }
        }
        if(const auto accepted=movement->Inspect(entry->owner)) {
            roots[slot]->position=accepted->position;roots[slot]->yaw=accepted->yaw;
            roots[slot]->pitch=accepted->pitch;roots[slot]->flags=accepted->flags;
        }
    }
}
std::optional<Vec> Sweep(const tdm::movement::SweepRequest& request) {
    Vec point=request.from;
    auto vertical=vertical_states[request.owner.slot];
    const float distance=std::hypot(request.proposed_displacement[0],request.proposed_displacement[2]);
    if(distance>0) {
        const Vec direction{request.proposed_displacement[0]/distance,0,request.proposed_displacement[2]/distance};
        bool blocked=false;
        const float body_height=(request.flags&tdm::movement::Crouch)?1.1f:1.7f;
        // Conservative segment samples; a continuous capsule sweep remains pending.
        for(float side:{-request.radius,0.0f,request.radius})for(float height:{request.max_step+.08f,.9f,body_height}) {
            Vec origin=request.from;origin[0]+=direction[2]*side;origin[2]-=direction[0]*side;origin[1]+=height;
            const auto solid=Trace(origin,direction,distance+request.radius);if(!solid)return {};
            if(solid->hit)blocked=true;
        }
        if(!blocked)for(size_t i=0;i<3;++i)point[i]+=request.proposed_displacement[i];
    }
    const float lift=request.max_step+.1f;
    Vec above=point;above[1]+=lift;
    const auto support=Trace(above,{0,-1,0},2*lift);if(!support)return {};
    const float support_y=support->hit?above[1]-support->distance+.08f:0;
    const bool supported=support->hit&&support_y<=request.from[1]+request.max_step&&support_y>=request.from[1]-.15f;
    const auto step=tdm::movement::IntegrateVertical(vertical,{9.81f,5.2f,10.0f},request.dt_seconds,
        (request.flags&tdm::movement::Jump)!=0,supported);
    if(!step)return {};
    vertical=step->state;
    if(supported&&!step->took_off)point[1]=support_y;
    else {
        point[1]+=step->displacement;
        if(step->displacement<=0){
            Vec top=point;top[1]=request.from[1]+lift;
            const auto floor=Trace(top,{0,-1,0},top[1]-point[1]+.12f);if(!floor)return {};
            if(floor->hit){
                const float feet=top[1]-floor->distance+.08f;
                if(feet>=point[1]&&feet<=request.from[1]+request.max_step){point[1]=feet;vertical.velocity=0;}
            }
        }
    }
    // Target clearance also handles stepping up and jumping into a ceiling.
    const float height=(request.flags&tdm::movement::Crouch)?1.1f:1.7f;
    for(const Vec offset:std::array<Vec,5>{{{0,0,0},{request.radius,0,0},{-request.radius,0,0},
                                         {0,0,request.radius},{0,0,-request.radius}}}) {
        Vec origin=point;origin[0]+=offset[0];origin[2]+=offset[2];origin[1]+=.05f;
        const auto clearance=Trace(origin,{0,1,0},height-.05f);if(!clearance)return {};
        if(clearance->hit){vertical.velocity=0;pending_vertical=vertical;return request.from;}
    }
    for(const auto& other:roots)if(other&&other->owner!=request.owner) {
        const auto state=session->State(other->owner);
        if(!state||state->health<=0||std::fabs(other->position[1]-point[1])>height)continue;
        if(std::hypot(point[0]-other->position[0],point[2]-other->position[2])<2*request.radius){
            pending_vertical=vertical_states[request.owner.slot];return request.from;
        }
    }
    pending_vertical=vertical;return point;
}
std::optional<tdm::gameplay::Encoded> RootReply() {
    const auto snapshot=session->Snapshot();tdm::motion::RootState state;
    state.run=snapshot.run;state.map_epoch=snapshot.map_epoch;state.revision=snapshot.revision;
    for(size_t slot=0;slot<8;++slot)if(snapshot.entries[slot]&&roots[slot]&&
        roots[slot]->owner==snapshot.entries[slot]->owner&&roots[slot]->life==snapshot.entries[slot]->life)state.entries[slot]=roots[slot];
    const auto payload=tdm::motion::EncodeRootState(state);
    return payload?tdm::gameplay::Encode(tdm::gameplay::Kind::RootState,*payload):std::nullopt;
}
std::optional<combat::Contact> Backend(const combat::ShotQuery& query) {
    std::vector<hitscan::TargetRig> scene;
    for(const auto& entry:session->Snapshot().entries)if(entry) {
        const auto slot=entry->owner.slot;hitscan::TargetRig rig;coop::Body::NativeSnapshot snapshot;
        if(body_owners[slot]!=entry->owner||body_lives[slot]!=entry->life||!bodies[slot]||!bodies[slot]->SnapshotNativeBody(&snapshot)||!bodies[slot]->HitBones(rig.bones)) {
            LOGW("tdm_runtime: Backend slot=%u rejected: owner_match=%d life_match=%d has_body=%d",
                 unsigned(slot), body_owners[slot]==entry->owner, body_lives[slot]==entry->life, bodies[slot]!=nullptr);
            return {};
        }
        rig.life=entry->life;rig.health=entry->health;scene.push_back(rig);
    }
    LOGI("tdm_runtime: Backend ray src=(%llu,%llu) orig=%.3f,%.3f,%.3f dir=%.3f,%.3f,%.3f dist=%.2f scene_count=%zu",
         static_cast<unsigned long long>(query.source.entity.value),
         static_cast<unsigned long long>(query.source.generation),
         query.origin[0], query.origin[1], query.origin[2],
         query.direction[0], query.direction[1], query.direction[2],
         query.max_distance, scene.size());
    for(size_t i=0;i<scene.size();++i) {
        LOGI("tdm_runtime: scene[%zu] life=(%llu,%llu) hp=%.1f head=%.3f,%.3f,%.3f torso=%.3f,%.3f,%.3f",
             i, static_cast<unsigned long long>(scene[i].life.entity.value),
             static_cast<unsigned long long>(scene[i].life.generation),
             scene[i].health,
             scene[i].bones[18][0], scene[i].bones[18][1], scene[i].bones[18][2],
             scene[i].bones[11][0], scene[i].bones[11][1], scene[i].bones[11][2]);
    }
    const auto contact = hitscan::Resolve(query,scene,[](const combat::ShotQuery& ray,float limit) -> std::optional<hitscan::Obstruction> {
        const auto obs = Trace(ray.origin,ray.direction,limit);
        if (obs && obs->hit) {
            // Near-plane clearance at shooter's head (< 25cm):
            if (obs->distance < 0.25f) return hitscan::Obstruction{};
            // Wall is at or behind target hit position (margin from coop_pvp.cpp:405):
            if (obs->distance >= limit - 0.20f) return hitscan::Obstruction{};
        }
        LOGI("tdm_runtime: Trace orig=%.3f,%.3f,%.3f dir=%.3f,%.3f,%.3f limit=%.2f -> hit=%d dist=%.3f",
             ray.origin[0], ray.origin[1], ray.origin[2],
             ray.direction[0], ray.direction[1], ray.direction[2],
             limit, obs ? obs->hit : -1, obs ? obs->distance : -1.0f);
        return obs;
    });
    if(contact) {
        LOGI("tdm_runtime: hitscan contact impact=%u target=(%llu,%llu) dist=%.3f",
             unsigned(contact->impact),
             contact->target ? static_cast<unsigned long long>(contact->target->entity.value) : 0ULL,
             contact->target ? static_cast<unsigned long long>(contact->target->generation) : 0ULL,
             contact->distance);
    } else {
        LOGW("tdm_runtime: hitscan contact is nullopt");
    }
    return contact;
}
tdm::arsenal::Backend ArsenalBackend() {
    tdm::arsenal::Backend backend;
    backend.ray=[](const tdm::arsenal::Ray& ray)->std::optional<tdm::arsenal::Contact>{
        const auto contact=Backend({ray.source,ray.action,1,ray.origin,ray.direction,ray.range});
        return contact?std::optional{tdm::arsenal::Contact{contact->impact,contact->target,contact->distance,contact->region}}:std::nullopt;
    };
    backend.center=[](const combat::BoundState& target)->std::optional<Vec>{
        const auto& root=roots[target.owner.slot];if(!root||root->owner!=target.owner||root->life!=target.entity.life)return {};
        auto center=root->position;center[1]+=.9f;return center;
    };
    backend.clear=[](const Vec& from,const Vec& to)->std::optional<bool>{
        Vec direction{};float length=0;for(size_t i=0;i<3;++i){direction[i]=to[i]-from[i];length+=direction[i]*direction[i];}
        length=std::sqrt(length);if(length<.001f)return true;
        for(auto& component:direction)component/=length;
        const auto trace=Trace(from,direction,length);
        LOGI("tdm_runtime: blast_clear from=%.3f,%.3f,%.3f to=%.3f,%.3f,%.3f hit=%d distance=%.3f",from[0],from[1],from[2],to[0],to[1],to[2],trace?int(trace->hit):-1,trace?trace->distance:-1.f);
        return trace?std::optional{!trace->hit}:std::nullopt;
    };
    backend.sweep=[](const Vec& from,const Vec& to)->std::optional<tdm::arsenal::Sweep>{
        Vec direction{};float length=0;for(size_t i=0;i<3;++i){direction[i]=to[i]-from[i];length+=direction[i]*direction[i];}
        length=std::sqrt(length);if(length<.00001f)return tdm::arsenal::Sweep{};
        for(auto& component:direction)component/=length;
        const auto trace=Trace(from,direction,length);if(!trace)return {};
        if(!trace->hit)return tdm::arsenal::Sweep{};
        // No verified native surface normal yet. Zero restitution stops the
        // projectile at contact; this is not a homologated bounce model.
        for(auto& component:direction)component=-component;
        return tdm::arsenal::Sweep{std::max(0.f,(trace->distance-.02f)/length),direction};
    };
    return backend;
}
tdm::arsenal_wire::Reply InventoryReply(const tdm::ParticipantRef& owner,uint64_t sequence,tdm::arsenal::Status status,uint64_t now) {
    tdm::arsenal_wire::Reply reply{sequence,status,{}};
    if(const auto inventory=session->Inventory(owner))reply.inventory=tdm::arsenal_wire::FromInventory(*inventory,now);
    return reply;
}
template<class Payload> void SendSocial(uint64_t channel,tdm::gameplay::Kind kind,const std::optional<Payload>& payload) {
    if(!payload){session->Disconnected(channel);transport->Close(channel);return;}
    const auto encoded=tdm::gameplay::Encode(kind,*payload);
    if(!encoded||!transport->Send(channel,*encoded))transport->Close(channel);
}
bool HandleSocial(const tdm::tls::Event& event,uint64_t now) {
    namespace sw=tdm::social_wire;using Kind=tdm::gameplay::Kind;
    const auto kind=event.frame.kind;
    if(kind!=Kind::MatchRequest&&kind!=Kind::TeamRequest&&kind!=Kind::ChatSubmit&&
       kind!=Kind::ChatReceipt&&kind!=Kind::AdminRequest)return false;
    const auto owner=session->Owner(event.id);
    if(!owner){session->Disconnected(event.id);transport->Close(event.id);return true;}
    const auto epoch=session->MatchSnapshot().epoch;
    if(social->Epoch()!=epoch){social->AdvanceEpoch(epoch);known_match_epoch=epoch;}
    if(kind==Kind::MatchRequest) {
        if(event.frame.payload[0]){session->Disconnected(event.id);transport->Close(event.id);return true;}
        std::array<bool,8> admins{};
        for(const auto& entry:session->Registry().Snapshot())if(entry)admins[entry->ref.slot]=admin_policy.Allows(session->Registry(),entry->ref);
        const auto value=sw::FromView(session->MatchSnapshot(),owner->run,rules_revision,now,admins);
        SendSocial(event.id,Kind::MatchState,value?sw::EncodeMatchState(*value):std::nullopt);
    }else if(kind==Kind::ChatSubmit) {
        const auto request=sw::DecodeChatRequest(event.frame.Payload());
        if(!request){session->Disconnected(event.id);transport->Close(event.id);return true;}
        SendSocial(event.id,Kind::ChatAck,sw::EncodeChatAck({request->sequence,social->SubmitChat(*owner,*request,now)}));
    }else if(kind==Kind::ChatReceipt) {
        const auto receipt=sw::DecodeReceipt(event.frame.Payload());
        if(!receipt){session->Disconnected(event.id);transport->Close(event.id);return true;}
        social->Acknowledge(*owner,*receipt);
    }else if(kind==Kind::AdminRequest) {
        const auto request=sw::DecodeAdminRequest(event.frame.Payload());
        if(!request){session->Disconnected(event.id);transport->Close(event.id);return true;}
        SendSocial(event.id,Kind::AdminReply,sw::EncodeAdminReply({request->request_id,social->ExecuteAdmin(*owner,*request,now)}));
    }else {
        const auto request=sw::DecodeTeamRequest(event.frame.Payload());
        if(!request){session->Disconnected(event.id);transport->Close(event.id);return true;}
        auto& history=team_history[owner->slot];
        if(history.owner!=owner){history={};history.owner=owner;}
        sw::TeamReply reply{request->request_id,epoch,sw::TeamStatus::RejectedBalance,{}};
        bool cached=false;
        if(request->epoch!=epoch)reply.status=sw::TeamStatus::InvalidEpoch;
        else {
            for(const auto& saved:history.saved)if(saved.first.request_id==request->request_id){
                cached=true;
                if(saved.first.epoch==request->epoch&&saved.first.team==request->team)reply=saved.second;
                else reply.status=sw::TeamStatus::ConflictingDuplicate;
                break;
            }
            if(!cached){
                if(request->request_id<=history.last)reply.status=sw::TeamStatus::StaleSequence;
                else {
                    if(now-history.window>=1000){history.window=now;history.count=0;}
                    if(history.count>=4)reply.status=sw::TeamStatus::RateLimited;
                    else {
                        ++history.count;
                        if(session->RequestTeam(*owner,request->team,now)) {
                            const auto view=session->MatchSnapshot();const auto& player=view.players[owner->slot];
                            reply.pending=player?player->requested_team:std::nullopt;
                            reply.status=reply.pending?sw::TeamStatus::Queued:sw::TeamStatus::Cancelled;
                        }
                        history.last=request->request_id;history.saved.push_back({*request,reply});
                        if(history.saved.size()>16)history.saved.pop_front();
                    }
                }
            }
        }
        SendSocial(event.id,Kind::TeamReply,sw::EncodeTeamReply(reply));
    }
    return true;
}
void UpdateBodies(uint64_t now) {
    EnsureRoots(now);
    const auto snapshot=session->Snapshot();unsigned count=0;
    for(size_t slot=0;slot<8;++slot) {
        const auto& entry=snapshot.entries[slot];
        if(body_owners[slot]&&(!entry||entry->owner!=body_owners[slot]||body_lives[slot]!=entry->life)) {
            if(bodies[slot])bodies[slot]->RetireNativeBody();body_owners[slot].reset();body_lives[slot].reset();equipped_lives[slot].reset();
        }
        if(!entry)continue;
        if(equipped_lives[slot]!=entry->life) {
            if(session->Equip(entry->owner,{9301,100,1000,10,40},30))equipped_lives[slot]=entry->life;
        }
        if(!bodies[slot])bodies[slot]=coop::Body::MakeNativeBody();
        if(!bodies[slot]){++failures;continue;}
        coop::Body::NativePose pose;
        const auto& root=roots[slot];if(!root)continue;
        std::copy(root->position.begin(),root->position.end(),pose.position);
        pose.yaw=root->yaw;pose.procedural=true;
        pose.motion.pitch=root->pitch;pose.motion.crouch=(root->flags&tdm::motion::kCrouch)!=0;
        pose.motion.dead=entry->health<=0;pose.motion.generation=1;
        if(!bodies[slot]->TickNativeBody(pose))continue;
        coop::Body::NativeSnapshot actual;
        if(!bodies[slot]->SnapshotNativeBody(&actual))continue;
        body_owners[slot]=entry->owner;body_lives[slot]=entry->life;++count;
        float bones[25][3];if(!bodies[slot]->HitBones(bones))continue;
        const float c=std::cos(root->pitch);
        const Vec dir{std::sin(root->yaw)*c,std::sin(root->pitch),std::cos(root->yaw)*c};
        session->SetAcceptedPose(entry->owner,{{bones[18][0],bones[18][1],bones[18][2]},dir,now});
        // Explicit test-only targeting; production rays follow accepted input.
        if(diagnostic_targeting&&!input_seen[slot])for(const auto& target:snapshot.entries)if(target&&target->team!=entry->team&&target->health>0&&body_owners[target->owner.slot]==target->owner) {
            float other[25][3];if(!bodies[target->owner.slot]->HitBones(other))continue;
            combat::AcceptedPose accepted;float length=0;
            for(size_t i=0;i<3;++i){accepted.origin[i]=bones[18][i];accepted.direction[i]=other[11][i]-bones[18][i];length+=accepted.direction[i]*accepted.direction[i];}
            length=std::sqrt(length);if(length<=0)break;
            for(auto& d:accepted.direction)d/=length;accepted.accepted_ms=now;
            session->SetAcceptedPose(entry->owner,accepted);break;
        }
    }
    rigs=count;peers=unsigned(session->Size());
}
}
bool ConfigureServer(const std::string& path,std::string& error) {
    if(enabled){error="TDM role already configured";return false;}
    std::ifstream input(path,std::ios::binary);if(!input){error="cannot read TDM server config";return false;}
    std::string text(65537,'\0');input.read(text.data(),std::streamsize(text.size()));text.resize(size_t(input.gcount()));
    const auto config=tdm::ParseServerConfig(text);if(!config.config){error=config.error;return false;}
    tdm::ServerRunId run;if(RAND_bytes(run.bytes.data(),int(run.bytes.size()))!=1||!run.Valid()){error="cannot create server run identity";return false;}
    const char* fixture=dev::Env("BLACK_TDM_INTEGRATION_FIXTURE");
    const bool competitive=!(fixture&&std::strcmp(fixture,"1")==0);
    session=std::make_unique<tdm::ServerSession>(run,competitive);
    if(!admin_policy.Replace(config.config->admins)){error="Invalid administrator policy";return false;}
    known_match_epoch=session->MatchSnapshot().epoch;
    social=std::make_unique<tdm::social::Social>(session->Registry(),admin_policy,run,known_match_epoch,
        [](const tdm::ParticipantRef& owner)->std::optional<combat::Team>{
            const auto state=session->State(owner);return state?std::optional{state->team}:std::nullopt;
        },[](const tdm::ParticipantRef& owner){return "Player "+std::to_string(owner.slot+1);},
        [](const tdm::ParticipantRef&,const tdm::social::AdminRequest& request){
            using Status=tdm::social::AdminStatus;
            const auto epoch=session->MatchSnapshot().epoch;
            if(request.expected_match!=epoch)return tdm::social::AdminOutcome{Status::StaleMatch,epoch,rules_revision};
            if(request.expected_revision!=rules_revision)return tdm::social::AdminOutcome{Status::StaleRevision,epoch,rules_revision};
            if(rules_revision==std::numeric_limits<uint64_t>::max())return tdm::social::AdminOutcome{Status::Failed,epoch,rules_revision};
            bool applied=false;
            if(request.kind==tdm::social::AdminKind::StageRules) {
                // Product limits: one minute to two hours, one to1000 team kills.
                if(request.rules.duration_seconds<60||request.rules.duration_seconds>7200||
                   request.rules.team_kill_limit<1||request.rules.team_kill_limit>1000)
                    return tdm::social::AdminOutcome{Status::InvalidState,epoch,rules_revision};
                applied=session->StageRules({uint64_t(request.rules.duration_seconds)*1000,request.rules.team_kill_limit});
            }else applied=session->AdminReset(Now());
            if(applied)++rules_revision;
            return tdm::social::AdminOutcome{applied?Status::Applied:Status::InvalidState,session->MatchSnapshot().epoch,rules_revision};
        });
    social_log=std::make_unique<tdm::social::LogWriter>(std::filesystem::absolute(path).parent_path()/"logs");
    std::vector<tdm::arsenal::WeaponSpec> arsenal_specs;
    // Explicit provisional V1 tuning, independent from native asset identity.
    for(const auto& identity:tdm::arsenal::kIdentities)if(identity.id!=7&&identity.id!=8){
        const bool shotgun=identity.id==2||identity.id==14;
        arsenal_specs.push_back({identity.id,shotgun?8u:30u,shotgun?32u:120u,shotgun?2500u:2000u,
            shotgun?700u:100u,1000,shotgun?12.f:20.f,shotgun?35.f:80.f,.2f,shotgun?.06f:0.f,uint8_t(shotgun?8:1)});
    }
    if(!session->ConfigureArsenal(arsenal_specs,{100,1.8f,700,1000},{12,9.81f,0,5,150,3000,1000,1000})){
        error="Cannot configure authoritative arsenal";return false;
    }
    movement=std::make_unique<tdm::movement::MovementAuthority>([](const tdm::ParticipantRef& owner)->std::optional<combat::LifeRef>{
        const auto state=session->State(owner);return state&&state->health>0?std::optional{state->life}:std::nullopt;
    });
    const char* targeting=dev::Env("BLACK_TDM_TEST_AUTOAIM");diagnostic_targeting=targeting&&std::strcmp(targeting,"1")==0;
    const auto base=std::filesystem::absolute(path).parent_path();
    auto credential=[&](const std::string& value){const std::filesystem::path file(value);return (file.is_absolute()?file:base/file).string();};
    transport=std::make_unique<tdm::tls::Server>(tdm::tls::Options{config.config->bind,config.config->port,credential(config.config->certificate),credential(config.config->private_key),credential(config.config->client_ca)});
    metadata.name=config.config->name;metadata.game_port=config.config->port;
    discovery=std::make_unique<tdm::discovery::Responder>(tdm::discovery::ResponderOptions{config.config->bind,config.config->port,metadata});
    enabled=true;return true;
}
bool Enabled(){return enabled.load();}
void ObserveWorld() {
    if(!Enabled()||failed)return;
    if(!started) {
        std::string error;if(!transport->Start(error)){LOGE("tdm_runtime: listen failed: %s",error.c_str());failed=true;++failures;return;}
        if(!discovery->Start(error)){LOGE("tdm_runtime: LAN discovery unavailable: %s",error.c_str());++failures;}
        started=true;LOGI("tdm_runtime: listening port=%u server_slot=none pose=fixture backend=native",transport->Port());
    }
    const auto now=Now();
    if(server_tick==std::numeric_limits<uint64_t>::max()){failed=true;++failures;return;}++server_tick;
    if(!session->Tick(now)){failed=true;++failures;LOGE("tdm_runtime: authority tick failed");return;}
    const auto epoch=session->MatchSnapshot().epoch;
    if(epoch!=known_match_epoch){social->AdvanceEpoch(epoch);known_match_epoch=epoch;}
    for(unsigned i=0;i<16;++i){
        if(!pending_log)pending_log=social->PopLog();
        if(!pending_log||!social_log->Push(*pending_log))break;
        pending_log.reset();
    }
    EnsureRoots(now);
    std::vector<tdm::tls::Event> pending_shots;pending_shots.reserve(64);
    // Bound per-frame work so network traffic cannot monopolize the engine.
    for(unsigned budget=0;budget<64;++budget) {
        const auto event=transport->Poll();if(!event)break;
        if(event->kind==tdm::tls::EventKind::Connected) {
            if(!session->Connected(event->id,event->principal,now))transport->Close(event->id);
            else for(auto& token:tokens)if(!token){token=event->id;break;}
        } else if(event->kind==tdm::tls::EventKind::Disconnected) {
            session->Disconnected(event->id);for(auto& token:tokens)if(token==event->id)token=0;
        } else {
            if(HandleSocial(*event,now))continue;
            if(event->frame.kind==tdm::gameplay::Kind::InventoryRequest){
                const auto owner=session->Owner(event->id);
                if(!owner||event->frame.payload[0]){session->Disconnected(event->id);transport->Close(event->id);continue;}
                EnsureRoots(now);
                SendSocial(event->id,tdm::gameplay::Kind::InventoryReply,
                    tdm::arsenal_wire::EncodeReply(InventoryReply(*owner,0,tdm::arsenal::Status::Committed,now)));
                continue;
            }
            if(event->frame.kind==tdm::gameplay::Kind::ArsenalRequest){
                if(!session->Owner(event->id)||!tdm::arsenal_wire::DecodeRequest(event->frame.Payload())){
                    session->Disconnected(event->id);transport->Close(event->id);continue;
                }
                pending_shots.push_back(*event);continue;
            }
            if(event->frame.kind==tdm::gameplay::Kind::Input) {
                const auto owner=session->Owner(event->id);const auto input=tdm::motion::DecodeInput(event->frame.Payload());
                if(!owner||!input){session->Disconnected(event->id);transport->Close(event->id);continue;}
                EnsureRoots(now);
                const tdm::movement::MoveIntent intent{input->expected_life,input->sequence,input->axes,input->yaw,input->pitch,input->flags};
                pending_vertical.reset();
                const auto result=movement->Apply(*owner,intent,server_tick,now,Sweep);
                if(result.status==tdm::movement::MoveStatus::Accepted){
                    if(pending_vertical)vertical_states[owner->slot]=*pending_vertical;
                    input_seen[owner->slot]=true;++moves;
                }
                continue;
            }
            if(event->frame.kind==tdm::gameplay::Kind::RootRequest) {
                if(!session->Owner(event->id)||event->frame.payload[0]) {session->Disconnected(event->id);transport->Close(event->id);continue;}
                EnsureRoots(now);const auto reply=RootReply();
                if(!reply||!transport->Send(event->id,*reply))transport->Close(event->id);
                continue;
            }
            if(event->frame.kind==tdm::gameplay::Kind::Shot&&!diagnostic_targeting){
                session->Disconnected(event->id);transport->Close(event->id);continue;
            }
            if(event->frame.kind==tdm::gameplay::Kind::Shot&&session->Owner(event->id)) {
                pending_shots.push_back(*event);continue;
            }
            const auto result=session->Receive(event->id,event->frame,now,Backend);
            if(result.reply&&!transport->Send(event->id,*result.reply))transport->Close(event->id);
            if(result.close)transport->Close(event->id);
        }
    }
    for(auto& token:tokens)if(token&&session->HelloExpired(token,now)){session->Disconnected(token);transport->Close(token);token=0;}
    for(const auto token:tokens)if(token)if(const auto owner=session->Owner(token)) {
        if(now>=next_delivery[owner->slot])if(const auto message=social->PollDelivery(*owner)) {
            SendSocial(token,tdm::gameplay::Kind::ChatMessage,tdm::social_wire::EncodeChatMessage(*message));
            next_delivery[owner->slot]=now+250;
        }
    }
    UpdateBodies(now);
    const auto arsenal_backend=ArsenalBackend();
    if(!session->TickArsenal(now,arsenal_backend)){failed=true;++failures;return;}
    for(const auto& effect:session->LastArsenalEffects())if(effect){
        unsigned targets=0;for(const auto& damage:effect->damage)if(damage)++targets;
        const auto origin=effect->explosion_origin.value_or(Vec{});
        LOGI("tdm_runtime: explosion action=%llu status=%u targets=%u origin=%.3f,%.3f,%.3f",static_cast<unsigned long long>(effect->action),unsigned(effect->status),targets,origin[0],origin[1],origin[2]);
    }
    for(const auto& shot:pending_shots) {
        if(shot.frame.kind==tdm::gameplay::Kind::ArsenalRequest){
            const auto owner=session->Owner(shot.id);
            const auto request=tdm::arsenal_wire::DecodeRequest(shot.frame.Payload());
            if(!owner||!request){transport->Close(shot.id);continue;}
            const auto result=session->Act(*owner,{request->life,request->sequence},
                tdm::ServerSession::ArsenalAction(request->action),request->weapon,now,arsenal_backend);
            SendSocial(shot.id,tdm::gameplay::Kind::ArsenalReply,
                tdm::arsenal_wire::EncodeReply(InventoryReply(*owner,request->sequence,result.status,now)));
            if(request->action==tdm::arsenal_wire::Action::Throw)if(const auto inventory=session->Inventory(*owner);inventory&&inventory->pose){
                const auto& p=*inventory->pose;LOGI("tdm_runtime: throw_pose origin=%.3f,%.3f,%.3f direction=%.3f,%.3f,%.3f",p.origin[0],p.origin[1],p.origin[2],p.direction[0],p.direction[1],p.direction[2]);
            }
            LOGI("tdm_runtime: arsenal channel=%llu action=%u status=%u",static_cast<unsigned long long>(shot.id),unsigned(request->action),unsigned(result.status));
            continue;
        }
        const auto result=session->Receive(shot.id,shot.frame,now,Backend);
        if(result.reply&&!transport->Send(shot.id,*result.reply))transport->Close(shot.id);
        if(result.close)transport->Close(shot.id);
        if(result.reply) {
            ++shots;tdm::gameplay::Reader reader;const auto frame=reader.Feed(result.reply->Bytes()).frame;
            if(frame)if(const auto reply=tdm::gameplay::DecodeReply(frame->Payload())) {
                if(reply->combat==combat::ShotStatus::Hit||reply->combat==combat::ShotStatus::Killed)++hits;
                LOGI("tdm_runtime: shot channel=%llu status=%u combat=%u ammo=%u",static_cast<unsigned long long>(shot.id),unsigned(reply->status),reply->combat?unsigned(*reply->combat):255,reply->ammo);
            }
        }
    }
    metadata.players=uint8_t(session->Size());discovery->SetMetadata(metadata);
    {
        std::lock_guard lock(dashboard_mutex);
        dashboard_state.server_name = metadata.name;
        dashboard_state.port = transport ? transport->Port() : 0;
        dashboard_state.match = session->MatchSnapshot();
        dashboard_state.snapshot = session->Snapshot();
        dashboard_state.peer_count = peers.load();
        dashboard_state.rig_count = rigs.load();
        dashboard_state.shots_count = shots.load();
        dashboard_state.hits_count = hits.load();
        dashboard_state.has_state = true;
    }
}
void BeforeLevelTeardown(unsigned manager) {
    if(!Enabled())return;
    for(auto& body:bodies)if(body)body->OnLevelTeardown(manager);
    body_owners={};body_lives={};equipped_lives={};
    for(const auto& root:roots)if(root)movement->Remove(root->owner);roots={};input_seen={};vertical_states={};pending_vertical.reset();
    if(!session->ResetMap()){failed=true;++failures;}
    for(auto token:tokens)if(token)if(const auto assignment=session->Assignment(token)) {
        const auto payload=tdm::gameplay::EncodeAssigned(*assignment);
        if(payload)if(const auto encoded=tdm::gameplay::Encode(tdm::gameplay::Kind::Assigned,*payload))transport->Send(token,*encoded);
        session->Equip(assignment->owner,{9301,100,1000,10,40},30);
    }
}
bool OwnsActor(unsigned actor){if(!Enabled()||!actor)return false;for(const auto& body:bodies)if(body&&body->Actor()==actor)return true;return false;}
void Pump(){if(!Enabled())return;const auto now=Now();if(now<next_report)return;next_report=now+2000;Summary();}
void Summary(){if(Enabled())LOGI("tdm_runtime: peers=%u rigs=%u shots=%u hits=%u failures=%u moves=%u protagonist=retained",peers.load(),rigs.load(),shots.load(),hits.load(),failures.load(),moves.load());}
void Stop(){if(discovery)discovery->Stop();if(transport)transport->Stop();}
void DrawServerMenu() {
    ServerDashboardState state;
    {
        std::lock_guard lock(dashboard_mutex);
        state = dashboard_state;
    }
    ImGui::TextColored(ImVec4(0.2f, 1.0f, 0.4f, 1.0f), "TDM DEDICATED SERVER ACTIVE");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Text("Server: %s", state.server_name.empty() ? "BLACK TDM Server" : state.server_name.c_str());
    ImGui::Text("Port: %u  |  Connected: %u/8 players  |  Active Rigs: %u", state.port, state.peer_count, state.rig_count);
    ImGui::Spacing();

    const char* phases[] = {"Waiting for an opponent", "Countdown", "Playing", "Finished"};
    const char* phase_name = (int(state.match.phase) >= 0 && int(state.match.phase) <= 3) ? phases[int(state.match.phase)] : "Unknown";
    ImGui::TextColored(ImVec4(0.9f, 0.8f, 0.3f, 1.0f), "Match Status: %s", phase_name);
    ImGui::Text("Score:  Black Ops %u  -  %u Seventh Wave", state.match.score[0], state.match.score[1]);
    if (state.match.phase == tdm::match::Phase::Playing) {
        const uint64_t now = Now();
        const uint64_t elapsed = (now >= state.match.started_ms) ? (now - state.match.started_ms) : 0;
        const uint64_t remaining_ms = (state.match.active.duration_ms > elapsed) ? (state.match.active.duration_ms - elapsed) : 0;
        ImGui::Text("Time Remaining: %llu:%02llu",
            static_cast<unsigned long long>(remaining_ms / 60000),
            static_cast<unsigned long long>((remaining_ms / 1000) % 60));
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextUnformatted("Connected Participants:");
    if (ImGui::BeginTable("##tdm_server_participants", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed, 40);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Team", ImGuiTableColumnFlags_WidthFixed, 100);
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn("Kills", ImGuiTableColumnFlags_WidthFixed, 50);
        ImGui::TableSetupColumn("Deaths", ImGuiTableColumnFlags_WidthFixed, 50);
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < 8; ++i) {
            const auto& player = state.match.players[i];
            if (!player) continue;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%zu", i + 1);
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("Player %zu", i + 1);
            ImGui::TableSetColumnIndex(2);
            if (player->team == tdm::combat::Team::BlackOps) {
                ImGui::TextColored(ImVec4(0.3f, 0.7f, 1.0f, 1.0f), "Black Ops");
            } else {
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Seventh Wave");
            }
            ImGui::TableSetColumnIndex(3);
            if (player->alive) {
                ImGui::TextColored(ImVec4(0.2f, 1.0f, 0.2f, 1.0f), "Alive");
            } else {
                ImGui::TextColored(ImVec4(0.8f, 0.8f, 0.8f, 1.0f), "Dead");
            }
            ImGui::TableSetColumnIndex(4);
            ImGui::Text("%u", player->kills);
            ImGui::TableSetColumnIndex(5);
            ImGui::Text("%u", player->deaths);
        }
        ImGui::EndTable();
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Text("Server Stats: %llu shots fired  |  %llu hits registered  |  %llu moves accepted",
        static_cast<unsigned long long>(state.shots_count),
        static_cast<unsigned long long>(state.hits_count),
        static_cast<unsigned long long>(moves.load()));
}
}
#else
namespace game::tdm::runtime {
bool ConfigureServer(const std::string&,std::string& error){error="build requires BLACK_TDM_TLS=ON";return false;}
bool Enabled(){return false;}void ObserveWorld(){}void BeforeLevelTeardown(unsigned){}bool OwnsActor(unsigned){return false;}void Pump(){}void Stop(){}void Summary(){}void DrawServerMenu(){}
}
#endif
