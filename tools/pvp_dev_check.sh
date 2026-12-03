#!/usr/bin/env bash
# Focused PvP unit gate. No co-op session/mission/gameplay suite is run.
set -euo pipefail
cd "$(dirname "$0")/.."
check_dir="$(mktemp -d /tmp/pvp-check-XXXXXX)"
trap 'rm -rf "$check_dir"' EXIT
cxx="${CXX:-clang++}"
run() {
    local source="$1"
    shift
    local binary="$check_dir/$(basename "$source" .cpp)"
    "$cxx" -std=c++20 -O1 -Isrc -Isrc/game/mp -Isrc/game/mp/combat -Isrc/game/mp/match -Isrc/game/mp/player -Isrc/game/mp/world -Isdk/runtime -pthread "$source" "$@" sdk/runtime/core/log.cpp -o "$binary"
    "$binary"
}
run tests/test_coop_pvp.cpp
run tests/test_coop_pvp_rig.cpp src/game/mp/player/mp_puppet_anim.cpp
run tests/test_coop_jump.cpp
run tests/test_coop_killfeed.cpp
run tests/test_coop_presentation.cpp
run tests/test_pvp_wire.cpp src/net/coop_protocol.cpp
run tests/test_fps_audio_spatial.cpp
run tests/test_air_momentum.cpp
run tests/test_mp_health_regen.cpp
run tests/test_interface_language.cpp src/common/translations.cpp -DBLACK_WEB_MULTIPLAYER
run tests/test_v06_wave2.cpp src/game/mp/modes/mp_mode_tdm.cpp src/game/mp/map/mp_map_registry.cpp -Isrc/game/mp/modes -Isrc/game/mp/map
echo 'PVP CHECK OK (11 executables)'
