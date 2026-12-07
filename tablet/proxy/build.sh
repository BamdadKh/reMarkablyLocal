#!/bin/bash
# Builds the proxy for the tablet (aarch64, its glibc 2.34 or newer). Run in WSL; needs rustup with the
# aarch64-unknown-linux-gnu target, and zig (tablet/tools/install-re-tools.sh), which does the C parts and linking.
# The program is written to ~/.cache/rml-proxy/aarch64-unknown-linux-gnu/release/rml-proxy
set -euo pipefail
. "$HOME/.cargo/env"
HERE="$(cd "$(dirname "$0")" && pwd)"
export CARGO_TARGET_DIR=${CARGO_TARGET_DIR:-$HOME/.cache/rml-proxy}
ZIG=${ZIG:-$HOME/re-tools/zig/zig}
mkdir -p "$CARGO_TARGET_DIR"
# zig spells the target its own way, so the --target the callers add is dropped
cat > "$CARGO_TARGET_DIR/zigcc" <<WRAPPER
#!/bin/bash
args=()
for a in "\$@"; do [[ \$a == --target=* || \$a == -Wl,--fix-cortex-a53-843419 ]] || args+=("\$a"); done
exec "$ZIG" cc -target aarch64-linux-gnu.2.34 "\${args[@]}"
WRAPPER
cat > "$CARGO_TARGET_DIR/zigar" <<WRAPPER
#!/bin/bash
exec "$ZIG" ar "\$@"
WRAPPER
chmod +x "$CARGO_TARGET_DIR/zigcc" "$CARGO_TARGET_DIR/zigar"
export CC_aarch64_unknown_linux_gnu="$CARGO_TARGET_DIR/zigcc"
export AR_aarch64_unknown_linux_gnu="$CARGO_TARGET_DIR/zigar"
export CARGO_TARGET_AARCH64_UNKNOWN_LINUX_GNU_LINKER="$CARGO_TARGET_DIR/zigcc"
cargo build --release --manifest-path "$HERE/Cargo.toml" --target aarch64-unknown-linux-gnu
file "$CARGO_TARGET_DIR/aarch64-unknown-linux-gnu/release/rml-proxy"
