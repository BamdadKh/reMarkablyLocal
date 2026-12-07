#!/bin/bash
# Unpack the live rootfs tar into tablet/rootfs (symlinks kept; device nodes skipped).
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
mkdir -p "$ROOT/tablet/rootfs"
tar -xzf "$ROOT/tablet/firmware/rootfs-live.tar.gz" -C "$ROOT/tablet/rootfs" --no-same-owner --no-same-permissions --exclude='./dev/*' 2>&1 | grep -v "Cannot mknod\|Cannot create symlink" | head -20 || true
du -sh "$ROOT/tablet/rootfs"; ls "$ROOT/tablet/rootfs"
