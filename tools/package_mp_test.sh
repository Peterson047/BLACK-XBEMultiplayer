#!/usr/bin/env bash
# Builds the experimental multiplayer (TDM, host/guest) test package:
#   out/mp-test/BLACK-MP-TEST-<commit>/   and   out/mp-test/BLACK-MP-TEST-<commit>.zip
# Release build in out/build/mptest with BLACK_DEV_HOOKS=OFF, so the tester's
# environment cannot switch on the BLACK_*_TEST_* gameplay hooks.
# No game file is packaged: each tester puts their own Black.iso + default.xbe in
# assets/ and runs setup.sh, which derives the multiplayer map, arsenal and audio.
#   tools/package_mp_test.sh [--no-anim] [--skip-build]
set -euo pipefail
cd "$(dirname "$0")/.."

with_anim=1 build=1
for arg in "$@"; do
    case "$arg" in
        --no-anim) with_anim=0 ;;
        --skip-build) build=0 ;;
        *) echo "usage: tools/package_mp_test.sh [--no-anim] [--skip-build]" >&2; exit 2 ;;
    esac
done

BUILD=out/build/mptest
if (( build )); then
    cmake --preset release -B "$BUILD" -DBLACK_DEV_HOOKS=OFF
    cmake --build "$BUILD" --target BLACK
fi
[[ -x "$BUILD/BLACK" ]] || { echo "missing $BUILD/BLACK (build it first)" >&2; exit 1; }

commit="$(git rev-parse --short HEAD)"
dirty="$(git status --porcelain --untracked-files=no | head -c1)"
name="BLACK-MP-TEST-$commit${dirty:+-dirty}"
PKG="out/mp-test/$name"
rm -rf "$PKG" "$PKG.zip"
mkdir -p "$PKG/assets" "$PKG/config/tdm" "$PKG/tools"

cp "$BUILD/BLACK" "$PKG/BLACK"
cp config/tdm/voice_catalog.csv "$PKG/config/tdm/"
cp tools/extract_mp_map.py tools/prepare_pvp_weapons.py tools/prepare_pvp_audio.py "$PKG/tools/"
if (( with_anim )); then
    if [[ -f assets/anim/body.bca ]]; then
        mkdir -p "$PKG/assets/anim"
        cp assets/anim/body.bca "$PKG/assets/anim/"
    else
        echo "warning: assets/anim/body.bca not found; remote players will have no animation library" >&2
    fi
fi

cat > "$PKG/setup.sh" <<'EOF'
#!/usr/bin/env bash
# Derives the multiplayer files from your own copy of the game (run once).
set -euo pipefail
cd "$(dirname "$0")"
for f in assets/default.xbe assets/Black.iso; do
    [[ -f "$f" ]] || { echo "Coloque $f (da sua copia do jogo) e rode de novo." >&2; exit 1; }
done
python3 tools/extract_mp_map.py --iso assets/Black.iso --out assets/levels/level_mp00
python3 tools/prepare_pvp_weapons.py
echo "Pronto. Use ./host.sh ou ./join.sh <ip>."
EOF

cat > "$PKG/host.sh" <<'EOF'
#!/usr/bin/env bash
# ./host.sh [porta] [nome]   hospeda a partida TDM (UDP, porta padrao 1508)
cd "$(dirname "$0")"
port="${1:-1508}"; name="${2:-${USER:-Host}}"
mkdir -p logs
./BLACK --tdm --host "$port" --name "$name" 2>&1 | tee "logs/host-$(date +%Y%m%d-%H%M%S).log"
EOF

cat > "$PKG/join.sh" <<'EOF'
#!/usr/bin/env bash
# ./join.sh <ip[:porta]> [nome]   entra na partida de um host
cd "$(dirname "$0")"
[[ $# -ge 1 ]] || { echo "uso: ./join.sh <ip[:porta]> [nome]" >&2; exit 2; }
addr="$1"; [[ "$addr" == *:* ]] || addr="$addr:1508"
name="${2:-${USER:-Player}}"
mkdir -p logs
./BLACK --tdm --connect "$addr" --name "$name" 2>&1 | tee "logs/join-$(date +%Y%m%d-%H%M%S).log"
EOF
chmod +x "$PKG/BLACK" "$PKG/setup.sh" "$PKG/host.sh" "$PKG/join.sh"

cat > "$PKG/LEIA-ME.txt" <<EOF
BLACK Multiplayer - build de teste experimental (TDM)
Build: $commit${dirty:+ (com alteracoes locais)} - $(date +%Y-%m-%d)

1. Copie para assets/ o default.xbe e o Black.iso da SUA copia do jogo (versao USA ou Europa).
2. Rode ./setup.sh uma vez.
3. Um jogador hospeda:   ./host.sh            (UDP 1508 por padrao, jogo e descoberta na LAN)
   Os outros entram:     ./join.sh <ip-do-host>
   Tambem da para usar o menu: F10 > MULTIPLAYER (servidores na LAN, IP direto, hospedar).
4. Times: Black Ops x Seventh Wave, alternados por ordem de entrada. Ate 8 jogadores.
   Controles: WASD, espaco (pulo), C/Ctrl (agachar), mouse (tiro/mira), B (armas),
   TAB (placar), F6 (revanche ao fim da partida).

Ao reportar um problema: diga o que aconteceu, quantos jogadores, quem era host,
e envie o arquivo da pasta logs/ de cada jogador envolvido.
EOF

(cd out/mp-test && if command -v zip >/dev/null; then zip -qr "$name.zip" "$name"; else
    python3 -c 'import shutil,sys; shutil.make_archive(sys.argv[1], "zip", ".", sys.argv[1])' "$name"; fi)
echo "Pacote: $PKG"
echo "Zip:    $PKG.zip"
