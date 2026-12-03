#pragma once
#include <bit>
#include <cmath>
#include <span>
#include "net/tdm/handshake.h"
#include "net/tdm/combat_authority.h"

namespace net::tdm::motion {
inline constexpr uint32_t kCrouch=1,kAim=2,kJump=4,kFlags=7;
inline constexpr float kPi=3.14159265358979323846f;
struct Input {
    combat::LifeRef expected_life;
    uint64_t sequence=0;
    std::array<float,2> axes{};
    float yaw=0,pitch=0;
    uint32_t flags=0;
};
struct RootEntry {
    ParticipantRef owner;
    combat::LifeRef life;
    std::array<float,3> position{};
    float yaw=0,pitch=0;
    uint32_t flags=0;
};
struct RootState {
    ServerRunId run;
    uint64_t map_epoch=1,revision=1;
    std::array<std::optional<RootEntry>,kClientCapacity> entries{};
};
namespace detail {
inline void Put(std::span<uint8_t> bytes,size_t at,uint64_t value,unsigned count){for(unsigned i=0;i<count;++i)bytes[at+i]=uint8_t(value>>(8*i));}
inline uint64_t Get(std::span<const uint8_t> bytes,size_t at,unsigned count){uint64_t value=0;for(unsigned i=0;i<count;++i)value|=uint64_t(bytes[at+i])<<(8*i);return value;}
inline void Float(std::span<uint8_t> bytes,size_t at,float value){Put(bytes,at,std::bit_cast<uint32_t>(value),4);}
inline float Float(std::span<const uint8_t> bytes,size_t at){return std::bit_cast<float>(uint32_t(Get(bytes,at,4)));}
inline bool Life(combat::LifeRef life){return life.entity.value&&life.generation;}
inline void PutLife(std::span<uint8_t> bytes,size_t at,combat::LifeRef life){Put(bytes,at,life.entity.value,8);Put(bytes,at+8,life.generation,8);}
inline combat::LifeRef GetLife(std::span<const uint8_t> bytes,size_t at){return {{Get(bytes,at,8)},Get(bytes,at+8,8)};}
inline bool Angles(float yaw,float pitch){return std::isfinite(yaw)&&std::isfinite(pitch)&&yaw>=-kPi&&yaw<=kPi&&pitch>=-kPi/2&&pitch<=kPi/2;}
inline bool Valid(const Input& value){
    if(!Life(value.expected_life)||!value.sequence||!Angles(value.yaw,value.pitch)||(value.flags&~kFlags))return false;
    float norm=0;for(float axis:value.axes){if(!std::isfinite(axis))return false;norm+=axis*axis;}
    // Match the accepted direction tolerance used by the existing pose codecs:
    // squared norm is bounded, with no normalization of client input here.
    return std::isfinite(norm)&&norm<=1.001f;
}
inline bool Valid(const RootEntry& entry,const ServerRunId& run){
    if(!entry.owner.Valid()||entry.owner.run!=run||!Life(entry.life)||!Angles(entry.yaw,entry.pitch)||(entry.flags&~kFlags))return false;
    for(float value:entry.position)if(!std::isfinite(value))return false;
    return true;
}
}
inline std::optional<std::array<uint8_t,44>> EncodeInput(const Input& value){
    if(!detail::Valid(value))return {};
    std::array<uint8_t,44> bytes{};detail::PutLife(bytes,0,value.expected_life);detail::Put(bytes,16,value.sequence,8);
    for(size_t i=0;i<2;++i)detail::Float(bytes,24+i*4,value.axes[i]);
    detail::Float(bytes,32,value.yaw);detail::Float(bytes,36,value.pitch);detail::Put(bytes,40,value.flags,4);return bytes;
}
inline std::optional<Input> DecodeInput(std::span<const uint8_t> bytes){
    if(bytes.size()!=44)return {};
    Input value;value.expected_life=detail::GetLife(bytes,0);value.sequence=detail::Get(bytes,16,8);
    for(size_t i=0;i<2;++i)value.axes[i]=detail::Float(bytes,24+i*4);
    value.yaw=detail::Float(bytes,32);value.pitch=detail::Float(bytes,36);value.flags=uint32_t(detail::Get(bytes,40,4));
    return detail::Valid(value)?std::optional{value}:std::nullopt;
}
inline std::optional<std::array<uint8_t,553>> EncodeRootState(const RootState& state){
    if(!state.run.Valid()||!state.map_epoch||!state.revision)return {};
    std::array<const RootEntry*,kClientCapacity> sorted{};size_t count=0;
    for(const auto& entry:state.entries)if(entry){
        if(!detail::Valid(*entry,state.run)||sorted[entry->owner.slot])return {};
        sorted[entry->owner.slot]=&*entry;++count;
    }
    std::array<uint8_t,553> bytes{};std::copy(state.run.bytes.begin(),state.run.bytes.end(),bytes.begin());
    detail::Put(bytes,16,state.map_epoch,8);detail::Put(bytes,24,state.revision,8);bytes[32]=uint8_t(count);
    size_t at=33;
    for(const auto* entry:sorted)if(entry){
        const auto owner=EncodeParticipant(entry->owner);
        std::copy(owner->begin(),owner->end(),bytes.begin()+at);detail::PutLife(bytes,at+25,entry->life);
        for(size_t i=0;i<3;++i)detail::Float(bytes,at+41+i*4,entry->position[i]);
        detail::Float(bytes,at+53,entry->yaw);detail::Float(bytes,at+57,entry->pitch);detail::Put(bytes,at+61,entry->flags,4);at+=65;
    }
    return bytes;
}
inline std::optional<RootState> DecodeRootState(std::span<const uint8_t> bytes){
    if(bytes.size()!=553||bytes[32]>kClientCapacity)return {};
    RootState state;std::copy_n(bytes.begin(),16,state.run.bytes.begin());state.map_epoch=detail::Get(bytes,16,8);state.revision=detail::Get(bytes,24,8);
    if(!state.run.Valid()||!state.map_epoch||!state.revision)return {};
    size_t at=33;int previous=-1;
    for(unsigned index=0;index<bytes[32];++index){
        const auto owner=DecodeParticipant(bytes.subspan(at,25));
        if(!owner||int(owner->slot)<=previous)return {};
        previous=owner->slot;RootEntry entry;entry.owner=*owner;entry.life=detail::GetLife(bytes,at+25);
        for(size_t i=0;i<3;++i)entry.position[i]=detail::Float(bytes,at+41+i*4);
        entry.yaw=detail::Float(bytes,at+53);entry.pitch=detail::Float(bytes,at+57);entry.flags=uint32_t(detail::Get(bytes,at+61,4));
        if(!detail::Valid(entry,state.run))return {};
        state.entries[owner->slot]=entry;at+=65;
    }
    if(std::any_of(bytes.begin()+at,bytes.end(),[](uint8_t value){return value!=0;}))return {};
    return state;
}
} // namespace net::tdm::motion
