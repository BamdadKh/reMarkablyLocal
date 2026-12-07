#!/bin/bash
# Turn off reMarkable telemetry, crash upload, MDM and over-the-air updates on the tablet.
# Run in WSL (uses the `rm` ssh alias).
#
#   bash tablet/deploy/disable-telemetry-ota.sh            # runtime only: drop-ins in /run, gone after reboot
#   bash tablet/deploy/disable-telemetry-ota.sh --persist  # written into the active rootfs slot (/usr/lib/...)
#   bash tablet/deploy/disable-telemetry-ota.sh --revert   # remove both kinds of drop-in, restart units
#
# How: every unit gets a drop-in with
#     ConditionPathExists=/home/root/.local/share/localremarkable/enable-<unit>
# so it is skipped unless that file exists. A failed Condition is not a failure, so units that
# Require/Want these (update-engine -> swupdate) keep working, and nothing reMarkable ships is
# deleted. Re-enable one unit without reverting: touch that enable-<unit> file and start it.
#
# Why not `systemctl mask`: /etc is a tmpfs overlay on this tablet, masks vanish on reboot.
# Why swupdate matters most: an OTA rewrites the inactive slot and switches to it, dropping
# every rootfs change. update-engine (reMarkable's D-Bus front for the Settings > Software page)
# is left running; without swupdate it cannot install anything.
set -euo pipefail
UNITS="memfaultd.service memfault-attributes.service memfault-project-key-monitor.path memfault-project-key-monitor.service
crashuploader.service mdm-agent.service mdm-software-force-restart.service
swupdate.service swupdate.socket swupdate-progress.service
battery-status-metrics.service battery-status-metrics.timer nm-metrics.service remarkable-counter-metrics.service slumber-metrics.service"
UNITS=$(echo $UNITS)
NAME=zz-localremarkable-off.conf
MODE=${1:-runtime}

ssh rm sh -s -- "$MODE" "$NAME" $UNITS <<'EOS'
set -e
MODE=$1; NAME=$2; shift 2
EN=/home/root/.local/share/localremarkable
case $MODE in
  --persist) DIR=/usr/lib/systemd/system; mount -o remount,rw / ;;
  --revert)  DIR= ;;
  *)         DIR=/run/systemd/system ;;
esac
for u in "$@"; do
  if [ -z "$DIR" ]; then
    rm -f /run/systemd/system/$u.d/$NAME
    if [ -f /usr/lib/systemd/system/$u.d/$NAME ]; then
      mount | grep -q " / .*(rw" || mount -o remount,rw /
      rm -f /usr/lib/systemd/system/$u.d/$NAME
      rmdir /usr/lib/systemd/system/$u.d 2>/dev/null || true
    fi
  else
    mkdir -p $DIR/$u.d
    printf '[Unit]\n# reMarkablyLocal: skipped unless %s exists\nConditionPathExists=%s\n' "$EN/enable-$u" "$EN/enable-$u" > $DIR/$u.d/$NAME
  fi
done
mount | grep -q " / .*(rw" && { sync; mount -o remount,ro /; }
systemctl daemon-reload
if [ -z "$DIR" ]; then
  for u in "$@"; do systemctl is-enabled -q $u 2>/dev/null && systemctl start $u 2>/dev/null || true; done
  echo "reverted"
else
  systemctl stop "$@" 2>/dev/null || true
fi
for u in "$@"; do printf '%-40s %s\n' $u "$(systemctl is-active $u)"; done
EOS
