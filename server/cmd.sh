#!/usr/bin/env bash
# server/cmd.sh <command...>
# Sends one command to the running dedicated server's console and prints its
# answer from the log. `server/cmd.sh help` lists the commands.
#
#   server/cmd.sh status
#   server/cmd.sh say Restart in 5 minutes
#   server/cmd.sh kick 3
set -euo pipefail

cd "$(dirname "$0")/.."
LOGS="$PWD/server/logs"
FIFO="$LOGS/console.fifo"
[[ $# -gt 0 ]] || { echo "usage: server/cmd.sh <command...> (server/cmd.sh help)" >&2; exit 2; }
[[ -p "$FIFO" ]] || { echo "no console at $FIFO: is the server running (server/run.sh)?" >&2; exit 1; }
LOG="$(ls -t "$LOGS"/server-*.log 2>/dev/null | head -1)"
[[ -n "$LOG" ]] || { echo "no server log in $LOGS" >&2; exit 1; }

before=$(wc -l <"$LOG")
# a FIFO with no reader blocks the writer: give up after two seconds
timeout 2 bash -c 'printf "%s\n" "$1" >"$2"' _ "$*" "$FIFO" || { echo "the server is not reading its console" >&2; exit 1; }
sleep 0.5
tail -n +"$((before + 1))" "$LOG" | grep -o 'console: .*' | sed 's/^console: //' || true
