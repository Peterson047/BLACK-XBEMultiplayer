#!/usr/bin/env bash
# Decompiles the whole BLACK image into out/ghidra/decomp/all.c (one file, grep-able).
#   tools/ghidra/export_all.sh [output]
# Needs the project made by tools/ghidra (out/ghidra/proj) and GHIDRA_HOME.
# Takes some minutes; uses every core (ParallelDecompiler).
set -euo pipefail
cd "$(dirname "$0")/../.."
GHIDRA_HOME="${GHIDRA_HOME:-/home/peterson/Downloads/ghidra_12.2_PUBLIC_20261016/ghidra_12.2_PUBLIC}"
OUT="${1:-$PWD/out/ghidra/decomp/all.c}"
GHIDRA_HEADLESS_MAXMEM="${GHIDRA_HEADLESS_MAXMEM:-4G}" \
"$GHIDRA_HOME/support/analyzeHeadless" out/ghidra/proj black -process black.exe -noanalysis -readOnly \
    -scriptPath tools/ghidra -postScript ExportAll.java "$OUT" 2>&1 |
    grep -E 'ExportAll.java>|ERROR|Exception' | sed -e 's/^INFO  ExportAll.java> //' -e 's/ (GhidraScript) *$//'
