#!/bin/bash
# Build everything device-side that is buildable from this tree (run in WSL).
#   out/qrc_override.so  - LD_PRELOAD shim that loads out/override.rcc in front of xochitl's built-in resources
#   out/override.rcc     - every file under overrides/xochitl/ (edited QML, images, ...) packed as a Qt resource
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"; ZIG=~/re-tools/zig/zig
mkdir -p "$HERE/out"
# overrides/ is not in git (it holds reMarkable's own QML): create it once from your extracted files + patches/
SRC="$HERE/../src/xochitl/resources"
for p in "$HERE"/patches/*.patch; do
  rel=$(sed -n '1s|^--- a/||p' "$p")
  [ -f "$HERE/overrides/xochitl/$rel" ] && continue
  mkdir -p "$HERE/overrides/xochitl/$(dirname "$rel")"
  tr -d '\r' < "$SRC/$rel" > "$HERE/overrides/xochitl/$rel"
  patch -s "$HERE/overrides/xochitl/$rel" < "$p"
done
$ZIG cc -target aarch64-linux-gnu.2.34 -shared -fPIC -O2 -Wall -o "$HERE/out/qrc_override.so" "$HERE/preload/qrc_override.c" -ldl
python3 -I "$HERE/tools/rcc_pack.py" "$HERE/overrides/xochitl" "$HERE/out/override.rcc"
python3 -I "$HERE/tools/rcc_pack.py" --verify "$HERE/out/override.rcc" "$HERE/overrides/xochitl"
file "$HERE/out/qrc_override.so"
