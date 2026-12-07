#!/bin/bash
# Pull API paths and hosts out of every cloud-touching tablet binary.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; cd "$ROOT/tablet"
for b in xochitl rm-sync user-authenticator-cli mdm-agent crashuploader fakeupdateengine_service; do
  echo "== $b"
  strings -n 5 "bin/$b" | grep -oE '(https?://[A-Za-z0-9.%{}_-]+)?/(sync|gentree|doc|token|api|v[0-9]|notifications|screenshare|convert|integrations|analytics|search|retail|devices|user|users|auth|mdm|calendar|ws|hwr|semantic|share|methods|subscription|feature|discovery|service)[A-Za-z0-9/{}%._:-]*' \
    | grep -vE '\.(cpp|h|so|qml|rs)$|^/usr|^/home|^/sys|^/proc|^/dev' | sort -u | tr '\n' ' '
  echo
done > analysis/api-paths.txt
cat analysis/api-paths.txt
