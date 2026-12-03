#!/usr/bin/env bash
# server/metrics.sh   appends one sample to server/logs/metrics-YYYYMMDD.csv
# Run once a minute (black-metrics.timer): the game process's CPU and memory,
# the machine's load and free memory, the network totals, and the player count
# of the server's latest stats line.
set -uo pipefail

cd "$(dirname "$0")/.."
LOGS="server/logs"
mkdir -p "$LOGS"
CSV="$LOGS/metrics-$(date -u +%Y%m%d).csv"
[[ -f "$CSV" ]] || echo "time_utc,game_pid,game_cpu_pct,game_rss_mb,load1,mem_available_mb,net_rx_bytes,net_tx_bytes,players" >"$CSV"

pid="$(cat "$LOGS/server.pid" 2>/dev/null || true)"
[[ -n "$pid" ]] && ! kill -0 "$pid" 2>/dev/null && pid=""
# run.sh records its own shell in the foreground mode: the game is its child
if [[ -n "$pid" ]]; then
    child="$(pgrep -P "$pid" -x BLACK | head -1 || true)"
    [[ -n "$child" ]] && pid="$child"
fi
cpu="" rss=""
if [[ -n "$pid" ]]; then
    # over one second, not ps's average since the start
    cpu="$(top -b -n 2 -d 1 -p "$pid" | awk -v p="$pid" '$1 == p {v = $9} END {print v}')"
    rss="$(awk '/^VmRSS:/ {printf "%.0f", $2 / 1024}' "/proc/$pid/status" 2>/dev/null)"
fi
load1="$(cut -d' ' -f1 /proc/loadavg)"
mem="$(awk '/^MemAvailable:/ {printf "%.0f", $2 / 1024}' /proc/meminfo)"
iface="$(ip route show default 2>/dev/null | awk '{print $5; exit}')"
rx="$(cat "/sys/class/net/$iface/statistics/rx_bytes" 2>/dev/null)"
tx="$(cat "/sys/class/net/$iface/statistics/tx_bytes" 2>/dev/null)"
latest="$(ls -t "$LOGS"/server-*.log 2>/dev/null | head -1)"
players=""
[[ -n "$latest" ]] && players="$(grep -oE 'NetworkManager: stats players=[0-9]+' "$latest" | tail -1 | grep -oE '[0-9]+$')"

echo "$(date -u +%Y-%m-%dT%H:%M:%SZ),${pid},${cpu},${rss},${load1},${mem},${rx},${tx},${players}" >>"$CSV"
