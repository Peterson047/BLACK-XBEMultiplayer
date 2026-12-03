#!/usr/bin/env bash
# Isolated TDM identity/control/combat gate; no game assets or co-op gameplay required.
set -euo pipefail
cd "$(dirname "$0")/.."
check_dir="$(mktemp -d /tmp/tdm-check-XXXXXX)"
trap 'rm -rf "$check_dir"' EXIT
mode="${1:-all}"
if [[ "$mode" != all && "$mode" != core ]]; then
    echo 'usage: bash tools/tdm_dev_check.sh [all|core]' >&2
    exit 2
fi
sources=(tests/test_tdm_participants.cpp tests/test_tdm_handshake.cpp tests/test_tdm_control_frame.cpp tests/test_tdm_combat_authority.cpp tests/test_tdm_combat_binding.cpp tests/test_tdm_shot_pipeline.cpp tests/test_tdm_hitscan.cpp tests/test_tdm_gameplay_wire.cpp tests/test_tdm_server_session.cpp tests/test_tdm_match_rules.cpp tests/test_tdm_competitive_session.cpp tests/test_tdm_social.cpp tests/test_tdm_social_wire.cpp tests/test_tdm_motion_wire.cpp tests/test_tdm_movement.cpp tests/test_tdm_arsenal.cpp tests/test_tdm_social_log.cpp tests/test_tdm_arsenal_session.cpp tests/test_tdm_arsenal_wire.cpp tests/test_tdm_vertical_motion.cpp tests/test_tdm_audio.cpp)
include_args=()
if [[ "$mode" == all ]]; then
    toml_include="${TOML_INCLUDE_DIR:-}"
    if [[ -z "$toml_include" ]]; then
        for candidate in out/tdm-deps/tomlplusplus-src/include out/build/release/_deps/tomlplusplus-src/include out/build/debug/_deps/tomlplusplus-src/include /usr/include; do
            if [[ -f "$candidate/toml++/toml.hpp" ]]; then toml_include="$candidate"; break; fi
        done
    fi
    if [[ ! -f "$toml_include/toml++/toml.hpp" ]]; then
        echo 'Set TOML_INCLUDE_DIR to the toml++ include directory (existing build dependency), or use core.' >&2
        exit 2
    fi
    include_args=(-isystem "$toml_include")
    sources+=(tests/test_tdm_config.cpp)
fi
for source in "${sources[@]}"; do
    binary="$check_dir/$(basename "$source" .cpp)"
    "${CXX:-clang++}" -std=c++20 -O1 -g -UNDEBUG -Wall -Wextra -Werror \
        -fsanitize=address,undefined -fno-omit-frame-pointer -pthread -Isrc -Isdk/runtime \
        -Isrc/game/mp -Isrc/game/mp/combat -Isrc/game/mp/match -Isrc/game/mp/player -Isrc/game/mp/world \
        -Isrc/game/mp/audio -Isrc/game/mp/modes -Isrc/sound -Isrc/audio -Isrc/net \
        "${include_args[@]}" "$source" -o "$binary"
    "$binary"
done
