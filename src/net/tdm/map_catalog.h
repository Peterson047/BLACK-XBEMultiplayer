#pragma once
#include <cstdint>

namespace net::tdm {
struct MapInfo { uint8_t id, native_level; const char* name; };
inline constexpr MapInfo kMaps[] = {
    {1, 0, "Veblensk City Street"},
    {2, 5, "Naszran Cemetery"},
};
constexpr const MapInfo* FindMap(unsigned id) {
    for (const auto& map : kMaps) if (map.id == id) return &map;
    return nullptr;
}
constexpr const MapInfo* FindNativeMap(unsigned level) {
    for (const auto& map : kMaps) if (map.native_level == level) return &map;
    return nullptr;
}
constexpr const char* MapName(unsigned id) {
    const auto* map = FindMap(id);
    return map ? map->name : "Unknown map";
}
} // namespace net::tdm
