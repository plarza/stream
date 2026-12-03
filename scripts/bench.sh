#!/bin/zsh
# What the Mac app costs while it sits there, in CPU time: not playing, playing with its window open,
# playing with the app hidden, and stopped with the app hidden. It plays a library of silent songs whose
# titles are too long for the player bar, from the Release build (APP=<path> for another), as the demo
# does (scripts/demo.py), never touching the Stream you use. Writes JSON to the path given
# (default build/bench.json) and prints it. Takes about three minutes a run.
set -eu
set -o pipefail
cd "$(dirname "$0")/.."
OUT="${1:-build/bench.json}"
APP="${APP:-build/Build/Products/Release/Stream.app}"
if [[ -z "${APP_GIVEN:-}" && ! -d "$APP" ]]; then
  scripts/build-core.sh
  xcodegen generate >/dev/null
  xcodebuild -project Stream.xcodeproj -scheme Stream-macOS -configuration Release -destination 'platform=macOS' \
    -derivedDataPath build build | grep -E 'error:' && exit 1
fi
APP="$(cd "$APP" && pwd -P)"
LIB="$PWD/build/bench/Music"
ARTIST="Bench Artist"
ALBUM="A Record Whose Name Is Far Too Long to Fit in the Player Bar"
if [[ ! -d "$LIB" ]]; then
  folder="$LIB/$ARTIST - $ALBUM"
  mkdir -p "$folder"
  ffmpeg -loglevel error -f lavfi -i "color=c=0x3a6ea5:s=600x600" -frames:v 1 "$folder/cover.jpg"
  for n in 1 2 3; do
    ffmpeg -loglevel error -f lavfi -i "anullsrc=r=44100:cl=stereo" -t 300 -c:a flac -sample_fmt s16 \
      -metadata "title=Song $n, Whose Title Goes On Long Enough That the Bar Has to Scroll It" \
      -metadata "artist=$ARTIST" -metadata "album=$ALBUM" -metadata "album_artist=$ARTIST" -metadata "track=$n" \
      "$folder/1-0$n Song $n.flac"
  done
fi
# The core's id for the album (core/src/db.rs): blake3 of the artist key, then the album, lowercased.
ID=$(uv run --quiet --with blake3 python -I -c '
import blake3, sys
h = blake3.blake3()
for p in ["".join(c for c in sys.argv[1] if c.isalnum()).lower(), sys.argv[2].lower().strip()]:
    h.update(p.encode()); h.update(b"\0")
print("local:album:" + h.hexdigest()[:16])' "$ARTIST" "$ALBUM")
DONE="$(getconf DARWIN_USER_TEMP_DIR)links-done"

cpu() { ps -o time= -p "$1" | awk '{n = split($1, t, ":"); print (n == 3 ? t[1] * 3600 + t[2] * 60 + t[3] : t[1] * 60 + t[2])}'; }
# CPU seconds per minute over `seconds`, the app left alone.
measure() {
  local a=$(cpu "$1")
  sleep "$2"
  python3 -c "print(round(($(cpu "$1") - $a) * 60 / $2, 2))"
}
launch() {
  pkill -f "$APP/Contents/MacOS/Stream" || true
  rm -f "$DONE"
  open -g -n --env SAMPLE_ACCOUNT=1 "$APP" --args -musicFolder "$LIB" -uiTesting YES -signInAnswered YES "$@"
  for _ in {1..300}; do pgrep -n -f "$APP/Contents/MacOS/Stream" >/dev/null && break; sleep 0.1; done
  pgrep -n -f "$APP/Contents/MacOS/Stream"
}
hide() { osascript -e "tell application \"System Events\" to set visible of (first process whose unix id is $1) to false" >/dev/null; }

pid=$(launch)
sleep 12
idle=$(measure "$pid" 30)
hide "$pid"
sleep 3
idle_hidden=$(measure "$pid" 30)
pid=$(launch -url "network-aza-stream://play?id=$ID")
for _ in {1..300}; do [[ -e "$DONE" ]] && break; sleep 0.1; done
sleep 5
playing=$(measure "$pid" 30)
hide "$pid"
sleep 3
playing_hidden=$(measure "$pid" 30)
pkill -f "$APP/Contents/MacOS/Stream" || true
display=$(swift -e 'import CoreGraphics; print(CGDisplayIsAsleep(CGMainDisplayID()) != 0 ? "asleep" : "awake")')
mkdir -p "$(dirname "$OUT")"
cat > "$OUT" <<JSON
{"cpu s per min, not playing, window open": $idle, "cpu s per min, not playing, hidden": $idle_hidden,
 "cpu s per min, playing, window open": $playing, "cpu s per min, playing, hidden": $playing_hidden, "display": "$display"}
JSON
cat "$OUT"
