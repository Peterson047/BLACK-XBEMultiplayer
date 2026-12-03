#!/usr/bin/env bash
# tools/tdm_debug_4p.sh
# Launch 4 BLACK Team Deathmatch (TDM) instances connected to the same server in a 2x2 grid.
#
# Usage:
#   tools/tdm_debug_4p.sh [port]
#
# Grid Layout:
#   - [Top-Left]     Slot 1 (Host):    Team Black Ops   (Street Base)
#   - [Top-Right]    Slot 2 (Guest 1): Team Seventh Wave (Bank Base)
#   - [Bottom-Left]  Slot 3 (Guest 2): Team Black Ops   (Street Base)
#   - [Bottom-Right] Slot 4 (Guest 3): Team Seventh Wave (Bank Base)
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
RUN_DIR="$(mktemp -d /tmp/tdm-4p-XXXXXX)"
KEEP="out/tdm-sessions/4p-$(date +%Y%m%d-%H%M%S)-$$"
mkdir -p "$KEEP"

echo ""
echo "=========================================================="
echo "         BLACK - TDM 4-Player Local Debug Session         "
echo "=========================================================="
echo "Port:          $PORT"
echo "Log directory: $KEEP"
echo ""
echo "Tiled 2x2 Grid (4 Instances):"
echo "   - Slot 1 [Top-Left]:     Host    -> BlackOps_Alpha    (Team Black Ops)"
echo "   - Slot 2 [Top-Right]:    Guest 1 -> SeventhWave_Bravo (Team Seventh Wave)"
echo "   - Slot 3 [Bottom-Left]:  Guest 2 -> BlackOps_Charlie  (Team Black Ops)"
echo "   - Slot 4 [Bottom-Right]: Guest 3 -> SeventhWave_Delta  (Team Seventh Wave)"
echo ""
echo "Features Active:"
echo "   - 50 Kills Match Limit / 10 Minutes"
echo "   - Dynamic 8-Player TAB Scoreboard (K/D, Ping, HP/Dead)"
echo "   - Faction-based Enemy/Teammate Crosshair Spotting"
echo "   - CS2 Style Killfeed with Faction Colors"
echo "   - Friendly Fire Disabled for Teammates"
echo "   - CS:GO Jump Mechanics (Space: Jump, C: Crouch, B: Armory)"
echo ""
echo "Close any game window or press Ctrl+C to terminate all 4 instances."
echo "=========================================================="

cleanup() {
    echo ""
    echo "== Shutting down 4-player TDM session =="
    for pid in "${PIDS[@]:-}"; do
        if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
            kill -TERM -- "-$pid" 2>/dev/null || kill -TERM "$pid" 2>/dev/null || true
        fi
    done
    sleep 1
    for pid in "${PIDS[@]:-}"; do
        if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
            kill -KILL -- "-$pid" 2>/dev/null || kill -KILL "$pid" 2>/dev/null || true
        fi
    done
    wait 2>/dev/null || true
    for log in "$RUN_DIR"/*.out; do
        if [[ -f "$log" ]]; then cp "$log" "$KEEP/" 2>/dev/null || true; fi
    done
    rm -rf "$RUN_DIR"
    echo "Logs saved in: $KEEP"
    echo "All 4 TDM instances terminated."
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

PIDS=()

# 1. Start Host (Top-Left, Slot 1)
echo "-> Starting Host (Slot 1: BlackOps_Alpha)..."
setsid env BLACK_TDM_MODE=1 BLACK_COOP_4WAY=1 BLACK_COOP_WINDOW_SLOT=1 \
    BLACK_PVP_AUDIO_AUDIT=1 BLACK_AUDIO_SPATIAL_TRACE=1 \
    "$BIN" --coop --host "$PORT" --name "BlackOps_Alpha" >"$RUN_DIR/host.out" 2>&1 &
PIDS+=($!)

echo "Waiting 2s for server initialization..."
sleep 2

# 2. Start Guest 1 (Top-Right, Slot 2)
echo "-> Starting Guest 1 (Slot 2: SeventhWave_Bravo)..."
setsid env BLACK_TDM_MODE=1 BLACK_COOP_4WAY=1 BLACK_COOP_WINDOW_SLOT=2 \
    BLACK_PVP_AUDIO_AUDIT=1 BLACK_AUDIO_SPATIAL_TRACE=1 \
    "$BIN" --coop --connect "127.0.0.1:$PORT" --name "SeventhWave_Bravo" >"$RUN_DIR/guest1.out" 2>&1 &
PIDS+=($!)

sleep 0.5

# 3. Start Guest 2 (Bottom-Left, Slot 3)
echo "-> Starting Guest 2 (Slot 3: BlackOps_Charlie)..."
setsid env BLACK_TDM_MODE=1 BLACK_COOP_4WAY=1 BLACK_COOP_WINDOW_SLOT=3 \
    BLACK_PVP_AUDIO_AUDIT=1 BLACK_AUDIO_SPATIAL_TRACE=1 \
    "$BIN" --coop --connect "127.0.0.1:$PORT" --name "BlackOps_Charlie" >"$RUN_DIR/guest2.out" 2>&1 &
PIDS+=($!)

sleep 0.5

# 4. Start Guest 3 (Bottom-Right, Slot 4)
echo "-> Starting Guest 3 (Slot 4: SeventhWave_Delta)..."
setsid env BLACK_TDM_MODE=1 BLACK_COOP_4WAY=1 BLACK_COOP_WINDOW_SLOT=4 \
    BLACK_PVP_AUDIO_AUDIT=1 BLACK_AUDIO_SPATIAL_TRACE=1 \
    "$BIN" --coop --connect "127.0.0.1:$PORT" --name "SeventhWave_Delta" >"$RUN_DIR/guest3.out" 2>&1 &
PIDS+=($!)

echo ""
echo "All 4 instances running. Monitoring session..."

# Monitor instances: terminate if any exits
while true; do
    for pid in "${PIDS[@]}"; do
        if ! kill -0 "$pid" 2>/dev/null; then
            echo "An instance (PID $pid) exited."
            exit 0
        fi
    done
    sleep 1
done
