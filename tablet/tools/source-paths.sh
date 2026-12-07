#!/bin/bash
# Recover the original source-tree layout from __FILE__ strings left in the binaries.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; cd "$ROOT/tablet"; mkdir -p analysis
for b in bin/*; do
  strings -n 6 "$b" | grep -oE '/home/runner/(work/[^/]+/[^/]+|\.cache/rm-build/vcpkg/[^/]+/buildtrees/[^/]+/src/[^/]+)/[A-Za-z0-9_./+-]+\.(cpp|cc|c|h|hpp|rs|qml)' \
   | sed -E 's#/home/runner/work/([^/]+)/[^/]+/#\1/#; s#/home/runner/\.cache/rm-build/vcpkg/[^/]+/buildtrees/([^/]+)/src/[^/]+/#vcpkg:\1/#' \
   | sort -u | sed "s#^#$(basename $b)\t#"
done > analysis/source-paths.tsv
cut -f2 analysis/source-paths.tsv | sort -u > analysis/source-files.txt
echo "$(wc -l < analysis/source-files.txt) unique source files"; cut -f2 analysis/source-paths.tsv | cut -d/ -f1-3 | sort | uniq -c | sort -rn | head -n 40
