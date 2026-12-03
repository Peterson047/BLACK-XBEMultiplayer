#!/usr/bin/env bash
# server/maintain-logs.sh   daily (black-logs.timer): compresses the logs of
# finished runs and deletes what is older than SERVER_LOG_DAYS (default 30).
# The log the running server writes is never touched.
set -uo pipefail

cd "$(dirname "$0")/.."
DAYS="${SERVER_LOG_DAYS:-30}"

for dir in server/logs out/build/release/logs; do
    [[ -d "$dir" ]] || continue
    newest="$(ls -t "$dir"/*.log 2>/dev/null | head -1)"
    # a day old and not the newest: the run is over
    find "$dir" -maxdepth 1 -name '*.log' -mtime +0 ! -path "$newest" -exec gzip -9 {} \;
    find "$dir" -maxdepth 1 -name 'metrics-*.csv' -mtime +1 -exec gzip -9 {} \;
    find "$dir" -maxdepth 1 \( -name '*.gz' \) -mtime +"$DAYS" -delete
done
