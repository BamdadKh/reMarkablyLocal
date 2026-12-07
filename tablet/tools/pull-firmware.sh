#!/bin/bash
# Pulls the tablet's firmware: raw images of both A/B root slots + a file-level tar of the running system.
# Read-only on the tablet. Run from WSL:  bash tablet/tools/pull-firmware.sh
set -euo pipefail
OUT="$(cd "$(dirname "$0")/.." && pwd)/firmware"
mkdir -p "$OUT"
ssh rm 'cat /etc/os-release; uname -a; cat /proc/cmdline; cat /proc/partitions' > "$OUT/device-info.txt"
for p in root_a root_b; do
  echo "dumping $p ..."
  ssh rm "dd if=/dev/disk/by-partlabel/$p bs=1M 2>/dev/null | gzip -1" > "$OUT/$p.img.gz"
done
echo "tarring live rootfs ..."
ssh rm 'tar -C / -cf - --exclude=./proc --exclude=./sys --exclude=./dev --exclude=./run --exclude=./tmp --exclude=./home --exclude=./var/volatile --exclude=./var/log/journal . 2>/dev/null | gzip -1' > "$OUT/rootfs-live.tar.gz"
ls -la "$OUT"
