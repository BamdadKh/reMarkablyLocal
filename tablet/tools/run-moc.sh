#!/bin/bash
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; cd "$ROOT/tablet"
for b in "${@:-xochitl rm-sync}"; do for x in $b; do rm -rf "moc/$x"; python3 -I tools/moc_extract_elf.py "bin/$x" "moc/$x"; done; done
