#!/bin/sh
# Install the Mac app on this Mac (~/Applications). The iPhone gets builds
# through TestFlight only: scripts/testflight.sh.
set -eu
set -o pipefail
cd "$(dirname "$0")/.."
# What scripts/package.sh made of this commit, or that first.
[ "$(cat build/ship/commit 2>/dev/null)" = "$(git rev-parse HEAD)" ] || scripts/package.sh "$@"
app="$HOME/Applications/Stream.app"
pkill -f "$app/Contents/MacOS/Stream" || true
# The one before is kept, to go back to: move it back over this one.
if [ -d "$app" ]; then rm -rf build/before && mkdir -p build/before && mv "$app" build/before/; fi
ditto build/ship/Stream.app "$app"
echo "Installed $app; the one before is build/before/Stream.app"
