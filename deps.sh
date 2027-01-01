#!/bin/sh
# Unpacks aza std, what our apps share, at the commit in deps.lock into .deps/std (ignored): azalab-1 gets only this folder. From the checkout beside this one, or from the forge. Usage: ./deps.sh [latest]
set -eu
cd "$(dirname "$0")"
[ ! -L .deps ] || exit 0                                    # laid out already, by Nix
repos=${AZA_REPOS:-..}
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
  # Only what is another is written, stamped now: builds go by time, and what stayed as it was needn't be compiled again.
  new=$3.new; rm -rf "$new"; mkdir -p "$new" "$3"
  git -C "$from" archive "$2" | tar -xm -C "$new"
  rsync -rlpc --delete --exclude=/.rev "$new/" "$3/"
  rm -rf "$new"; echo "$2" > "$3/.rev"
}
while read -r name rev; do unpack "$name" "$rev" ".deps/$name"; done < deps.lock
# AzaUI takes a package called `protocol` for its AzaKit: here that is the one in C.
mkdir -p .deps/kit && ln -sfn ../std/c/swift .deps/kit/protocol
