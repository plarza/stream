#!/bin/sh
# Install this commit on this Mac (~/Applications) and on the iPhone: deploy.sh [mac|phone]
set -eu
set -o pipefail
cd "$(dirname "$0")/.."
made() { [ "$(cat "build/ship/commit-$1" 2>/dev/null)" = "$(git rev-parse HEAD)" ] || scripts/package.sh "$1"; }
mac() {
  made mac
  app="$HOME/Applications/Stream.app"
  pkill -f "$app/Contents/MacOS/Stream" || true
  # The one before is kept by its build number, to go back to: move it back over this one.
  if [ -d "$app" ]; then
    before="build/before/$(plutil -extract CFBundleVersion raw "$app/Contents/Info.plist")"
    if [ -e "$before" ]; then rm -rf "$app"; else mkdir -p "$before" && mv "$app" "$before/"; fi
  fi
  ditto build/ship/Stream.app "$app"
  echo "Installed $app; those before are in build/before"
}
phone() {
  made phone
  "${STD:-../std}/scripts/phone.sh" build/ship/Stream.xcarchive/Products/Applications/Stream.app
}
case "${1:-both}" in mac) mac ;; phone) phone ;; *) mac; phone ;; esac
