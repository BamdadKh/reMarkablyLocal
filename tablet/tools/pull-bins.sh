#!/bin/bash
# Pull the main reMarkable binaries from the tablet and extract their Qt resources.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT/tablet/bin"
for b in xochitl rm-sync xochitl_pdf_renderer remarkable-shutdown remarkable-counter-metrics; do ssh rm "cat /usr/bin/$b" > "$b"; done
file *
cd "$ROOT/tablet"
for b in xochitl rm-sync; do python3 -I "$ROOT/tablet/tools/qrc_extract.py" "bin/$b" "qrc/$b"; done
