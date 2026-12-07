#!/bin/bash
# Classify the rootfs: reMarkable-proprietary ELFs vs upstream, and cloud hosts per file.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; FS="$ROOT/tablet/rootfs"; OUT="$ROOT/tablet/analysis"; mkdir -p "$OUT"
cd "$FS"
: > "$OUT/proprietary-elfs.txt"; : > "$OUT/cloud-hosts-by-file.txt"
find usr etc bin sbin lib -type f 2>/dev/null | while read -r f; do
  head -c4 "$f" 2>/dev/null | grep -q $'\x7fELF' || continue
  s=$(strings -n 5 "$f")
  if echo "$s" | grep -qiE "remarkable|xochitl|xofm|codex"; then echo "$f $(stat -c%s "$f")" >> "$OUT/proprietary-elfs.txt"; fi
  h=$(echo "$s" | grep -oiE "[a-z0-9.-]*(remarkable\.(com|engineering|cloud)|appspot\.com|memfault\.com)[a-z0-9/._-]*" | sort -u | tr '\n' ' ')
  [ -n "$h" ] && echo "$f: $h" >> "$OUT/cloud-hosts-by-file.txt"
done
grep -rlIiE "remarkable\.(com|engineering)|appspot\.com|memfault" etc usr/share usr/lib/systemd usr/bin usr/sbin 2>/dev/null | sed 's/^/text: /' >> "$OUT/cloud-hosts-by-file.txt"
wc -l "$OUT"/*.txt
