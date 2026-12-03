#!/usr/bin/env bash
# server/setup.sh   one-time preparation of a Linux dedicated server
# Checks the runtime packages and derives the multiplayer files (map, weapon
# models, weapon audio) from your own copy of the game in assets/.
set -euo pipefail

cd "$(dirname "$0")/.."

missing=()
for cmd in Xvfb python3; do command -v "$cmd" >/dev/null || missing+=("$cmd"); done
ls /usr/share/vulkan/icd.d/lvp_icd*.json >/dev/null 2>&1 || missing+=("mesa lavapipe")
# the libraries the binary links (libvulkan, libshaderc, libssl)
BIN="${BLACK_BIN:-out/build/release/BLACK}"
if [[ -x "$BIN" ]]; then
    while read -r lib; do missing+=("$lib"); done < <(ldd "$BIN" | awk '/not found/ {print $1}')
fi
if (( ${#missing[@]} )); then
    echo "missing: ${missing[*]}" >&2
    echo "Ubuntu 24.04: sudo apt install xvfb python3 mesa-vulkan-drivers libvulkan1 libshaderc1 libssl3t64" >&2
    exit 1
fi

[[ -f assets/default.xbe ]] || { echo "put default.xbe (from your copy of the game) in assets/ and run again" >&2; exit 1; }
iso="$(ls assets/*.iso 2>/dev/null | head -1 || true)"
[[ -n "$iso" ]] || { echo "put the game's ISO in assets/ and run again" >&2; exit 1; }

[[ -d assets/levels/level_mp00 ]] || python3 tools/extract_mp_map.py --iso "$iso" --out assets/levels/level_mp00
python3 tools/prepare_pvp_weapons.py --iso "$iso"
python3 tools/prepare_pvp_audio.py --iso "$iso"
[[ -f assets/anim/body.bca ]] || echo "warning: assets/anim/body.bca missing (copy it from the project); hits fall back to the bind pose" >&2

echo "ready: server/run.sh [port] [name]"
