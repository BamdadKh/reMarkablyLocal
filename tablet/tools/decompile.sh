#!/bin/bash
# Headless Ghidra decompile of tablet binaries -> tablet/decompiled/<bin>/  (run in WSL)
# usage: bash tablet/tools/decompile.sh rm-sync xochitl ...
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
G=~/re-tools/ghidra; export JAVA_HOME=~/re-tools/jdk; export PATH=$JAVA_HOME/bin:$PATH
sed -i 's/^MAXMEM=.*/MAXMEM=10G/' $G/support/analyzeHeadless
PROJ=~/re-projects; mkdir -p $PROJ
for b in "$@"; do
  out="$ROOT/tablet/decompiled/$b"; mkdir -p "$out"
  echo "=== $b $(date)"
  $G/support/analyzeHeadless $PROJ "rm_$b" -import "$ROOT/tablet/bin/$b" -overwrite \
     -scriptPath "$ROOT/desktop-app/tools/ghidra" -postScript DecompileAll.java "$out" \
     -analysisTimeoutPerFile 14400 > "$out/_ghidra.log" 2>&1 || echo "ghidra failed for $b (see $out/_ghidra.log)"
  echo "=== done $b $(date): $(ls "$out" | wc -l) files"
done
