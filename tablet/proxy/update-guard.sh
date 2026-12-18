#!/bin/sh
# Run by systemd before the proxy starts. A new proxy that has not yet reached the server has three
# tries; after that the one it replaced comes back.
cd "$(dirname "$0")" || exit 0
[ -f trial ] || exit 0
tries=$(($(cat trial) + 1))
if [ "$tries" -gt 3 ] && [ -f rml-proxy.old ]; then
  mv -f rml-proxy.old rml-proxy
  rm -f trial
else
  echo "$tries" > trial
fi
