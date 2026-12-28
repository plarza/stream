#!/bin/sh
# Builds what ships from this commit, and installs or uploads nothing: package.sh mac [BUILD] the signed Mac app,
# package.sh phone [BUILD] the signed iPhone archive, in build/ship. Without a build number it uses a timestamp.
#   iPhone to TestFlight: scripts/testflight.sh     Mac: scripts/deploy.sh
set -eu
set -o pipefail
cd "$(dirname "$0")/.."
[ -z "$(git status --porcelain)" ] || { echo "commit first: what ships is a commit"; exit 1; }
ASC_KEY_ID="${ASC_KEY_ID:-JH8H9T3AN9}"
ASC_ISSUER_ID="${ASC_ISSUER_ID:-570b1823-77bf-407c-b0a6-8b4c726f5741}"
AUTH="-allowProvisioningUpdates -authenticationKeyPath $HOME/.appstoreconnect/private_keys/AuthKey_$ASC_KEY_ID.p8 -authenticationKeyID $ASC_KEY_ID -authenticationKeyIssuerID $ASC_ISSUER_ID"
WHAT="$1"
BUILD="${2:-$(date +%Y%m%d%H%M)}"
OUT=build/ship; mkdir -p "$OUT"
./deps.sh
xcodegen generate >/dev/null
if [ "$WHAT" = mac ]; then
xcodebuild -project Stream.xcodeproj -scheme Stream-macOS -configuration Release -destination 'platform=macOS,arch=arm64' \
  -skipPackagePluginValidation -derivedDataPath build/rel CURRENT_PROJECT_VERSION="$BUILD" $AUTH build | grep -E 'error:|BUILD'
rm -rf "$OUT/Stream.app"  # a file that is gone from the app would stay
ditto build/rel/Build/Products/Release/Stream.app "$OUT/Stream.app"
codesign --verify --deep --strict "$OUT/Stream.app"
else
xcodebuild -project Stream.xcodeproj -scheme Stream-iOS -configuration Release -destination 'generic/platform=iOS' \
  -skipPackagePluginValidation -archivePath "$OUT/Stream.xcarchive" CURRENT_PROJECT_VERSION="$BUILD" $AUTH archive | grep -E 'error:|ARCHIVE'
codesign --verify --deep --strict "$OUT/Stream.xcarchive/Products/Applications/Stream.app"
fi
git rev-parse HEAD > "$OUT/commit-$WHAT"
echo "Stream $BUILD for the $WHAT, commit $(cut -c1-7 "$OUT/commit-$WHAT"), in $OUT"
