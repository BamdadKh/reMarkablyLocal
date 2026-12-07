#!/bin/bash
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; cd "$ROOT/tablet"
for b in "$@"; do rm -rf "qrc/$b"; python3 -I "$ROOT/tablet/tools/qrc_extract.py" "bin/$b" "qrc/$b" 2>&1 | tail -15; done
