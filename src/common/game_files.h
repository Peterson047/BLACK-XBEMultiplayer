#pragma once

#include <filesystem>

namespace app {

// If `assets` has the player's own retail disc (an .iso) but the TDM multiplayer package built
// from it (assets/levels/level_mp00, assets/pvp_audio) is missing or incomplete, runs the same
// tools/extract_mp_map.py + tools/prepare_pvp_weapons.py that windows/setup.bat runs by hand, so
// players don't have to find and run that script themselves. A no-op when the package is already
// there, no Python interpreter is found on PATH, or this isn't a packaged build (no tools/ folder
// beside assets/, as in a developer checkout).
void EnsureMultiplayerAssets(const std::filesystem::path& assets);

}  // namespace app
