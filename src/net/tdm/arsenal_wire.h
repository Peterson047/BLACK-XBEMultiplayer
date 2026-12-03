#pragma once
#include "net/tdm/gameplay_wire.h"
#include "net/tdm/arsenal.h"
namespace net::tdm::arsenal_wire {
enum class Action:uint8_t {Select,Reload,Fire,Melee,Throw};
struct Request {combat::LifeRef life;uint64_t sequence=0;Action action=Action::Fire;uint32_t weapon=0;};
inline std::optional<std::array<uint8_t,29>> EncodeRequest(const Request& value){
    if(!gameplay::detail::Life(value.life)||!value.sequence||int(value.action)>int(Action::Throw))return {};
    if(value.action==Action::Select?(!arsenal::FindIdentity(value.weapon)||value.weapon==7||value.weapon==8):value.weapon!=0)return {};
    std::array<uint8_t,29> bytes{};gameplay::detail::PutLife(bytes,0,value.life);
    gameplay::detail::Put(bytes,16,value.sequence,8);bytes[24]=uint8_t(value.action);gameplay::detail::Put(bytes,25,value.weapon,4);return bytes;
}
inline std::optional<Request> DecodeRequest(std::span<const uint8_t> bytes){
    if(bytes.size()!=29)return {};
    Request value{gameplay::detail::GetLife(bytes,0),gameplay::detail::Get(bytes,16,8),Action(bytes[24]),uint32_t(gameplay::detail::Get(bytes,25,4))};
    return EncodeRequest(value)?std::optional{value}:std::nullopt;
}
struct Inventory {
    combat::LifeRef life;
    uint32_t weapon=0,magazine=0,reserve=0,grenades=0,reload_remaining_ms=0,selection_remaining_ms=0;
    uint64_t last_sequence=0;
};
struct Reply {uint64_t sequence=0;arsenal::Status status=arsenal::Status::InvalidOwner;std::optional<Inventory> inventory;};
inline std::optional<std::array<uint8_t,58>> EncodeReply(const Reply& value){
    if(int(value.status)<0||int(value.status)>int(arsenal::Status::RuleBlocked))return {};
    std::array<uint8_t,58> bytes{};gameplay::detail::Put(bytes,0,value.sequence,8);bytes[8]=uint8_t(value.status);
    if(value.inventory){const auto& item=*value.inventory;
        if(!gameplay::detail::Life(item.life)||(item.weapon&&!arsenal::FindIdentity(item.weapon))||item.weapon==7||item.weapon==8||
           item.magazine>1000||item.reserve>1000000||item.grenades>32||item.reload_remaining_ms>60000||item.selection_remaining_ms>30000)return {};
        bytes[9]=1;gameplay::detail::PutLife(bytes,10,item.life);
        const uint32_t fields[]={item.weapon,item.magazine,item.reserve,item.grenades,item.reload_remaining_ms,item.selection_remaining_ms};
        for(size_t i=0;i<6;++i)gameplay::detail::Put(bytes,26+i*4,fields[i],4);
        gameplay::detail::Put(bytes,50,item.last_sequence,8);
    }return bytes;
}
inline std::optional<Reply> DecodeReply(std::span<const uint8_t> bytes){
    if(bytes.size()!=58||bytes[9]>1)return {};
    Reply value{gameplay::detail::Get(bytes,0,8),arsenal::Status(bytes[8]),{}};
    if(bytes[9]){Inventory item;item.life=gameplay::detail::GetLife(bytes,10);
        item.weapon=uint32_t(gameplay::detail::Get(bytes,26,4));item.magazine=uint32_t(gameplay::detail::Get(bytes,30,4));
        item.reserve=uint32_t(gameplay::detail::Get(bytes,34,4));item.grenades=uint32_t(gameplay::detail::Get(bytes,38,4));
        item.reload_remaining_ms=uint32_t(gameplay::detail::Get(bytes,42,4));item.selection_remaining_ms=uint32_t(gameplay::detail::Get(bytes,46,4));
        item.last_sequence=gameplay::detail::Get(bytes,50,8);value.inventory=item;
    }else for(size_t i=10;i<bytes.size();++i)if(bytes[i])return {};
    return EncodeReply(value)?std::optional{value}:std::nullopt;
}
inline Inventory FromInventory(const arsenal::Inventory& value,uint64_t now){
    return {value.life,value.weapon,value.magazine,value.reserve,value.grenades,
        uint32_t(value.reload_at>now?value.reload_at-now:0),
        uint32_t(value.selection_open&&value.selection_until>now?value.selection_until-now:0),value.last_sequence};
}
}
