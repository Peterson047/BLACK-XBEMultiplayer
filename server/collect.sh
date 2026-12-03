#!/usr/bin/env bash
# server/collect.sh <user@host> [ssh key]
# Copies a server's logs and metrics to out/server-logs/<host>/ (only what is
# new since the last copy), then summarizes them with server/summarize.py.
#   server/collect.sh qkeq@189.126.105.191 ~/.ssh/black_vps
set -euo pipefail

cd "$(dirname "$0")/.."
[[ $# -ge 1 ]] || { echo "usage: server/collect.sh <user@host> [ssh key]" >&2; exit 2; }
target="$1"
key="${2:-}"
ssh_cmd="ssh -o BatchMode=yes${key:+ -i $key}"
dest="out/server-logs/${target#*@}"
mkdir -p "$dest/server" "$dest/game"

rsync -az -e "$ssh_cmd" "$target:BLACK-Coop/server/logs/" "$dest/server/" --exclude server.pid
rsync -az -e "$ssh_cmd" "$target:BLACK-Coop/out/build/release/logs/" "$dest/game/" || true
$ssh_cmd "$target" "journalctl -u black-server --since -7d --no-pager" >"$dest/journal.txt" 2>/dev/null || true

echo "logs in $dest"
python3 server/summarize.py "$dest/server" | tee "$dest/summary.md"
