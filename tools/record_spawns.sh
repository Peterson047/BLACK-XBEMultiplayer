#!/usr/bin/env bash
# tools/record_spawns.sh
# Interactive spawn mapping session for BLACK Multiplayer TDM
# Runs the host solo so you can walk through the map and record spawn points by jumping.
set -euo pipefail

cd "$(dirname "$0")/.."
ROOT="$PWD"
BIN="out/build/release/BLACK"

if [[ ! -x "$BIN" ]]; then
    echo "Compilando binario Release otimizado..."
    ninja -C out/build/release BLACK
fi

echo "=========================================================="
echo "         BLACK MULTIPLAYER - GRAVADOR DE SPAWNS           "
echo "=========================================================="
echo "1. Ande pelo mapa ate onde deseja definir um spawn."
echo "2. Pressione [ESPACO] (Pular): o ponto e gravado instantaneamente!"
echo "3. Pressione [F7] para alternar entre as equipes:"
echo "   - Black Ops (Base Leste / Rua)"
echo "   - Seventh Wave (Base Oeste / Banco)"
echo "4. Pressione [F6] a qualquer momento para teletransportar para a Rua/Banco!"
echo "5. Pressione [F9] ou clique no botao na tela para REINICIAR a marcacao!"
echo "6. Os dados serao salvos em tempo real em: out/recorded_spawns.txt"
echo "=========================================================="
echo ""

mkdir -p out

python3 tools/prepare_pvp_weapons.py || true
python3 tools/prepare_pvp_audio.py || true

# Unset test diagnostics
for var in ${!BLACK_COOP_TEST_@} ${!BLACK_PVP_TEST_@} ${!BLACK_TDM_TEST_@}; do
    unset "$var"
done
unset BLACK_COOP_LOOK_AT_PARTNER BLACK_COOP_LOOK_AT BLACK_COOP_LOOK_AT_POINT
unset BLACK_COOP_GUEST_SIM BLACK_COOP_BODY_PHYSICS

# Iniciar diretamente no centro da Rua aberta (fora da sala/cela inicial)
export BLACK_COOP_WARP="-42.0,1.0,30.0"
export BLACK_COOP_WARP_FRAME=45

echo "Iniciando sessao do jogo e teleportando direto para a Rua Aberta de Veblensk..."
env BLACK_SPAWN_RECORDER=1 BLACK_TDM_MODE=1 BLACK_SOLO_HOST=1 BLACK_DIRECT_MAP=1 "$BIN" --coop --host 15161 --name "SpawnMapper"

echo ""
echo "=========================================================="
echo "Sessao encerrada. Resumo dos pontos gravados:"
echo "=========================================================="
if [[ -f out/recorded_spawns.txt ]]; then
    cat out/recorded_spawns.txt
fi
echo "=========================================================="
