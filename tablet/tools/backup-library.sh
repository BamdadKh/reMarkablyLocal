#!/bin/bash
# Backs up the tablet's notebooks and documents and checks the copy against the tablet.
# Read-only on the tablet. Don't write on it while this runs.
# Run from WSL:  bash tablet/tools/backup-library.sh [folder]     (default ~/remarkable-backups)
# The login tokens are not part of it. Keep backups out of the repository and out of synced folders.
set -euo pipefail
umask 077
SSH=${RM_SSH:-ssh}
REMOTE=${RM_REMOTE:-/home/root/.local/share/remarkable}
OUT="${1:-$HOME/remarkable-backups}/$(date +%Y-%m-%d_%H%M%S)"
mkdir -p "$OUT/files"

sums() { $SSH rm "cd '$REMOTE' && find xochitl -type f -exec sha256sum {} +" | LC_ALL=C sort -k 2; }

echo "reading checksums on the tablet ..."
sums > "$OUT/SHA256SUMS"
echo "copying $(wc -l < "$OUT/SHA256SUMS") files ..."
$SSH rm "tar -C '$REMOTE' -cf - xochitl" > "$OUT/xochitl.tar"
tar -C "$OUT/files" -xf "$OUT/xochitl.tar"

echo "checking the copy ..."
(cd "$OUT/files" && sha256sum --quiet -c ../SHA256SUMS)
if ! sums | cmp -s - "$OUT/SHA256SUMS"; then
  echo "FAILED: the tablet's files changed during the backup. Run it again without using the tablet." >&2
  exit 1
fi
echo "backup verified: $OUT"
