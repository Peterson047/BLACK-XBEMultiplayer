#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
compiler="${EMXX:-em++}"
if ! command -v "$compiler" >/dev/null; then
    echo 'Emscripten necessário: ative emsdk_env.sh ou defina EMXX.' >&2
    exit 1
fi
output="${BLACK_WEB_OUT:-out/web64}"
shader_tools=out/web-tools/slang-2026.21
if [[ ! -f "$shader_tools/slang-wasm.wasm" ]]; then
    echo 'Prepare Slang2026.21 com web/prepare-shader-compiler.py antes do build.' >&2
    exit 1
fi
cpu_output=out/web64-cpu
mkdir -p "$output" "$cpu_output"
# Compile the actual dispatcher separately. The archive intentionally keeps
# kernel/image imports unresolved until those implementations are ported.
for source in sdk/runtime/cpu/dispatch.cpp src/web/address_space.cpp; do
    object="$cpu_output/$(basename "${source%.cpp}").o"
    "$compiler" -sMEMORY64=1 -std=c++20 -O2 -fexceptions -DBLACK_WEB_MEMORY=1 \
        -Isdk/runtime -Isrc/web -c "$source" -o "$object"
done
archiver="${EMAR:-$(dirname "$(command -v "$compiler")")/emar}"
"$archiver" rcs "$cpu_output/libblack-cpu.a" "$cpu_output/dispatch.o" "$cpu_output/address_space.o"
"$compiler" -sMEMORY64=1 -std=c++20 -O2 -fexceptions -DBLACK_WEB_MEMORY=1 \
    -Isdk/runtime -Isrc/web src/web/address_space.cpp src/web/bootstrap.cpp src/web/webgpu.cpp src/web/disc_bridge.cpp sdk/runtime/kernel/disc.cpp sdk/runtime/core/log.cpp \
    -lworkerfs.js -sFORCE_FILESYSTEM=1 -sMODULARIZE=1 -sEXPORT_ES6=1 -sENVIRONMENT=web,worker,node \
    -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=8589934592 \
    -sEXPORTED_FUNCTIONS='["_malloc","_free","_black_load_xbe","_black_error","_black_reset","_black_gpu_probe","_black_pointer_bits","_black_disc_open","_black_disc_close","_black_disc_error","_black_disc_xbe","_black_disc_xbe_size","_black_disc_read"]' \
    -sSIGNATURE_CONVERSIONS='["black_load_xbe:_p_","black_error:p","black_disc_open:_p","black_disc_error:p","black_disc_xbe:p","black_disc_read:_p_p_"]' \
    -sEXPORTED_RUNTIME_METHODS='["UTF8ToString","HEAPU8","HEAPU32","FS","WORKERFS","ccall"]' \
    -o "$output/black-bootstrap.mjs"
mkdir -p "$output/slang"
cp -R "$shader_tools/." "$output/slang/"
cp web/gpu-present.mjs web/gpu-renderer.mjs web/shader-compiler.mjs web/gpu-draw.mjs web/gpu-textures.mjs web/gpu-targets.mjs web/index.html web/style.css web/app.mjs web/disc.mjs web/webgpu.mjs web/xbe.mjs web/runtime-worker.mjs web/worker-client.mjs web/features.mjs "$output/"
cp src/common/europe.patch "$output/europe.patch"
echo "Bootstrap em $output. Ainda sem execução do jogo."
