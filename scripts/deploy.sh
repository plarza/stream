#!/bin/sh
# Install the Mac app on this Mac (~/Applications). The iPhone gets builds
# through TestFlight only: scripts/testflight.sh.
set -eu
set -o pipefail
cd "$(dirname "$0")/.."
# What scripts/package.sh made of this commit, or that first.
[ "$(cat build/ship/commit-mac 2>/dev/null)" = "$(git rev-parse HEAD)" ] || scripts/package.sh mac "$@"
app="$HOME/Applications/Stream.app"
pkill -f "$app/Contents/MacOS/Stream" || true
# The one before is kept by its build number, to go back to: move it back over this one.
if [ -d "$app" ]; then
  before="build/before/$(plutil -extract CFBundleVersion raw "$app/Contents/Info.plist")"
  if [ -e "$before" ]; then rm -rf "$app"; else mkdir -p "$before" && mv "$app" "$before/"; fi
fi
ditto build/ship/Stream.app "$app"
echo "Installed $app; those before are in build/before"
