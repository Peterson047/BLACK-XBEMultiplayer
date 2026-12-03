#!/usr/bin/env bash
# Lists the strings of the BLACK image that match the regexes, with who uses them.
#   tools/ghidra/strings.sh '(?i)door' > out/ghidra/strings.txt
# Needs the project made by tools/ghidra (out/ghidra/proj) and GHIDRA_HOME.
set -euo pipefail
cd "$(dirname "$0")/../.."
GHIDRA_HOME="${GHIDRA_HOME:-/home/peterson/Downloads/ghidra_12.2_PUBLIC_20261016/ghidra_12.2_PUBLIC}"
"$GHIDRA_HOME/support/analyzeHeadless" out/ghidra/proj black -process black.exe -noanalysis -readOnly \
    -scriptPath tools/ghidra -postScript Strings.java "$@" 2>&1 |
    grep 'Strings.java> STR ' |
    sed -e 's/^INFO  Strings.java> //' -e 's/ (GhidraScript) *$//'
