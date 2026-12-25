#!/bin/sh
# Unpacks aza-server, with the aza-store and aza it builds against, at the commits in deps.lock into
# .deps/ (ignored): they aren't published yet, and azalab-1 gets only this folder. Usage: server/deps.sh
set -eu
cd "$(dirname "$0")"
while read -r name rev; do
  # aza-server looks for the other two in its own folder.
  case $name in store|protocol) dir=.deps/server/.deps/$name ;; *) dir=.deps/$name ;; esac
  [ "$(cat "$dir/.rev" 2>/dev/null || true)" = "$rev" ] && continue
  rm -rf "$dir"; mkdir -p "$dir"
  git -C "../../$name" archive "$rev" | tar -xm -C "$dir"  # stamped now: cargo goes by time
  echo "$rev" > "$dir/.rev"
done < deps.lock
