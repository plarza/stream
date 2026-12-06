#!/bin/sh
# The app icon's one source is Shared/AppIcon.icon. This renders every other copy of it,
# and Xcode runs it before each build, so a new icon reaches all of them.
set -eu
cd "$(dirname "$0")/.."
ictool="/Applications/Xcode.app/Contents/Applications/Icon Composer.app/Contents/Executables/ictool"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
"$ictool" Shared/AppIcon.icon --export-image --output-file "$tmp/icon.png" \
  --platform iOS --rendition Default --width 1024 --height 1024 --scale 1 >/dev/null

# put <icon> <size> <file>: writes the file only when it changes, so a build leaves git clean.
put() {
  magick "$tmp/$1.png" -resize "$2x$2" -strip -depth 8 "$tmp/out.png"
  cmp -s "$tmp/out.png" "$3" || cp "$tmp/out.png" "$3"
}
put icon 256 iOS/Assets.xcassets/Icon.imageset/icon.png
put icon 256 macOS/Assets.xcassets/Icon.imageset/icon.png
put icon 256 docs/icon.png
