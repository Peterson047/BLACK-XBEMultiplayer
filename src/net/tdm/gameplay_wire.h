#pragma once

#include <bit>
#include "net/tdm/handshake.h"
#include "net/tdm/shot_pipeline.h"
#include "net/tdm/motion_wire.h"
#include "net/tdm/social_wire.h"

namespace net::tdm::gameplay {
enum class Kind:uint8_t {Hello=1,Assigned,Shot,ShotReply,Snapshot,Refused,Ping,Pong,StateRequest,Input=10,RootState=11,RootRequest=12,MatchRequest=13,MatchState=14,TeamRequest=15,TeamReply=16,ChatSubmit=17,ChatAck=18,ChatMessage=19,ChatReceipt=20,AdminRequest=21,AdminReply=22,ArsenalRequest=23,ArsenalReply=24,InventoryRequest=25,InventoryReply=26};
inline constexpr size_t kHeaderBytes=8,kPayloadBytes=640;
inline size_t PayloadSize(Kind kind) {
    switch(kind) {
    case Kind::Hello:return 16;case Kind::Assigned:return 42;case Kind::Shot:return 24;
    case Kind::ShotReply:return 15;case Kind::Snapshot:return 505;case Kind::Refused:return 1;
    case Kind::Ping:case Kind::Pong:return 8;case Kind::StateRequest:case Kind::RootRequest:return 1;
    case Kind::Input:return 44;case Kind::RootState:return 553;
    case Kind::MatchRequest:return 1;case Kind::MatchState:return 512;
    case Kind::TeamRequest:return 17;case Kind::TeamReply:return 18;
    case Kind::ChatSubmit:return 275;case Kind::ChatAck:return 42;case Kind::ChatMessage:return 382;
    case Kind::ChatReceipt:return 32;case Kind::AdminRequest:return 41;case Kind::AdminReply:return 26;
    case Kind::ArsenalRequest:return 29;case Kind::ArsenalReply:case Kind::InventoryReply:return 58;case Kind::InventoryRequest:return 1;
    }return 0;
}
inline bool ClientCanSend(Kind kind) {return kind==Kind::Hello || kind==Kind::Shot || kind==Kind::Ping || kind==Kind::StateRequest || kind==Kind::Input || kind==Kind::RootRequest || kind==Kind::MatchRequest || kind==Kind::TeamRequest || kind==Kind::ChatSubmit || kind==Kind::ChatReceipt || kind==Kind::AdminRequest || kind==Kind::ArsenalRequest || kind==Kind::InventoryRequest;}
inline bool ServerCanSend(Kind kind) {return kind==Kind::Assigned || kind==Kind::ShotReply || kind==Kind::Snapshot || kind==Kind::Refused || kind==Kind::Pong || kind==Kind::RootState || kind==Kind::MatchState || kind==Kind::TeamReply || kind==Kind::ChatAck || kind==Kind::ChatMessage || kind==Kind::AdminReply || kind==Kind::ArsenalReply || kind==Kind::InventoryReply;}
struct Frame {
    Kind kind=Kind::Hello;
    std::array<uint8_t,kPayloadBytes> payload{};
    std::span<const uint8_t> Payload() const {return {payload.data(),PayloadSize(kind)};}
};
struct Encoded {
    std::array<uint8_t,kHeaderBytes+kPayloadBytes> bytes{};size_t size=0;
    std::span<const uint8_t> Bytes() const {return {bytes.data(),size};}
};
inline std::optional<Encoded> Encode(Kind kind,std::span<const uint8_t> payload) {
    const auto size=PayloadSize(kind);if(!size || payload.size()!=size) return {};
    Encoded result;result.bytes[0]='T';result.bytes[1]='D';result.bytes[2]='G';result.bytes[3]='2';
    result.bytes[4]=uint8_t(kind);result.bytes[6]=uint8_t(size);result.bytes[7]=uint8_t(size>>8);
    std::copy(payload.begin(),payload.end(),result.bytes.begin()+kHeaderBytes);result.size=kHeaderBytes+size;return result;
}
struct Read {size_t consumed=0;bool rejected=false;std::optional<Frame> frame;};
class Reader {
public:
    Read Feed(std::span<const uint8_t> input) {
        Read result;if(rejected_) {result.rejected=true;return result;}
        while(!input.empty()) {
            const auto count=std::min(input.size(),Needed());
            std::copy_n(input.begin(),count,bytes_.begin()+have_);have_+=count;result.consumed+=count;input=input.subspan(count);
            if(have_<kHeaderBytes) break;
            if(!payload_size_) {
                payload_size_=PayloadSize(Kind(bytes_[4]));
                const size_t length=size_t(bytes_[6])|(size_t(bytes_[7])<<8);
                if(bytes_[0]!='T'||bytes_[1]!='D'||bytes_[2]!='G'||bytes_[3]!='2'||bytes_[5]||!payload_size_||length!=payload_size_) {
                    rejected_=result.rejected=true;return result;
                }
            }
            if(have_==kHeaderBytes+payload_size_) {
                Frame frame;frame.kind=Kind(bytes_[4]);std::copy_n(bytes_.begin()+kHeaderBytes,payload_size_,frame.payload.begin());
                result.frame=frame;have_=payload_size_=0;return result;
            }
        }return result;
    }
    size_t Needed()const {return rejected_?0:(have_<kHeaderBytes?kHeaderBytes:kHeaderBytes+payload_size_)-have_;}
    bool Incomplete()const {return have_!=0;}
private:
    std::array<uint8_t,kHeaderBytes+kPayloadBytes> bytes_{};size_t have_=0,payload_size_=0;bool rejected_=false;
};
namespace detail {
inline void Put(std::span<uint8_t> bytes,size_t at,uint64_t value,size_t count) {for(size_t i=0;i<count;++i)bytes[at+i]=uint8_t(value>>(8*i));}
inline uint64_t Get(std::span<const uint8_t> bytes,size_t at,size_t count) {uint64_t value=0;for(size_t i=0;i<count;++i)value|=uint64_t(bytes[at+i])<<(8*i);return value;}
inline void Float(std::span<uint8_t> bytes,size_t at,float value) {Put(bytes,at,std::bit_cast<uint32_t>(value),4);}
inline float Float(std::span<const uint8_t> bytes,size_t at) {return std::bit_cast<float>(uint32_t(Get(bytes,at,4)));}
inline bool Life(combat::LifeRef life) {return life.entity.value && life.generation;}
inline bool Team(combat::Team team) {return team==combat::Team::BlackOps || team==combat::Team::SeventhWave;}
inline void PutLife(std::span<uint8_t> bytes,size_t at,combat::LifeRef life) {Put(bytes,at,life.entity.value,8);Put(bytes,at+8,life.generation,8);}
inline combat::LifeRef GetLife(std::span<const uint8_t> bytes,size_t at) {return {{Get(bytes,at,8)},Get(bytes,at+8,8)};}
inline bool Pipeline(int value) {return value>=0 && value<=uint8_t(combat::PipelineStatus::Committed);}
inline bool Binding(int value) {return value>=0 && value<=uint8_t(combat::BindingStatus::InvalidTarget);}
inline bool Combat(int value) {return value>=0 && value<=uint8_t(combat::ShotStatus::Killed);}
}
inline std::array<uint8_t,16> EncodeHello() {auto bytes=net::tdm::EncodeHello();bytes[4]=5;bytes[8]=63;return bytes;}
inline bool CompatibleHello(std::span<const uint8_t> bytes) {const auto expected=EncodeHello();return bytes.size()==expected.size()&&std::equal(bytes.begin(),bytes.end(),expected.begin());}
struct Assigned {ParticipantRef owner;combat::LifeRef life;combat::Team team;};
inline std::optional<std::array<uint8_t,42>> EncodeAssigned(const Assigned& value) {
    const auto owner=EncodeParticipant(value.owner);if(!owner||!detail::Life(value.life)||!detail::Team(value.team))return {};
    std::array<uint8_t,42> bytes{};std::copy(owner->begin(),owner->end(),bytes.begin());detail::PutLife(bytes,25,value.life);bytes[41]=uint8_t(value.team);return bytes;
}
inline std::optional<Assigned> DecodeAssigned(std::span<const uint8_t> bytes) {
    if(bytes.size()!=42)return {};const auto owner=DecodeParticipant(bytes.first(25));const auto life=detail::GetLife(bytes,25);const auto team=combat::Team(bytes[41]);
    if(!owner||!detail::Life(life)||!detail::Team(team))return {};return Assigned{*owner,life,team};
}
inline std::optional<std::array<uint8_t,24>> EncodeShot(const combat::ShotIntent& value) {
    if(!detail::Life(value.expected_life)||!value.sequence)return {};std::array<uint8_t,24> bytes{};detail::PutLife(bytes,0,value.expected_life);detail::Put(bytes,16,value.sequence,8);return bytes;
}
inline std::optional<combat::ShotIntent> DecodeShot(std::span<const uint8_t> bytes) {
    if(bytes.size()!=24)return {};combat::ShotIntent value{detail::GetLife(bytes,0),detail::Get(bytes,16,8)};if(!detail::Life(value.expected_life)||!value.sequence)return {};return value;
}
struct Reply {
    uint64_t sequence=0;combat::PipelineStatus status=combat::PipelineStatus::InvalidSequence;
    std::optional<combat::BindingStatus> binding;std::optional<combat::ShotStatus> combat;uint32_t ammo=0;
};
inline bool ValidReply(const Reply& value) {
    if(!detail::Pipeline(int(value.status)) || (value.binding&&!detail::Binding(int(*value.binding))) || (value.combat&&!detail::Combat(int(*value.combat))))return false;
    if(value.status!=combat::PipelineStatus::Committed)return !value.binding&&!value.combat;
    return value.binding && (!value.combat||*value.binding==combat::BindingStatus::Resolved);
}
inline std::optional<std::array<uint8_t,15>> EncodeReply(const Reply& value) {
    if(!ValidReply(value))return {};std::array<uint8_t,15> bytes{};detail::Put(bytes,0,value.sequence,8);bytes[8]=uint8_t(value.status);bytes[9]=value.binding?uint8_t(*value.binding):255;bytes[10]=value.combat?uint8_t(*value.combat):255;detail::Put(bytes,11,value.ammo,4);return bytes;
}
inline std::optional<Reply> DecodeReply(std::span<const uint8_t> bytes) {
    if(bytes.size()!=15 || !detail::Pipeline(bytes[8]) || (bytes[9]!=255&&!detail::Binding(bytes[9])) || (bytes[10]!=255&&!detail::Combat(bytes[10])))return {};
    Reply value;value.sequence=detail::Get(bytes,0,8);value.status=combat::PipelineStatus(bytes[8]);value.ammo=uint32_t(detail::Get(bytes,11,4));if(bytes[9]!=255)value.binding=combat::BindingStatus(bytes[9]);if(bytes[10]!=255)value.combat=combat::ShotStatus(bytes[10]);return ValidReply(value)?std::optional{value}:std::nullopt;
}
struct SnapshotEntry {
    ParticipantRef owner;combat::LifeRef life;combat::Team team;float health=0;uint32_t ammo=0;
    bool has_pose=false;std::array<float,3> origin{},direction{};
};
struct SnapshotState {
    ServerRunId run;uint64_t map_epoch=1,revision=1;std::array<std::optional<SnapshotEntry>,8> entries{};
};
inline bool ValidEntry(const SnapshotEntry& entry,const ServerRunId& run) {
    if(!entry.owner.Valid()||entry.owner.run!=run||!detail::Life(entry.life)||!detail::Team(entry.team)||!std::isfinite(entry.health)||entry.health<0)return false;
    float norm=0;
    for(size_t i=0;i<3;++i) {
        if(!std::isfinite(entry.origin[i])||!std::isfinite(entry.direction[i]))return false;
        if(!entry.has_pose&&(entry.origin[i]!=0||entry.direction[i]!=0))return false;
        norm+=entry.direction[i]*entry.direction[i];
    }return !entry.has_pose||(std::isfinite(norm)&&std::fabs(norm-1)<=.001f);
}
inline std::optional<std::array<uint8_t,505>> EncodeSnapshot(const SnapshotState& state) {
    if(!state.run.Valid()||!state.map_epoch||!state.revision)return {};
    std::array<const SnapshotEntry*,8> sorted{};size_t count=0;
    for(const auto& entry:state.entries)if(entry) {
        if(!ValidEntry(*entry,state.run)||sorted[entry->owner.slot])return {};sorted[entry->owner.slot]=&*entry;++count;
    }
    std::array<uint8_t,505> bytes{};std::copy(state.run.bytes.begin(),state.run.bytes.end(),bytes.begin());detail::Put(bytes,16,state.map_epoch,8);detail::Put(bytes,24,state.revision,8);bytes[32]=uint8_t(count);
    size_t at=33;
    for(const auto* entry:sorted)if(entry) {
        bytes[at]=entry->owner.slot;detail::Put(bytes,at+1,entry->owner.connection,8);detail::PutLife(bytes,at+9,entry->life);bytes[at+25]=uint8_t(entry->team);detail::Float(bytes,at+26,entry->health);detail::Put(bytes,at+30,entry->ammo,4);
        for(size_t i=0;i<3;++i){detail::Float(bytes,at+34+i*4,entry->origin[i]);detail::Float(bytes,at+46+i*4,entry->direction[i]);}bytes[at+58]=entry->has_pose?1:0;at+=59;
    }
    return bytes;
}
inline std::optional<SnapshotState> DecodeSnapshot(std::span<const uint8_t> bytes) {
    if(bytes.size()!=505||bytes[32]>8)return {};SnapshotState state;std::copy_n(bytes.begin(),16,state.run.bytes.begin());state.map_epoch=detail::Get(bytes,16,8);state.revision=detail::Get(bytes,24,8);
    if(!state.run.Valid()||!state.map_epoch||!state.revision)return {};size_t at=33;int previous=-1;
    for(unsigned n=0;n<bytes[32];++n) {
        const uint8_t slot=bytes[at];if(slot>=8||int(slot)<=previous||bytes[at+58]>1)return {};previous=slot;
        SnapshotEntry entry;entry.owner={state.run,detail::Get(bytes,at+1,8),slot};entry.life=detail::GetLife(bytes,at+9);entry.team=combat::Team(bytes[at+25]);entry.health=detail::Float(bytes,at+26);entry.ammo=uint32_t(detail::Get(bytes,at+30,4));entry.has_pose=bytes[at+58]!=0;
        for(size_t i=0;i<3;++i){entry.origin[i]=detail::Float(bytes,at+34+i*4);entry.direction[i]=detail::Float(bytes,at+46+i*4);}if(!ValidEntry(entry,state.run))return {};state.entries[slot]=entry;at+=59;
    }
    if(std::any_of(bytes.begin()+at,bytes.end(),[](uint8_t value){return value!=0;}))return {};return state;
}
inline std::array<uint8_t,8> EncodeNonce(uint64_t value) {std::array<uint8_t,8> bytes{};detail::Put(bytes,0,value,8);return bytes;}
inline std::optional<uint64_t> DecodeNonce(std::span<const uint8_t> bytes) {if(bytes.size()!=8)return {};return detail::Get(bytes,0,8);}
} // namespace net::tdm::gameplay
