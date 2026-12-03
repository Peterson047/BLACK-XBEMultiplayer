#!/usr/bin/env bash
# server/stop.sh   stops the dedicated server started by server/run.sh
set -uo pipefail
PIDFILE="$(dirname "$0")/logs/server.pid"
[[ -f "$PIDFILE" ]] || { echo "no server.pid: nothing to stop" >&2; exit 0; }
pid="$(cat "$PIDFILE")"
if kill -0 "$pid" 2>/dev/null; then
    kill "$pid"
    for _ in $(seq 1 20); do kill -0 "$pid" 2>/dev/null || break; sleep 0.25; done
    kill -0 "$pid" 2>/dev/null && kill -9 "$pid"
    echo "server stopped (pid $pid)"
fi
rm -f "$PIDFILE"
