#pragma once
#include <cstdint>
#include <cstring>
#include <span>

namespace game::coop {
// Standalone guns.bin: header points to a texture and a model dictionary.
// Entries contain keys and offsets relative to their dictionary root.
inline bool ValidWeaponBank(std::span<const uint8_t> bytes) {
    auto word=[&](size_t at){uint32_t value;std::memcpy(&value,bytes.data()+at,4);return value;};
    if(bytes.size()<128||bytes.size()>4*1024*1024)return false;
    for(size_t header:{size_t(0),size_t(4)}){
        const size_t root=word(header);
        if(root<128||root>bytes.size()-128||root%128)return false;
        const uint32_t count=word(root+8),table=word(root+12);
        if(!count||count>128||table<16||table>bytes.size()-root||count>(bytes.size()-root-table)/16)return false;
        for(uint32_t i=0;i<count;++i){
            const size_t item=root+table+i*16;
            const uint32_t object=word(item+8);
            if(!(word(item)|word(item+4))||object<16||object>bytes.size()-root-128)return false;
        }
    }
    return true;
}
} // namespace game::coop
