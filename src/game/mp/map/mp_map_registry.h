#pragma once

#include "mp_map_def.h"
#include <memory>
#include <atomic>
#include <vector>

namespace game::mp::map {

// Registry of known maps and which one is active, same pattern as
// game::mp::ModeManager for modes (mp_mode_manager.h). Adding a map is
// registering a new MapDef here; nothing that reads the active map needs to
// change.
class MapRegistry {
public:
    static MapRegistry& Get();

    void Init();
    void RegisterMap(const MapDef& map);
    const MapDef* Find(uint8_t id) const;
    bool SetActiveMap(uint8_t id);
    const MapDef* ActiveMap() const;

private:
    MapRegistry();
    std::vector<std::unique_ptr<MapDef>> maps_;
    std::atomic<const MapDef*> active_map_{nullptr};
};

// Global shorthand accessor, same spirit as game::mp::ActiveMode().
inline const MapDef* ActiveMap() {
    return MapRegistry::Get().ActiveMap();
}

} // namespace game::mp::map
