#!/bin/bash
# Copy everything on the tablet that is already source (QML/JS/shell/systemd/config/assets) VERBATIM
# into tablet/src/. Nothing here is decompiled or modified.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; FS="$ROOT/tablet/rootfs"; SRC="$ROOT/tablet/src"
rm -rf "$SRC"; mkdir -p "$SRC"
cpv() { mkdir -p "$(dirname "$2")"; cp -a "$1" "$2"; }

# 1. Qt resources embedded in the binaries (QML UI, JS, images, fonts, keyboards, translations)
mkdir -p "$SRC/xochitl" "$SRC/rm-sync"
cp -a "$ROOT/tablet/qrc/xochitl" "$SRC/xochitl/resources"
cp -a "$ROOT/tablet/qrc/rm-sync" "$SRC/rm-sync/resources"

# 2. reMarkable shell scripts
for f in get-battery-info.sh get-pcba-revision memfault-device-info rm-ssh-over-wlan screenshot; do cpv "$FS/usr/bin/$f" "$SRC/system/usr/bin/$f"; done
for f in boot-reason-check.sh devkey homecryptor homeresizer.sh mdm-software-force-restart.sh mount-copybind remarkable-fs-check \
         remarkable-wakesrc-init rm-apply-ota.sh rm-emergency.sh rm-reset-boot-count.sh rm-sanity.sh rmdevlogin rootdev swapcryptor \
         swupdate-from-image-file syspowerwakeup usb-ether-once wait-for-home; do cpv "$FS/usr/sbin/$f" "$SRC/system/usr/sbin/$f"; done
for f in battery-status-metrics.sh memfault-attributes-setter.sh project-key-override-checker.sh zram-swap-deinit zram-swap-init; do cpv "$FS/usr/libexec/$f" "$SRC/system/usr/libexec/$f"; done

# 3. reMarkable systemd units (+ drop-ins) and presets
cd "$FS/usr/lib/systemd/system"
for u in battery-status-metrics.* boot-reason-check* breakpoint-pre-* crashuploader.service dm-persist-create.service etc-dropbear.mount \
         growfs-home.service growpart-home.service home.mount.d homecryptor.service keystore.service marker-manager.service mdm-agent.service \
         mdm-software-force-restart.service memfault* migrate_wpa2nm.service nm-metrics.service nm-priv-helper.service remarkable-* rm-* \
         sigpwr.target slumber-metrics.service swupdate* tpm2.target update-engine.service* usb-ether-once.service usb-ethernet-udhcpd-* \
         var-log-journal.mount var-volatile-* xochitl* zram-swap.service; do cpv "$u" "$SRC/system/usr/lib/systemd/system/$u"; done
cp -a "$FS/usr/lib/systemd/system-preset" "$SRC/system/usr/lib/systemd/system-preset" 2>/dev/null || true
cd "$FS"

# 4. D-Bus service activation + policies for reMarkable services
for f in usr/share/dbus-1/system.d/com.remarkable.devicepolicy.conf usr/share/dbus-1/system.d/no.remarkable.marker.conf \
         usr/share/dbus-1/system.d/no.remarkable.sync.conf; do [ -e "$f" ] && cpv "$f" "$SRC/system/$f"; done
for f in $(ls usr/share/dbus-1/system-services/ 2>/dev/null | grep -i remarkable); do cpv "usr/share/dbus-1/system-services/$f" "$SRC/system/usr/share/dbus-1/system-services/$f"; done

# 5. reMarkable configuration
for f in etc/codex_build etc/version etc/os-release etc/hwrevision etc/swupdate.cfg etc/memfaultd.conf etc/udhcpd-usb0.conf etc/udhcpd-usb1.conf \
         etc/tmpfiles.d etc/fstab etc/hosts etc/environment.d usr/lib/environment.d usr/lib/tmpfiles.d; do [ -e "$f" ] && cpv "$f" "$SRC/system/$f"; done

# 6. USB web interface (shipped JS/HTML) and shared data (templates, splash images, waveforms)
cp -a "$FS/usr/share/remarkable/webui" "$SRC/webui"
mkdir -p "$SRC/share"; cp -a "$FS/usr/share/remarkable" "$SRC/share/remarkable"; rm -rf "$SRC/share/remarkable/webui"

cd "$SRC"; find . -type f | wc -l; du -sh .
find . -type f | sed -E 's/.*\.([A-Za-z0-9]+)$/\1/;t;s/.*/(noext)/' | sort | uniq -c | sort -rn | head -15
bash "$(dirname "$0")/flatten-symlinks.sh"   # keep the tree readable by Windows git
