#!/usr/bin/env bash
# Launch the experimental Veblensk PvP build with ordinary player input.
set -euo pipefail
cd "$(dirname "$0")/.."
BIN="$PWD/out/build/release/BLACK"
if [[ ! -x "$BIN" ]]; then
    echo "Build first: cmake --build out/build/release -j 4" >&2
    exit 1
fi
python3 tools/prepare_pvp_weapons.py

# Diagnostic input/camera from a previous shell must not play for the user.
unset BLACK_COOP_TEST_TRIGGER BLACK_COOP_TEST_SHOT BLACK_COOP_TEST_STICK BLACK_COOP_WARP BLACK_COOP_WARP2
unset BLACK_PVP_TEST_REMATCH BLACK_PVP_TEST_LOADOUT BLACK_PVP_PROBE_WEAPONS
unset BLACK_COOP_LOOK_AT_PARTNER BLACK_COOP_LOOK_AT BLACK_COOP_LOOK_AT_POINT BLACK_COOP_TEST_DIE BLACK_COOP_TEST_LIFE
case "${1:-}" in
    host)
        export BLACK_PVP_ARENA=1
        exec "$BIN" --coop --host "${2:-15099}" --name PvpHost
        ;;
    join)
        unset BLACK_PVP_ARENA
        exec "$BIN" --coop --connect "${2:-127.0.0.1}:${3:-15099}" --name PvpGuest
        ;;
    *)
        echo "Usage: $0 host [port] | join [host-address] [port]"
        exit 2
        ;;
esac
