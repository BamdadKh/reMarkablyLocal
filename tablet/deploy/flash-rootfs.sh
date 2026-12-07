#!/bin/bash
# Make a modified copy of the running OS in the OTHER A/B slot and boot into it. Run in WSL.
#
#   bash tablet/deploy/flash-rootfs.sh [overlay dir]        # default overlay: tablet/rootfs-overlay
#   bash tablet/deploy/flash-rootfs.sh --reboot [overlay]   # also reboot into it
#
# Steps (all on the tablet):
#   1. clone the active root partition (mounted read-only, so the copy is consistent) to the inactive one
#   2. e2fsck, mount it, extract the overlay over it (files in the overlay replace/add; nothing else changes)
#   3. `rootdev --switch` (mmc bootpart enable: the next boot uses the new slot)
#
# The slot you are running now is NOT modified: it is the fallback.
#   Go back:  ssh rm 'rootdev --switch && reboot'
#   Check:    ssh rm 'rootdev --active; rootdev --next-boot'
# If the new slot fails to boot, the bootloader's per-slot error counter (/sys/devices/platform/lpgpr)
# is expected to fall back to the other slot; if the tablet does not come back, hold power ~10 s
# and check again. The kernel (signed fitImage) is not touched: /boot is excluded from the overlay.
#
# The overlay mirrors the root filesystem (tablet/rootfs-overlay/usr/lib/... -> /usr/lib/...).
# Default overlay: the xochitl QML-override drop-in + telemetry/OTA-off drop-ins (see tablet/README.md).
# Files under /home (qrc_override.so, override.rcc) are not in the rootfs: push them with deploy-ui.sh.
set -euo pipefail
REBOOT=0; [ "${1:-}" = "--reboot" ] && { REBOOT=1; shift; }
HERE="$(cd "$(dirname "$0")" && pwd)"
OVL="${1:-$HERE/../rootfs-overlay}"
[ -d "$OVL" ] || { echo "no overlay dir $OVL"; exit 1; }
[ -e "$OVL/boot" ] && { echo "refusing: overlay contains boot/ (kernel is signed, do not touch)"; exit 1; }

echo "== overlay: $(find "$OVL" -type f | wc -l) files"
tar -C "$OVL" --owner=0 --group=0 -czf - . | ssh rm 'cat > /tmp/lr-overlay.tgz'

ssh rm sh -s -- "$REBOOT" <<'EOS'
set -e
REBOOT=$1
ACT=$(rootdev --active); INA=$(rootdev --inactive)
echo "== active $ACT -> writing $INA"
[ "$ACT" != "$INA" ] || { echo "cannot tell slots apart"; exit 1; }
mount | grep -q "^$INA " && { echo "$INA is mounted, aborting"; exit 1; }
dd if="$ACT" of="$INA" bs=4M conv=fsync 2>&1 | tail -n 1
e2fsck -fy "$INA" >/dev/null 2>&1 || true
mkdir -p /run/lr-slot
mount -t ext4 "$INA" /run/lr-slot
tar -C /run/lr-slot -xzf /tmp/lr-overlay.tgz
date -u +"LocalRemarkable slot built %Y-%m-%dT%H:%M:%SZ from $ACT" > /run/lr-slot/etc/localremarkable-build
sync; umount /run/lr-slot; rm -f /tmp/lr-overlay.tgz
e2fsck -fn "$INA" >/dev/null 2>&1 && echo "== fsck clean" || echo "== WARNING: fsck reports problems"
rootdev --switch
echo "== next boot: $(rootdev --next-boot)"
if [ "$REBOOT" = 1 ]; then echo "== rebooting"; (sleep 2; reboot) & else echo "== reboot when ready: ssh rm reboot"; fi
EOS
