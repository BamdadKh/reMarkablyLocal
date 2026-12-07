#!/bin/bash
# Build the UI overrides and install them on the tablet (run in WSL; uses the `rm` ssh alias).
#
#   bash tablet/deploy/deploy-ui.sh            # volatile: drop-in lives in /etc (tmpfs overlay) -> a reboot reverts to stock
#   bash tablet/deploy/deploy-ui.sh --persist  # persistent: drop-in written into the rootfs (/usr/lib/systemd/...)
#
# Undo with tablet/deploy/revert-ui.sh. Nothing of xochitl itself is modified: the shim only
# registers out/override.rcc ahead of the built-in resources.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"; REC="$HERE/../reconstructed"
bash "$REC/build.sh"
DST=/home/root/.local/share/localremarkable
ssh rm "mkdir -p $DST"
scp -q "$REC/out/qrc_override.so" "$REC/out/override.rcc" rm:$DST/
DROPIN='[Service]
Environment=LD_PRELOAD=/home/root/.local/share/localremarkable/qrc_override.so
Environment=RM_QRC_OVERRIDE=/home/root/.local/share/localremarkable/override.rcc
Environment=QML_DISABLE_DISK_CACHE=1
Environment=QML_XHR_ALLOW_FILE_WRITE=1'
if [ "${1:-}" = "--persist" ]; then
  ssh rm "mount -o remount,rw / && mkdir -p /usr/lib/systemd/system/xochitl.service.d && cat > /usr/lib/systemd/system/xochitl.service.d/zz-localremarkable.conf && mount -o remount,ro /" <<<"$DROPIN"
else
  ssh rm "mkdir -p /etc/systemd/system/xochitl.service.d && cat > /etc/systemd/system/xochitl.service.d/zz-localremarkable.conf" <<<"$DROPIN"
fi
ssh rm 'systemctl daemon-reload && systemctl restart xochitl && sleep 8 && systemctl is-active xochitl && journalctl -u xochitl -b --since "-20s" --no-pager | grep -E "qrc_override|reMarkablyLocal|qml.*(rror|arning)" | tail -20'
