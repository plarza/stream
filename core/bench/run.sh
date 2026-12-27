#!/bin/sh
# What the core costs, on a copy of a library: `bench/run.sh <data folder>`, whose stream.db is only read. Playing goes by
# the clock and costs next to nothing, so it plays beside the rest: about 20 seconds in all. Needs ffmpeg.
set -eu
cd "$(dirname "$0")/.."
from=$1
music=$PWD/build/bench-music
if [ ! -d "$music" ]; then
  # A minute each of tones and noise, so there is something to decode.
  mkdir -p "$music.new"
  for n in 1 2 3; do
    ffmpeg -nostdin -loglevel error -f lavfi -i "sine=frequency=$((110 * n)):sample_rate=44100:duration=64" \
      -f lavfi -i "anoisesrc=colour=pink:amplitude=0.25:sample_rate=44100:duration=64:seed=$n" \
      -filter_complex "[0][1]amerge=inputs=2" -t 64 -ac 2 -c:a flac -sample_fmt s16 \
      -metadata "title=Song $n" -metadata "artist=Bench" -metadata "album=Long" -metadata "track=$n" "$music.new/$n.flac" &
  done
  wait
  mv "$music.new" "$music"
fi
make -s WHO=bench build/bench-release/bench
folder=$(mktemp -d)
trap 'rm -rf "$folder"' EXIT
chmod 700 "$folder"
run() { # scene, folder
  printf '%-7s %s\n' "$1" "$(build/bench-release/bench "$1" "$2" "$music")"
}
mkdir -p "$folder/data" "$folder/play"
cp "$from"/stream.db* "$folder/data/"
run play "$folder/play" > "$folder/play.txt" &
# Opened once before it counts, so that bringing the file up to date isn't measured.
run open "$folder" > /dev/null
for scene in open open open lists search; do run $scene "$folder"; done
wait
cat "$folder/play.txt"
