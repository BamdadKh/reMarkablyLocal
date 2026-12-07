#!/bin/bash
# Windows git cannot read WSL symlinks: replace every symlink under tablet/src with a copy of its
# target (resolved inside tablet/rootfs for absolute targets) and record it in tablet/src/SYMLINKS.txt.
cd "$(dirname "$0")/.."
list=src/SYMLINKS.txt
find src -type l | sort | while read -r l; do
  t=$(readlink "$l")
  case $t in /*) real=rootfs$t ;; *) real=$(dirname "$l")/$t ;; esac
  echo "$l -> $t" >> "$list.new"
  rm "$l"
  if [ -f "$real" ]; then cp -L "$real" "$l"; else echo "(symlink to $t; target not in dump)" > "$l"; fi
done
[ -f "$list.new" ] && { cat "$list.new" >> "$list"; rm "$list.new"; sort -u -o "$list" "$list"; }
cat "$list" 2>/dev/null
