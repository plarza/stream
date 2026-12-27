#!/bin/sh
# Unpacks our shared repositories, protocol and ui, at the commits in deps.lock into .deps/ (ignored): azalab-1 gets
# only this folder. From the checkouts beside this one, or from the forge. Usage: ./deps.sh [latest]
set -eu
cd "$(dirname "$0")"
repos=..
if [ "${1:-}" = latest ]; then
  while read -r name _; do echo "$name $(git -C "$repos/$name" rev-parse main)"; done < deps.lock > .deps.new; mv .deps.new deps.lock
fi
unpack() { # repo, commit, folder
  [ "$(cat "$3/.rev" 2>/dev/null || true)" = "$2" ] && return
  from=$repos/$1
  if ! git -C "$from" cat-file -e "$2" 2>/dev/null; then
    from=.deps/.forge/$1; [ -d "$from" ] || git clone -q --bare "https://git.aza.network/aza/$1" "$from"
    git -C "$from" fetch -q origin "$2"
  fi
  rm -rf "$3"; mkdir -p "$3"
  git -C "$from" archive "$2" | tar -xm -C "$3"  # stamped now: cargo goes by time
  echo "$2" > "$3/.rev"
}
while read -r name rev; do unpack "$name" "$rev" ".deps/$name"; done < deps.lock
# AzaUI takes a package called `protocol` for its AzaKit: here that is the one in C.
mkdir -p .deps/kit && ln -sfn ../protocol/c/swift .deps/kit/protocol

# Today's core, for the bench to hold this one against.
before=2667189
if [ ! -e .deps/before/core/Cargo.toml ]; then
  rm -rf .deps/before; mkdir -p .deps/before
  git archive $before core | tar -xm -C .deps/before
fi
