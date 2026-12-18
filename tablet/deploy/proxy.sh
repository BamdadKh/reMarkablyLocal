#!/bin/bash
# Points the tablet at your own server: installs the proxy (tablet/proxy), makes the tablet trust your
# certificate authority, sends reMarkable's names to the proxy and blocks the telemetry ones. Run in WSL.
#
#   bash tablet/deploy/proxy.sh install --server https://sync.example.com [--region eu] [--persist]
#   bash tablet/deploy/proxy.sh status
#   bash tablet/deploy/proxy.sh block                 # add newly listed names to an install, nothing else
#   bash tablet/deploy/proxy.sh revert
#   bash tablet/deploy/proxy.sh certs                 # only make the certificates
#
# Without --persist everything but the copied program is gone after a reboot, and the tablet, finding
# reMarkable's servers again, unpairs itself from yours.
# --server http://127.0.0.1:8484 works with a reverse SSH tunnel to the computer running the server.
# Back up first (tablet/tools/backup-library.sh); read tablet/README.md.
set -euo pipefail

SSH=${RM_SSH:-ssh}
ROOT=${RM_ROOT:-}                       # a pretend tablet filesystem, for testing this script
CERTS=${RML_CERTS:-$HOME/.config/reMarkablyLocal-proxy}
PROGRAM=${RML_PROGRAM:-$HOME/.cache/rml-proxy/aarch64-unknown-linux-gnu/release/rml-proxy}
BACKUPS=${RML_BACKUPS:-$HOME/remarkable-backups}
DIR=/home/root/.local/share/localremarkable/proxy

command=${1:-}; shift || true
server= region=eu persist=0
while [ $# -gt 0 ]; do
  case $1 in
    --server) server=$2; shift 2 ;;
    --region) region=$2; shift 2 ;;
    --persist) persist=1; shift ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
done
[[ $region =~ ^[a-z0-9-]+$ ]] || { echo "bad region" >&2; exit 2; }

# names the proxy answers, and names that go nowhere
REDIRECT="internal.cloud.remarkable.com $region.tectonic.remarkable.com auth.remarkable.com my.remarkable.com ping.remarkable.com"
BLOCK="device.cloud.remarkable.com device.memfault.com backtrace-proxy.cloud.remarkable.engineering
retail.cloud.remarkable.com enterprise.cloud.remarkable.com get-updates.cloud.remarkable.engineering
webapp-prod.cloud.remarkable.engineering
remarkable.com www.remarkable.com errors.cloud.remarkable.com
dev.internal.cloud.remarkable.com qa.internal.cloud.remarkable.com stage.internal.cloud.remarkable.com
development.my.remarkable.com qa.my.remarkable.com staging.my.remarkable.com
auth-dev.remarkable.com auth-stage.remarkable.com
development.ping.remarkable.com staging.ping.remarkable.com
dev.retail.cloud.remarkable.com stage.retail.cloud.remarkable.com exchangestage.webapp.cloud.remarkable.com"
BLOCK=$(echo $BLOCK)

make_certs() {
  mkdir -p "$CERTS"; chmod 700 "$CERTS"
  (
    umask 077
    cd "$CERTS"
    if [ ! -f ca.key ]; then
      # the authority can only vouch for reMarkable's names, so it is harmless for everything else
      openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 3650 \
        -subj "/CN=reMarkablyLocal tablet authority" -keyout ca.key -out ca.crt \
        -addext "basicConstraints=critical,CA:TRUE,pathlen:0" -addext "keyUsage=critical,keyCertSign" \
        -addext "nameConstraints=critical,permitted;DNS:remarkable.com" 2>/dev/null
    fi
    names=$(printf 'DNS:%s,' $REDIRECT)
    openssl req -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -subj "/CN=reMarkablyLocal proxy" \
      -keyout server.key -out server.csr 2>/dev/null
    printf 'subjectAltName=%s\nbasicConstraints=CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nauthorityKeyIdentifier=keyid\n' \
      "${names%,}" > server.ext
    openssl x509 -req -in server.csr -CA ca.crt -CAkey ca.key -CAcreateserial -days 825 \
      -extfile server.ext -out server.crt 2>/dev/null
    rm -f server.csr server.ext
    for name in $REDIRECT; do openssl verify -CAfile ca.crt -verify_hostname "$name" server.crt >/dev/null; done
  )
  echo "certificates in $CERTS (keep ca.key to yourself; it never goes to the tablet)"
}

remote() { $SSH rm "export ROOT='$ROOT' DIR='$DIR'; $*"; }
send() { $SSH rm "umask 077; cat > '$ROOT$DIR/$2.new' && mv '$ROOT$DIR/$2.new' '$ROOT$DIR/$2'" < "$1"; }

# Runs on the tablet. $1 = apply | undo, then: persist hash redirect-names -- blocked-names
read -r -d '' TABLET <<'EOS' || true
set -e
action=$1; persist=$2; hash=$3; shift 3
on_tablet() { [ -z "$ROOT" ]; }

# remove our lines from the files under $1 (a root directory)
strip() {
  for f in "$1/etc/hosts" "$1/etc/ssl/certs/ca-certificates.crt"; do
    if [ -f "$f" ] && grep -q '^# rml-proxy begin' "$f"; then
      sed '/^# rml-proxy begin/,/^# rml-proxy end/d' "$f" > "$f.rml" && cat "$f.rml" > "$f" && rm "$f.rml"
    fi
  done
  for link in "$1"/etc/ssl/certs/*.0; do
    [ "$(readlink "$link" 2>/dev/null)" = rml-ca.pem ] && rm "$link"
  done
  rm -f "$1/etc/ssl/certs/rml-ca.pem"
}

trust() {
  cp "$ROOT$DIR/ca.crt" "$1/etc/ssl/certs/rml-ca.pem"
  chmod 644 "$1/etc/ssl/certs/rml-ca.pem"
  [ -e "$1/etc/ssl/certs/$hash.0" ] || ln -s rml-ca.pem "$1/etc/ssl/certs/$hash.0"
  { echo '# rml-proxy begin'; cat "$ROOT$DIR/ca.crt"; echo '# rml-proxy end'; } >> "$1/etc/ssl/certs/ca-certificates.crt"
}

redirect() {
  etc=$1; shift
  {
    echo '# rml-proxy begin'
    while [ "$1" != -- ]; do echo "127.0.0.1 $1"; shift; done
    shift
    for name in "$@"; do echo "0.0.0.0 $name"; echo ":: $name"; done
    echo '# rml-proxy end'
  } >> "$etc/etc/hosts"
}

# With --persist the same changes are also written below the temporary layer over /etc.
LOWER=
open_rootfs() {
  if on_tablet; then
    mount -o remount,rw /
    mkdir -p /tmp/rml-root && mount --bind / /tmp/rml-root
    LOWER=/tmp/rml-root
    trap 'sync; umount /tmp/rml-root; mount -o remount,ro /; start_interface' EXIT
  else
    LOWER=$ROOT/lower
  fi
}

# The interface must never run while the redirects are missing, not even for a moment: it would reach
# reMarkable with your server's login, be refused, and unpair itself. It starts again however this ends.
start_interface() { if on_tablet; then systemctl start xochitl; fi; }
stop_interface() {
  on_tablet || return 0
  trap start_interface EXIT
  systemctl stop xochitl
}

UNIT=rml-proxy.service
if [ "$action" = apply ]; then
  if on_tablet; then
    # the proxy has to answer before anything is sent to it
    systemctl daemon-reload
    systemctl restart $UNIT
    sleep 2
    systemctl is-active --quiet $UNIT || { journalctl -u $UNIT --no-pager | tail -n 5; echo "the proxy did not start; nothing was changed"; exit 1; }
  fi
  stop_interface
  strip "$ROOT"
  trust "$ROOT"
  redirect "$ROOT" "$@"
  if [ "$persist" = 1 ]; then
    open_rootfs
    strip "$LOWER"; trust "$LOWER"; redirect "$LOWER" "$@"
    mkdir -p "$LOWER/usr/lib/systemd/system/multi-user.target.wants"
    cp "$ROOT/run/systemd/system/$UNIT" "$LOWER/usr/lib/systemd/system/$UNIT"
    ln -sf ../$UNIT "$LOWER/usr/lib/systemd/system/multi-user.target.wants/$UNIT"
  fi
else
  stop_interface
  strip "$ROOT"
  if [ "$persist" = 1 ]; then
    open_rootfs
    strip "$LOWER"
    rm -f "$LOWER/usr/lib/systemd/system/$UNIT" "$LOWER/usr/lib/systemd/system/multi-user.target.wants/$UNIT"
  fi
  if on_tablet; then systemctl stop $UNIT 2>/dev/null || true; fi
  rm -f "$ROOT/run/systemd/system/$UNIT"
  rm -rf "$ROOT$DIR"
  if on_tablet; then systemctl daemon-reload; fi
fi
# started only now: programs read the certificate store when they start
start_interface
EOS

case $command in
  certs)
    make_certs
    ;;
  install)
    [[ $server =~ ^(https://[A-Za-z0-9.-]+(:[0-9]+)?|http://(127\.0\.0\.1|localhost)(:[0-9]+)?)/?$ ]] ||
      { echo "--server needs https://host (or http://127.0.0.1:port)" >&2; exit 2; }
    [ -f "$PROGRAM" ] || { echo "build the proxy first: bash tablet/proxy/build.sh" >&2; exit 1; }
    if [ -z "${RM_NO_BACKUP:-}" ] && ! ls "$BACKUPS"/*/SHA256SUMS >/dev/null 2>&1; then
      echo "no backup found in $BACKUPS. Run tablet/tools/backup-library.sh first." >&2
      exit 1
    fi
    make_certs
    hash=$(openssl x509 -hash -noout -in "$CERTS/ca.crt")
    remote "mkdir -p \"\$ROOT\$DIR\" \"\$ROOT/run/systemd/system\""
    send "$PROGRAM" rml-proxy
    send "$CERTS/server.crt" server.crt
    send "$CERTS/server.key" server.key
    send "$CERTS/ca.crt" ca.crt
    send "$(dirname "$0")/../proxy/update-guard.sh" update-guard.sh
    remote "chmod 700 \"\$ROOT\$DIR/rml-proxy\""
    # RML_UPDATE_CONF: the output of "node src/main.ts update-keys" on the server; turns updates on
    [ -z "${RML_UPDATE_CONF:-}" ] || send "$RML_UPDATE_CONF" ../update.conf
    $SSH rm "cat > '$ROOT/run/systemd/system/rml-proxy.service'" <<UNIT
[Unit]
Description=reMarkablyLocal: forwards reMarkable's names to your server
RequiresMountsFor=/home/root
After=network.target
Before=xochitl.service

[Service]
ExecStartPre=-/bin/sh $DIR/update-guard.sh
ExecStart=$DIR/rml-proxy --cert $DIR/server.crt --key $DIR/server.key --upstream $server --sync-on-save /home/root/.local/share/remarkable/xochitl --updates ${DIR%/proxy}
Restart=always
RestartSec=5

[Install]
WantedBy=multi-user.target
UNIT
    printf '%s\n' "$TABLET" | remote "sh -s -- apply $persist $hash $REDIRECT -- $BLOCK"
    echo "installed. Pair the tablet again and approve its code on the server: node src/main.ts approve <code>"
    ;;
  block)
    # Only ever adds lines, so the redirects are never missing and the interface keeps running.
    printf '%s\n' 'set -e
      add() {
        missing=
        for name in "$@"; do grep -qF " $name" "$f" || missing="$missing $name"; done
        [ -n "$missing" ] || return 0
        { echo "# rml-proxy begin"
          for name in $missing; do echo "0.0.0.0 $name"; echo ":: $name"; done
          echo "# rml-proxy end"; } >> "$f"
        echo "blocked in $f:$missing"
      }
      grep -q "^# rml-proxy begin" "$ROOT/etc/hosts" || { echo "not installed"; exit 1; }
      f="$ROOT/etc/hosts"; add "$@"
      if [ -f "$ROOT/usr/lib/systemd/system/rml-proxy.service" ] && [ -z "$ROOT" ]; then
        mount -o remount,rw /
        mkdir -p /tmp/rml-root && mount --bind / /tmp/rml-root
        trap "sync; umount /tmp/rml-root; mount -o remount,ro /" EXIT
        f=/tmp/rml-root/etc/hosts; add "$@"
      fi' | remote "sh -s -- $BLOCK"
    ;;
  revert)
    # also undoes a --persist install if there is one
    persisted=$(remote "test -f \"\$ROOT/usr/lib/systemd/system/rml-proxy.service\" -o -f \"\$ROOT/lower/usr/lib/systemd/system/rml-proxy.service\" && echo 1 || echo 0")
    printf '%s\n' "$TABLET" | remote "sh -s -- undo $persisted -"
    echo "reverted"
    ;;
  status)
    remote 'systemctl is-active rml-proxy 2>/dev/null; sed -n "/^# rml-proxy begin/,/^# rml-proxy end/p" "$ROOT/etc/hosts"; journalctl -u rml-proxy --no-pager 2>/dev/null | tail -n 8; true'
    ;;
  *)
    sed -n '2,13p' "$0"
    exit 2
    ;;
esac
