#!/usr/bin/env bash
# PvP with two desktop windows: host on the left, guest on the right.
# Kept at the historical coop_window.sh path for the existing workflow.
#
# Usage: tools/coop_window.sh [seconds] [port]
# Default: run until either window closes or Ctrl+C. Keyboard/mouse control
# the focused window. Both instances use ordinary player input.
# COOP_BIN, COOP_NO_BUILD and COOP_BUILD_JOBS retain their existing meanings.
# BLACK_PVP_SEED may be set to reproduce the host's spawn selection.
# PVP=0 opens plain co-op instead, and keeps BLACK_COOP_WARP (x,y,z) so a
# place can be compared between the two modes.
# Build incrementally before opening the windows.
set -uo pipefail

cd "$(dirname "$0")/.."

DURATION="${1:-0}"
PVP="${PVP:-1}"
PORT="${2:-15161}"
# COOP_BIN plays another binary (a copy kept apart while the build changes);
# it is never rebuilt.
BIN="${COOP_BIN:-out/build/release/BLACK}"

# COOP_NO_BUILD=1 plays the binary as it is: the last build that linked, while
# the sources are in the middle of a change.
if [[ "${COOP_NO_BUILD:-0}" != 1 && -z "${COOP_BIN:-}" ]]; then
    if [[ ! -f out/build/release/build.ninja ]]; then
        cmake --preset release || exit 1
    fi
    cmake --build out/build/release --parallel "${COOP_BUILD_JOBS:-4}" || exit 1
fi

if [[ ! -x "$BIN" ]]; then
    echo "game binary is missing or not executable: $BIN" >&2
    exit 1
fi

if [[ "$PVP" == 1 ]]; then
    python3 tools/prepare_pvp_weapons.py || exit 1
fi

# A shell used for automated captures must not aim, shoot, warp or move for
# a person playing. The guest learns PvP from the host's room announcement.
for diagnostic in ${!BLACK_COOP_TEST_@}; do
    unset "$diagnostic"
done
if [[ "$PVP" == 1 ]]; then
    unset BLACK_COOP_WARP BLACK_COOP_WARP2 BLACK_COOP_WARP_FRAME
fi
unset BLACK_COOP_LOOK_AT_PARTNER BLACK_COOP_LOOK_AT BLACK_COOP_LOOK_AT_POINT
unset BLACK_COOP_GUEST_SIM BLACK_COOP_BODY_PHYSICS BLACK_PVP_TEST_REMATCH BLACK_PVP_TEST_LOADOUT BLACK_PVP_TEST_EQUIP BLACK_PVP_PROBE_WEAPONS
export BLACK_COOP_TRACE_INPUT="${BLACK_COOP_TRACE_INPUT:-0}"
export BLACK_COOP_AI_PROBE="${BLACK_COOP_AI_PROBE:-0}"

RUN_DIR="$(mktemp -d /tmp/pvp-window-XXXXXX)"
KEEP="out/pvp-sessions/$(date +%Y%m%d-%H%M%S)-$$"
echo "the logs are in $RUN_DIR"
if [[ "$PVP" == 1 ]]; then MODE=PvP; else MODE=co-op; fi
echo "$MODE: host on port $PORT (left); guest joins it (right)"
echo "keyboard and mouse control the focused window"
if [[ "$DURATION" != 0 ]]; then
    echo "the run ends in ${DURATION}s"
else
    echo "close a game window or press Ctrl+C to stop both instances"
fi

cleanup() {
    for pid in "${HOST_PID:-}" "${GUEST_PID:-}"; do
        [[ -n "$pid" ]] && kill -TERM -- "-$pid" 2>/dev/null
    done
    sleep 1
    for pid in "${HOST_PID:-}" "${GUEST_PID:-}"; do
        [[ -n "$pid" ]] && kill -KILL -- "-$pid" 2>/dev/null
    done
    wait 2>/dev/null
    # Preserve captures on Ctrl+C too, even when the summary is interrupted.
    if mkdir -p "$KEEP"; then
        for side in host guest; do
            if [[ -f "$RUN_DIR/$side.out" ]]; then
                cp "$RUN_DIR/$side.out" "$KEEP/" || echo "could not preserve $side log" >&2
            fi
        done
        echo "logs kept in $KEEP"
    fi
}
trap cleanup EXIT
trap 'exit 130' INT TERM

setsid env BLACK_PVP_ARENA="$PVP" BLACK_COOP_WINDOW_SLOT=1 "$BIN" --coop --host "$PORT" --name PvpHost >"$RUN_DIR/host.out" 2>&1 &
HOST_PID=$!
sleep 3
setsid env BLACK_PVP_ARENA=0 BLACK_COOP_WINDOW_SLOT=2 "$BIN" --coop --connect "127.0.0.1:$PORT" --name PvpGuest >"$RUN_DIR/guest.out" 2>&1 &
GUEST_PID=$!

if [[ "$DURATION" != 0 ]]; then
    sleep "$DURATION"
else
    while kill -0 "$HOST_PID" 2>/dev/null && kill -0 "$GUEST_PID" 2>/dev/null; do
        sleep 1
    done
fi
cleanup
trap - EXIT

# Keep the attributed logs before printing the interactive session report.
# A short manual session may contain no shots or kills, so do not run the
# strict automated PvP gate here.
if [[ "$PVP" != 1 ]]; then
    echo
    echo "the logs are in $RUN_DIR and kept in $KEEP"
    exit 0
fi
echo
echo "-- PvP session --"
python3 - "$KEEP" <<'PYREPORT'
import re
import sys
from pathlib import Path
root = Path(sys.argv[1])
host_path = root / "host.out"
if not host_path.exists():
    sys.exit("Host log unavailable; inspect the captured output.")
host = host_path.read_text(errors="replace")
matches = re.findall(r"pvp: match side=host id=(\d+) phase=(\d+) reason=(\d+) winner=(\d+) score=(-?\d+),(-?\d+)", host)
if matches:
    ident, phase, reason, winner, a, b = matches[-1]
    print(f"match {ident}: phase={phase}, reason={reason}, winner={winner}, frags host={a} guest={b}")
for player, name in ((0, "host"), (1, "guest")):
    states = re.findall(
        rf"pvp: player id={player} generation=(\d+) hp=([\d.]+) kills=(\d+) deaths=(\d+)", host)
    hits = len(re.findall(rf"pvp: shot shooter={player} .*result=hit", host))
    spawns = re.findall(rf"pvp: spawn result=applied id={player} point=(\d+) generation=(\d+)", host)
    if states:
        generation, hp, kills, deaths = states[-1]
        print(f"{name}: {hp} HP, {kills} K / {deaths} D, {hits} hits, life {generation}")
    else:
        print(f"{name}: PvP player not initialized; check loading/spawn in the log")
    if spawns:
        print("  spawn points: " + ", ".join(point for point, _ in spawns))
for side in ("host", "guest"):
    path = root / f"{side}.out"
    if not path.exists():
        continue
    data = path.read_text(errors="replace")
    samples = re.findall(r"pvp: arena .*npcs=(\d+).*body_live=(\d+)", data)
    if samples:
        npcs, body = samples[-1]
        print(f"{side}: last audit NPCs={npcs}, remote body alive={body}")
    if "Caught signal" in data or "Segmentation fault" in data:
        print(f"{side}: crash recorded; inspect {path}")
PYREPORT
echo
echo "the logs are in $RUN_DIR and kept in $KEEP"
