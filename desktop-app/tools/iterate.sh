#!/usr/bin/env bash
# Rebuild LocalRemarkable, copy into dist/, run it offscreen (no window) for a few seconds and
# summarise QML errors. The stub generator lives only in desktop-app/tools/gen_stubs.js.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T="$ROOT/toolchain"
export PATH="$T/qt/Tools/mingw1310_64/bin:$T/qt/6.10.3/mingw_64/bin:$T/py/Scripts:$PATH"
cmake --build "$ROOT/build" 2>&1 | grep -E ' error|Error ' | sort -u | head -30 || true
cp "$ROOT/build/LocalRemarkable.exe" "$ROOT/dist/"
cd "$ROOT/dist"
set +e
QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-offscreen} QT_FORCE_STDERR_LOGGING=1 timeout "${RUN_SECS:-20}" ./LocalRemarkable.exe > "$ROOT/run.log" 2>&1
echo "exit=$? (124 = still running when timeout hit, i.e. UI came up)"
grep -v '^$' "$ROOT/run.log" | sed -E 's/:[0-9]+(:[0-9]+)?:/:/' | sort | uniq -c | sort -rn | head -${TOP:-40}
