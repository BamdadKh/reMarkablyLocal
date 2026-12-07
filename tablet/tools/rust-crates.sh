#!/bin/bash
# List Rust crates/deps of every Rust binary in tablet/bin -> tablet/analysis/rust-crates.txt (run in WSL)
cd "$(dirname "$0")/.."
bins=(); for f in bin/*; do grep -qa "registry/src\|rust/deps" "$f" && bins+=("$f"); done
python3 -I tools/rust-crates.py "${bins[@]}" > analysis/rust-crates.txt
grep -E "^## |rustc|workspace|dependencies" analysis/rust-crates.txt
