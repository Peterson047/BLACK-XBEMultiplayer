#!/usr/bin/env bash
# server/run.sh [port] [name]
# Runs the BLACK TDM dedicated server headless on Linux: the host's own slot
# (player 0) is never a player, so every player slot is free for guests.
#
# The dedicated server draws nothing (the null renderer): it runs the game's
# update and the network at a fixed tick (60 Hz, BLACK_SERVER_TICK) with no
# display, X server or Vulkan device.
#
#   SERVER_RENDER=1      the old way, for diagnosis: the real Vulkan renderer,
#                        with Xvfb on SERVER_DISPLAY when there is no DISPLAY and
#                        Mesa's lavapipe drawing on the CPU (7-13 frames a second)
#   BLACK_BIN=path       the game binary (default: out/build/release/BLACK)
#   SERVER_DISPLAY=:N    the Xvfb display when there is no DISPLAY (default :99)
#   SERVER_FOREGROUND=1  stay attached to the terminal (systemd, debugging)
#   SERVER_VERBOSE=1     the session's detailed lines too (BLACK_COOP_VERBOSE):
#                        every room, event and shot, for analysing a match later
set -euo pipefail

cd "$(dirname "$0")/.."
ROOT="$PWD"
PORT="${1:-1508}"
NAME="${2:-BLACK Dedicated}"
BIN="${BLACK_BIN:-out/build/release/BLACK}"
LOGS="$ROOT/server/logs"
PIDFILE="$LOGS/server.pid"

[[ -x "$BIN" ]] || { echo "game binary not found: $BIN (build it with ./build.sh)" >&2; exit 1; }
[[ -f assets/default.xbe ]] || { echo "assets/default.xbe missing: run server/setup.sh first" >&2; exit 1; }
# without the clips the server's hit rig falls back to the bind pose
[[ -f assets/anim/body.bca ]] || echo "warning: assets/anim/body.bca missing; hits are checked against the bind pose" >&2

if [[ -f "$PIDFILE" ]] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
    echo "server already running (pid $(cat "$PIDFILE")); stop it with server/stop.sh" >&2
    exit 1
fi
mkdir -p "$LOGS"

if [[ "${SERVER_RENDER:-0}" == 1 ]]; then
    export BLACK_SERVER_RENDER=1
fi
if [[ "${SERVER_RENDER:-0}" == 1 && -z "${DISPLAY:-}" ]]; then
    export DISPLAY="${SERVER_DISPLAY:-:99}"
    if ! pgrep -f "Xvfb $DISPLAY" >/dev/null; then
        command -v Xvfb >/dev/null || { echo "Xvfb not found (apt install xvfb mesa-vulkan-drivers)" >&2; exit 1; }
        # local only: no X11 over TCP for anyone on the network
        setsid nohup Xvfb "$DISPLAY" -screen 0 1280x720x24 -nolisten tcp >"$LOGS/xvfb.log" 2>&1 </dev/null &
        sleep 1
    fi
fi

[[ "${SERVER_VERBOSE:-0}" == 1 ]] && export BLACK_COOP_VERBOSE=1
# UTC in the name: server/summarize.py dates the lines from it
LOG="$LOGS/server-$(date -u +%Y%m%d-%H%M%S).log"
# In the foreground (systemd) the log is split every SERVER_LOG_MB (default 50)
# into .1, .2... and, in both ways, only the
# newest SERVER_LOG_KEEP files (default 20) stay: a server that ran for days with
# SERVER_VERBOSE filled the disk with one file of millions of lines.
LOG_MB="${SERVER_LOG_MB:-50}"
LOG_KEEP="${SERVER_LOG_KEEP:-20}"
ls -1t "$LOGS"/server-*.log* 2>/dev/null | tail -n +"$((LOG_KEEP + 1))" | xargs -r rm -f --
# echo=1 also copies every line to stdout (the terminal, or systemd's journal)
rotate_log() {
    awk -v base="$LOG" -v max="$((LOG_MB * 1024 * 1024))" -v echo="$1" '
        BEGIN { file = base; part = 0; size = 0 }
        {
            print > file; fflush(file)
            if (echo) { print; fflush() }
            size += length($0) + 1
            if (size >= max) { close(file); part++; file = base "." part; size = 0 }
        }'
}
ARGS=(--tdm --host "$PORT" --dedicated --name "$NAME" --console "$LOGS/console.fifo")
# the settings: name, slots, password, limits, MOTD (server/server.toml.example)
if [[ -f "$ROOT/server/server.toml" ]]; then
    chmod 640 "$ROOT/server/server.toml" 2>/dev/null || true  # it may hold the password: owner and its group only
    ARGS+=(--server-config "$ROOT/server/server.toml")
fi
cd "$(dirname "$BIN")"
if [[ "${SERVER_FOREGROUND:-0}" == 1 ]]; then
    echo $$ >"$PIDFILE"
    trap 'rm -f "$PIDFILE"' EXIT
    "./$(basename "$BIN")" "${ARGS[@]}" 2>&1 | rotate_log 1
    exit "${PIPESTATUS[0]}"
fi
# its own session: closing the terminal (or the WSL shell) that started it
# must not take the server down with it
# (one file here: the split needs the writer that systemd's foreground run has)
setsid nohup "./$(basename "$BIN")" "${ARGS[@]}" >"$LOG" 2>&1 </dev/null &
echo $! >"$PIDFILE"
echo "server started: pid $!, UDP $PORT (game) and the discovery_port of black.toml (1510)"
echo "log: $LOG"
