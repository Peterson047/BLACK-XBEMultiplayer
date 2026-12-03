#!/usr/bin/env bash
# The one unit gate of the multiplayer: the TDM core (ASan/UBSan), the PvP/TDM
# gameplay rules and the pure tests of the puppet, world, replication and
# discovery. No game assets, no game process.
#   bash tools/check.sh          everything (TDM config test needs toml++)
#   bash tools/check.sh core     TDM core without the toml++ dependency
set -euo pipefail
cd "$(dirname "$0")/.."
mode="${1:-all}"
export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}"

echo "== TDM core =="
if [[ "$mode" == all ]] && ! bash tools/tdm_dev_check.sh all; then
    echo "TDM full gate failed (or toml++ missing: set TOML_INCLUDE_DIR, or run 'tools/check.sh core')" >&2
    exit 1
elif [[ "$mode" != all ]]; then
    bash tools/tdm_dev_check.sh core
fi

echo "== PvP/TDM rules =="
bash tools/pvp_dev_check.sh

echo "== pure tests =="
check_dir="$(mktemp -d /tmp/mp-check-XXXXXX)"
trap 'rm -rf "$check_dir"' EXIT
includes=(-Isrc -Isrc/game -Isrc/game/mp/player -Isrc/game/mp/world -Isrc/game/mp/combat
          -Isrc/game/mp/match -Isrc/game/mp/modes -Isrc/game/legacy/campaign -Isrc/net -Isdk/runtime)
run() {
    local source="$1"; shift
    local binary="$check_dir/$(basename "$source" .cpp)"
    "${CXX:-clang++}" -std=c++20 -O1 "${includes[@]}" -pthread "$source" "$@" sdk/runtime/core/log.cpp -o "$binary"
    "$binary"
}
run tests/test_coop_anim.cpp
run tests/test_coop_pose.cpp
run tests/test_coop_world.cpp
run tests/test_coop_combat.cpp
run tests/test_coop_protocol.cpp src/net/coop_protocol.cpp
run tests/test_coop_replication.cpp src/net/coop_replication_wire.cpp
run tests/test_coop_mission.cpp src/game/legacy/campaign/coop_mission_logic.cpp
run tests/test_tdm_discovery.cpp src/net/tdm/discovery.cpp

echo "MULTIPLAYER CHECK OK"
