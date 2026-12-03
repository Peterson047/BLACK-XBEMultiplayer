#pragma once
#include "net/tdm/handshake.h"
#include "net/tdm/match_rules.h"
#include "net/tdm/social.h"

// Strict data codecs only. A decoded AdminRequest grants no permission: the
// authenticated channel and live AdminPolicy must authorize execution. Chat
// recipients are never accepted from a client or encoded in deliveries.
namespace net::tdm::social_wire {
namespace detail {
inline void Put(std::span<uint8_t> bytes,size_t at,uint64_t value,unsigned count){for(unsigned i=0;i<count;++i)bytes[at+i]=uint8_t(value>>(8*i));}
inline uint64_t Get(std::span<const uint8_t> bytes,size_t at,unsigned count){uint64_t value=0;for(unsigned i=0;i<count;++i)value|=uint64_t(bytes[at+i])<<(8*i);return value;}
inline bool Zero(std::span<const uint8_t> bytes){return std::all_of(bytes.begin(),bytes.end(),[](uint8_t value){return value==0;});}
inline bool Team(combat::Team team){return team==combat::Team::BlackOps||team==combat::Team::SeventhWave;}
inline uint8_t TeamByte(std::optional<combat::Team> team){return team?uint8_t(*team):255;}
inline bool Channel(social::Channel channel){return channel==social::Channel::Global||channel==social::Channel::Team;}
inline bool MessageId(const social::MessageId& id){return id.run.Valid()&&id.epoch&&id.sequence;}
inline void PutId(std::span<uint8_t> bytes,size_t at,const social::MessageId& id){std::copy(id.run.bytes.begin(),id.run.bytes.end(),bytes.begin()+at);Put(bytes,at+16,id.epoch,8);Put(bytes,at+24,id.sequence,8);}
inline social::MessageId GetId(std::span<const uint8_t> bytes,size_t at){social::MessageId id;std::copy_n(bytes.begin()+at,16,id.run.bytes.begin());id.epoch=Get(bytes,at+16,8);id.sequence=Get(bytes,at+24,8);return id;}
inline bool ChatStatus(social::ChatStatus value){return int(value)>=0&&int(value)<=int(social::ChatStatus::Exhausted);}
inline bool AdminStatus(social::AdminStatus value){return int(value)>=0&&int(value)<=int(social::AdminStatus::Failed);}
}
enum class TeamStatus:uint8_t {Queued,Cancelled,InvalidSender,InvalidEpoch,InvalidSequence,RejectedBalance,StaleSequence,ConflictingDuplicate,RateLimited};
struct TeamRequest {uint64_t epoch=0,request_id=0;combat::Team team=combat::Team::BlackOps;};
struct TeamReply {uint64_t request_id=0,epoch=0;TeamStatus status=TeamStatus::InvalidSender;std::optional<combat::Team> pending;};
inline std::optional<std::array<uint8_t,17>> EncodeTeamRequest(const TeamRequest& request){
    if(!request.epoch||!request.request_id||!detail::Team(request.team))return {};
    std::array<uint8_t,17> bytes{};detail::Put(bytes,0,request.epoch,8);detail::Put(bytes,8,request.request_id,8);bytes[16]=uint8_t(request.team);return bytes;
}
inline std::optional<TeamRequest> DecodeTeamRequest(std::span<const uint8_t> bytes){
    if(bytes.size()!=17)return {};TeamRequest value{detail::Get(bytes,0,8),detail::Get(bytes,8,8),combat::Team(bytes[16])};return EncodeTeamRequest(value)?std::optional{value}:std::nullopt;
}
inline std::optional<std::array<uint8_t,18>> EncodeTeamReply(const TeamReply& reply){
    if(!reply.epoch||int(reply.status)>int(TeamStatus::RateLimited)||(reply.pending&&!detail::Team(*reply.pending))||
       (reply.status==TeamStatus::Queued&&(!reply.pending||!reply.request_id))||(reply.status==TeamStatus::Cancelled&&reply.pending))return {};
    std::array<uint8_t,18> bytes{};detail::Put(bytes,0,reply.request_id,8);detail::Put(bytes,8,reply.epoch,8);bytes[16]=uint8_t(reply.status);bytes[17]=detail::TeamByte(reply.pending);return bytes;
}
inline std::optional<TeamReply> DecodeTeamReply(std::span<const uint8_t> bytes){
    if(bytes.size()!=18||(bytes[17]>1&&bytes[17]!=255))return {};TeamReply value{detail::Get(bytes,0,8),detail::Get(bytes,8,8),TeamStatus(bytes[16]),{}};if(bytes[17]!=255)value.pending=combat::Team(bytes[17]);return EncodeTeamReply(value)?std::optional{value}:std::nullopt;
}
inline std::optional<std::array<uint8_t,275>> EncodeChatRequest(const social::ChatRequest& request){
    if(!request.epoch||!request.sequence||!detail::Channel(request.channel)||!social::ValidText(request.text))return {};
    std::array<uint8_t,275> bytes{};detail::Put(bytes,0,request.epoch,8);detail::Put(bytes,8,request.sequence,8);bytes[16]=uint8_t(request.channel);detail::Put(bytes,17,request.text.size(),2);std::copy(request.text.begin(),request.text.end(),bytes.begin()+19);return bytes;
}
inline std::optional<social::ChatRequest> DecodeChatRequest(std::span<const uint8_t> bytes){
    if(bytes.size()!=275)return {};const size_t size=detail::Get(bytes,17,2);if(!size||size>256||!detail::Zero(bytes.subspan(19+size)))return {};
    social::ChatRequest value{detail::Get(bytes,0,8),detail::Get(bytes,8,8),social::Channel(bytes[16]),std::string(bytes.begin()+19,bytes.begin()+19+size)};return EncodeChatRequest(value)?std::optional{value}:std::nullopt;
}
struct ChatAck {uint64_t request_sequence=0;social::ChatAck ack;};
inline std::optional<std::array<uint8_t,42>> EncodeChatAck(const ChatAck& value){
    if(!detail::ChatStatus(value.ack.status))return {};
    if(value.ack.status==social::ChatStatus::Accepted){if(!value.request_sequence||!value.ack.message||!detail::MessageId(*value.ack.message))return {};}
    else if(value.ack.message||value.ack.duplicate)return {};
    std::array<uint8_t,42> bytes{};detail::Put(bytes,0,value.request_sequence,8);bytes[8]=uint8_t(value.ack.status);bytes[9]=value.ack.duplicate?1:0;if(value.ack.message)detail::PutId(bytes,10,*value.ack.message);return bytes;
}
inline std::optional<ChatAck> DecodeChatAck(std::span<const uint8_t> bytes){
    if(bytes.size()!=42||bytes[9]>1)return {};ChatAck value;value.request_sequence=detail::Get(bytes,0,8);value.ack.status=social::ChatStatus(bytes[8]);value.ack.duplicate=bytes[9]!=0;
    if(value.ack.status==social::ChatStatus::Accepted)value.ack.message=detail::GetId(bytes,10);else if(!detail::Zero(bytes.subspan(10)))return {};
    return EncodeChatAck(value)?std::optional{value}:std::nullopt;
}
inline std::optional<std::array<uint8_t,382>> EncodeChatMessage(const social::Message& message){
    const auto sender=EncodeParticipant(message.sender);
    if(!sender||!detail::MessageId(message.id)||message.sender.run!=message.id.run||!detail::Channel(message.channel)||!social::ValidText(message.sender_name,64)||!social::ValidText(message.text))return {};
    if(message.channel==social::Channel::Global?bool(message.team):(!message.team||!detail::Team(*message.team)))return {};
    std::array<uint8_t,382> bytes{};detail::PutId(bytes,0,message.id);std::copy(sender->begin(),sender->end(),bytes.begin()+32);bytes[57]=uint8_t(message.channel);bytes[58]=detail::TeamByte(message.team);bytes[59]=uint8_t(message.sender_name.size());detail::Put(bytes,60,message.text.size(),2);
    std::copy(message.sender_name.begin(),message.sender_name.end(),bytes.begin()+62);std::copy(message.text.begin(),message.text.end(),bytes.begin()+126);return bytes;
}
inline std::optional<social::Message> DecodeChatMessage(std::span<const uint8_t> bytes){
    if(bytes.size()!=382||!bytes[59]||bytes[59]>64||(bytes[58]>1&&bytes[58]!=255))return {};
    const size_t size=detail::Get(bytes,60,2);if(!size||size>256||!detail::Zero(bytes.subspan(62+bytes[59],64-bytes[59]))||!detail::Zero(bytes.subspan(126+size)))return {};
    const auto sender=DecodeParticipant(bytes.subspan(32,25));if(!sender)return {};
    social::Message value;value.id=detail::GetId(bytes,0);value.sender=*sender;value.channel=social::Channel(bytes[57]);if(bytes[58]!=255)value.team=combat::Team(bytes[58]);value.sender_name=std::string(bytes.begin()+62,bytes.begin()+62+bytes[59]);value.text=std::string(bytes.begin()+126,bytes.begin()+126+size);
    return EncodeChatMessage(value)?std::optional{value}:std::nullopt;
}
inline std::optional<std::array<uint8_t,32>> EncodeReceipt(const social::MessageId& id){if(!detail::MessageId(id))return {};std::array<uint8_t,32> bytes{};detail::PutId(bytes,0,id);return bytes;}
inline std::optional<social::MessageId> DecodeReceipt(std::span<const uint8_t> bytes){if(bytes.size()!=32)return {};const auto id=detail::GetId(bytes,0);return detail::MessageId(id)?std::optional{id}:std::nullopt;}
inline std::optional<std::array<uint8_t,41>> EncodeAdminRequest(const social::AdminRequest& request){
    if(!request.epoch||!request.request_id||!request.expected_match||!request.expected_revision)return {};
    if(request.kind==social::AdminKind::StageRules){if(!request.rules.duration_seconds||!request.rules.team_kill_limit)return {};}
    else if(request.kind!=social::AdminKind::Reset||request.rules!=social::Rules{})return {};
    std::array<uint8_t,41> bytes{};detail::Put(bytes,0,request.epoch,8);detail::Put(bytes,8,request.request_id,8);bytes[16]=uint8_t(request.kind);detail::Put(bytes,17,request.rules.duration_seconds,4);detail::Put(bytes,21,request.rules.team_kill_limit,4);detail::Put(bytes,25,request.expected_match,8);detail::Put(bytes,33,request.expected_revision,8);return bytes;
}
inline std::optional<social::AdminRequest> DecodeAdminRequest(std::span<const uint8_t> bytes){
    if(bytes.size()!=41)return {};social::AdminRequest value;value.epoch=detail::Get(bytes,0,8);value.request_id=detail::Get(bytes,8,8);value.kind=social::AdminKind(bytes[16]);value.rules={uint32_t(detail::Get(bytes,17,4)),uint32_t(detail::Get(bytes,21,4))};value.expected_match=detail::Get(bytes,25,8);value.expected_revision=detail::Get(bytes,33,8);return EncodeAdminRequest(value)?std::optional{value}:std::nullopt;
}
struct AdminReply {uint64_t request_id=0;social::AdminAck ack;};
inline std::optional<std::array<uint8_t,26>> EncodeAdminReply(const AdminReply& reply){
    if(!detail::AdminStatus(reply.ack.status)||(reply.ack.status==social::AdminStatus::Applied&&(!reply.request_id||!reply.ack.match||!reply.ack.revision)))return {};
    std::array<uint8_t,26> bytes{};detail::Put(bytes,0,reply.request_id,8);bytes[8]=uint8_t(reply.ack.status);bytes[9]=reply.ack.duplicate?1:0;detail::Put(bytes,10,reply.ack.match,8);detail::Put(bytes,18,reply.ack.revision,8);return bytes;
}
inline std::optional<AdminReply> DecodeAdminReply(std::span<const uint8_t> bytes){
    if(bytes.size()!=26||bytes[9]>1)return {};AdminReply reply;reply.request_id=detail::Get(bytes,0,8);reply.ack={social::AdminStatus(bytes[8]),detail::Get(bytes,10,8),detail::Get(bytes,18,8),bytes[9]!=0};return EncodeAdminReply(reply)?std::optional{reply}:std::nullopt;
}
struct MatchEntry {
    ParticipantRef owner;combat::Team team=combat::Team::BlackOps;uint32_t kills=0,deaths=0;
    std::optional<combat::Team> pending_team;bool alive=true;uint64_t generation=0;
    uint32_t respawn_remaining_ms=0,protection_remaining_ms=0;bool admin=false;
};
struct MatchState {
    ServerRunId run;uint64_t epoch=0,revision=0;match::Rules active,pending;
    match::Phase phase=match::Phase::Waiting;match::Winner winner=match::Winner::None;match::EndReason reason=match::EndReason::None;
    uint64_t elapsed_ms=0;uint32_t countdown_remaining_ms=0;uint64_t remaining_ms=0;
    std::array<uint32_t,2> score{};std::array<std::optional<MatchEntry>,8> entries{};
};
inline bool Valid(const MatchEntry& entry,const ServerRunId& run){
    return entry.owner.Valid()&&entry.owner.run==run&&detail::Team(entry.team)&&(!entry.pending_team||detail::Team(*entry.pending_team))&&entry.generation&&
        entry.respawn_remaining_ms<=3000&&entry.protection_remaining_ms<=2000&&
        (entry.alive?entry.respawn_remaining_ms==0:entry.protection_remaining_ms==0);
}
inline std::optional<std::array<uint8_t,512>> EncodeMatchState(const MatchState& state){
    if(!state.run.Valid()||!state.epoch||!state.revision||!state.active.duration_ms||!state.active.kill_limit||!state.pending.duration_ms||!state.pending.kill_limit||
       int(state.phase)<0||int(state.phase)>int(match::Phase::Finished)||int(state.winner)<0||int(state.winner)>int(match::Winner::Draw)||int(state.reason)<0||int(state.reason)>int(match::EndReason::Exhausted)||state.elapsed_ms>state.active.duration_ms||state.remaining_ms>state.active.duration_ms||state.countdown_remaining_ms>5000)return {};
    std::array<const MatchEntry*,8> sorted{};size_t count=0;for(const auto& entry:state.entries)if(entry){if(!Valid(*entry,state.run)||sorted[entry->owner.slot])return {};sorted[entry->owner.slot]=&*entry;++count;}
    std::array<uint8_t,512> bytes{};std::copy(state.run.bytes.begin(),state.run.bytes.end(),bytes.begin());detail::Put(bytes,16,state.epoch,8);detail::Put(bytes,24,state.revision,8);detail::Put(bytes,32,state.active.duration_ms,8);detail::Put(bytes,40,state.active.kill_limit,4);detail::Put(bytes,44,state.pending.duration_ms,8);detail::Put(bytes,52,state.pending.kill_limit,4);bytes[56]=uint8_t(state.phase);bytes[57]=uint8_t(state.winner);bytes[58]=uint8_t(state.reason);detail::Put(bytes,59,state.elapsed_ms,8);detail::Put(bytes,67,state.countdown_remaining_ms,4);detail::Put(bytes,71,state.remaining_ms,8);detail::Put(bytes,79,state.score[0],4);detail::Put(bytes,83,state.score[1],4);bytes[87]=uint8_t(count);
    size_t at=88;for(const auto* entry:sorted)if(entry){const auto owner=EncodeParticipant(entry->owner);std::copy(owner->begin(),owner->end(),bytes.begin()+at);bytes[at+25]=uint8_t(entry->team);detail::Put(bytes,at+26,entry->kills,4);detail::Put(bytes,at+30,entry->deaths,4);bytes[at+34]=detail::TeamByte(entry->pending_team);bytes[at+35]=entry->alive?1:0;detail::Put(bytes,at+36,entry->generation,8);detail::Put(bytes,at+44,entry->respawn_remaining_ms,4);detail::Put(bytes,at+48,entry->protection_remaining_ms,4);bytes[at+52]=entry->admin?1:0;at+=53;}
    return bytes;
}
inline std::optional<MatchState> DecodeMatchState(std::span<const uint8_t> bytes){
    if(bytes.size()!=512||bytes[87]>8)return {};MatchState state;std::copy_n(bytes.begin(),16,state.run.bytes.begin());state.epoch=detail::Get(bytes,16,8);state.revision=detail::Get(bytes,24,8);state.active={detail::Get(bytes,32,8),uint32_t(detail::Get(bytes,40,4))};state.pending={detail::Get(bytes,44,8),uint32_t(detail::Get(bytes,52,4))};state.phase=match::Phase(bytes[56]);state.winner=match::Winner(bytes[57]);state.reason=match::EndReason(bytes[58]);state.elapsed_ms=detail::Get(bytes,59,8);state.countdown_remaining_ms=uint32_t(detail::Get(bytes,67,4));state.remaining_ms=detail::Get(bytes,71,8);state.score={uint32_t(detail::Get(bytes,79,4)),uint32_t(detail::Get(bytes,83,4))};
    size_t at=88;int previous=-1;for(unsigned n=0;n<bytes[87];++n){const auto owner=DecodeParticipant(bytes.subspan(at,25));if(!owner||int(owner->slot)<=previous||(bytes[at+34]>1&&bytes[at+34]!=255)||bytes[at+35]>1||bytes[at+52]>1)return {};previous=owner->slot;MatchEntry entry;entry.owner=*owner;entry.team=combat::Team(bytes[at+25]);entry.kills=uint32_t(detail::Get(bytes,at+26,4));entry.deaths=uint32_t(detail::Get(bytes,at+30,4));if(bytes[at+34]!=255)entry.pending_team=combat::Team(bytes[at+34]);entry.alive=bytes[at+35]!=0;entry.generation=detail::Get(bytes,at+36,8);entry.respawn_remaining_ms=uint32_t(detail::Get(bytes,at+44,4));entry.protection_remaining_ms=uint32_t(detail::Get(bytes,at+48,4));entry.admin=bytes[at+52]!=0;state.entries[owner->slot]=entry;at+=53;}
    if(!detail::Zero(bytes.subspan(at)))return {};return EncodeMatchState(state)?std::optional{state}:std::nullopt;
}
inline std::optional<MatchState> FromView(const match::View& view,ServerRunId run,uint64_t revision,uint64_t now_ms,const std::array<bool,8>& admins){
    MatchState result;result.run=run;result.epoch=view.epoch;result.revision=revision;result.active=view.active;result.pending=view.pending;result.phase=view.phase;result.winner=view.winner;result.reason=view.reason;result.score=view.score;
    if(view.phase==match::Phase::Playing||view.phase==match::Phase::Finished){if(now_ms<view.started_ms)return {};result.elapsed_ms=std::min(now_ms-view.started_ms,view.active.duration_ms);if(view.phase==match::Phase::Playing)result.remaining_ms=view.active.duration_ms-result.elapsed_ms;}
    if(view.phase==match::Phase::Countdown){if(now_ms<view.countdown_ms)return {};const auto elapsed=now_ms-view.countdown_ms;result.countdown_remaining_ms=elapsed>=5000?0:uint32_t(5000-elapsed);}
    for(const auto& player:view.players)if(player){MatchEntry entry;entry.owner=player->owner;entry.team=player->team;entry.kills=player->kills;entry.deaths=player->deaths;entry.pending_team=player->requested_team;entry.alive=player->alive;entry.generation=player->generation;if(player->owner.slot>=8)return {};entry.admin=admins[player->owner.slot];if(view.phase!=match::Phase::Finished){const auto start=player->alive?player->spawned_ms:player->died_ms;if(now_ms<start)return {};const auto elapsed=now_ms-start;if(player->alive)entry.protection_remaining_ms=elapsed>=2000?0:uint32_t(2000-elapsed);else entry.respawn_remaining_ms=elapsed>=3000?0:uint32_t(3000-elapsed);}if(result.entries[entry.owner.slot])return {};result.entries[entry.owner.slot]=entry;}
    return EncodeMatchState(result)?std::optional{result}:std::nullopt;
}
} // namespace net::tdm::social_wire
