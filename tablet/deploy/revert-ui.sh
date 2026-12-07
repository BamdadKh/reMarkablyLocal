#!/bin/bash
# Remove the UI override from the tablet and restart the stock UI (run in WSL).
set -euo pipefail
ssh rm 'rm -f /etc/systemd/system/xochitl.service.d/zz-localremarkable.conf
if [ -e /usr/lib/systemd/system/xochitl.service.d/zz-localremarkable.conf ]; then
  mount -o remount,rw / && rm -f /usr/lib/systemd/system/xochitl.service.d/zz-localremarkable.conf; mount -o remount,ro /
fi
systemctl daemon-reload && systemctl restart xochitl && sleep 5 && systemctl is-active xochitl'
