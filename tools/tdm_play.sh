#!/usr/bin/env bash
# tools/tdm_play.sh
# Launch BLACK Team Deathmatch (TDM) using native PvP mechanics, animations, physics and audio.
#
# Usage:
#   tools/tdm_play.sh [port]
#
# Launches two game windows:
#   - Left window:  Host (Black Ops - street base)
#   - Right window: Guest (Seventh Wave - bank base)
set -uo pipefail

cd "$(dirname "$0")/.."
ROOT="$PWD"

# Find binary: $COOP_BIN, else the first build that exists
BIN="${COOP_BIN:-}"
if [[ -z "$BIN" ]]; then
    for candidate in out/build/release/BLACK build/BLACK out/build/debug/BLACK; do
        if [[ -x "$candidate" ]]; then BIN="$candidate"; break; fi
    done
fi
if [[ -z "$BIN" || ! -x "$BIN" ]]; then
    echo "Error: Game binary not found (set COOP_BIN or build with: ./build.sh)" >&2
    exit 1
fi

# 1. Prepare weapon models and 3D spatial audio banks
echo "== Preparing TDM weapon models and spatial audio banks =="
python3 tools/prepare_pvp_weapons.py || exit 1
python3 tools/prepare_pvp_audio.py || exit 1

PORT="${1:-15161}"
RUN_DIR="$(mktemp -d /tmp/tdm-window-XXXXXX)"
KEEP="out/tdm-sessions/$(date +%Y%m%d-%H%M%S)-$$"
mkdir -p "$KEEP"

echo ""
echo "=========================================================="
echo "           BLACK - Team Deathmatch Play Session            "
echo "=========================================================="
echo "Port:          $PORT"
echo "Log directory: $KEEP"
echo ""
echo "Launching:"
echo "   - Host (Left Window):   Team Black Ops (Street Base)"
echo "   - Guest (Right Window):  Team Seventh Wave (Bank Base)"
echo ""
echo "Controls:"
echo "   - Movement: WASD"
echo "   - Jump: Space bar (CS:GO feel, duck jump)"
echo "   - Crouch: C or Left Ctrl"
echo "   - Look & Aim: Mouse (Left Click: Fire, Right Click: Aim)"
echo "   - Armory / Buy Menu: B to choose weapons"
echo "   - Scoreboard: TAB (hold to view teams, scores, K/D, and status)"
echo "   - Rematch: F6 (ready up at end of match)"
echo "   - Killfeed & Damage: CS2 style with hit markers and 3D spatial audio"
echo ""
echo "Close any game window or press Ctrl+C to stop both instances."
echo "=========================================================="

cleanup() {
    echo ""
    echo "== Shutting down TDM session =="
    for pid in "${HOST_PID:-}" "${GUEST_PID:-}"; do
        if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
            kill -TERM -- "-$pid" 2>/dev/null || kill -TERM "$pid" 2>/dev/null || true
        fi
    done
    sleep 1
    for pid in "${HOST_PID:-}" "${GUEST_PID:-}"; do
        if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
            kill -KILL -- "-$pid" 2>/dev/null || kill -KILL "$pid" 2>/dev/null || true
        fi
    done
    wait 2>/dev/null || true
    if [[ -f "$RUN_DIR/host.out" ]]; then cp "$RUN_DIR/host.out" "$KEEP/" || true; fi
    if [[ -f "$RUN_DIR/guest.out" ]]; then cp "$RUN_DIR/guest.out" "$KEEP/" || true; fi
    rm -rf "$RUN_DIR"
    echo "Logs saved in: $KEEP"
    echo "TDM session terminated."
}

trap cleanup EXIT
trap 'exit 130' INT TERM

# Clear test diagnostic variables that interfere with gameplay
for var in ${!BLACK_COOP_TEST_@} ${!BLACK_PVP_TEST_@} ${!BLACK_TDM_TEST_@}; do
    unset "$var"
done
unset BLACK_COOP_WARP BLACK_COOP_WARP2 BLACK_COOP_WARP_FRAME
unset BLACK_COOP_LOOK_AT_PARTNER BLACK_COOP_LOOK_AT BLACK_COOP_LOOK_AT_POINT
unset BLACK_COOP_GUEST_SIM BLACK_COOP_BODY_PHYSICS BLACK_PVP_TEST_REMATCH BLACK_PVP_TEST_LOADOUT BLACK_PVP_TEST_EQUIP BLACK_PVP_PROBE_WEAPONS

# Start Host (Left Window)
setsid env BLACK_TDM_MODE=1 BLACK_COOP_WINDOW_SLOT=1 "$BIN" --coop --host "$PORT" --name BlackOps_Host >"$RUN_DIR/host.out" 2>&1 &
HOST_PID=$!

sleep 3

# Start Guest (Right Window)
setsid env BLACK_TDM_MODE=0 BLACK_COOP_WINDOW_SLOT=2 "$BIN" --coop --connect "127.0.0.1:$PORT" --name SeventhWave_Guest >"$RUN_DIR/guest.out" 2>&1 &
GUEST_PID=$!

# Monitor instances until one exits or Ctrl+C
while kill -0 "$HOST_PID" 2>/dev/null && kill -0 "$GUEST_PID" 2>/dev/null; do
    sleep 1
done
