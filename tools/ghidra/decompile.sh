#!/usr/bin/env bash
# Decompiles functions of the BLACK image with Ghidra, headless.
#   tools/ghidra/decompile.sh 0x001AB2F0 0x001AB380 > out/ghidra/ai.c
# Needs the project made by tools/ghidra (out/ghidra/proj) and GHIDRA_HOME.
set -euo pipefail
cd "$(dirname "$0")/../.."
GHIDRA_HOME="${GHIDRA_HOME:-/home/peterson/Downloads/ghidra_12.2_PUBLIC_20261016/ghidra_12.2_PUBLIC}"
"$GHIDRA_HOME/support/analyzeHeadless" out/ghidra/proj black -process black.exe -noanalysis -readOnly \
    -scriptPath tools/ghidra -postScript Decompile.java "$@" 2>&1 |
    sed -n '/Decompile.java> ==== /,$p' | grep -v -E '^(INFO|WARN) .*\((HeadlessAnalyzer|ScriptTaskListener)\)' |
    sed -e 's/^INFO  Decompile.java> //' -e 's/ (GhidraScript) *$//'
