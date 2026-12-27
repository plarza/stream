#!/bin/sh
# The C core and the Rust one under the same scenes, on a copy of a library: `bench/run.sh <data folder>`, whose
# stream.db is only read. Playing goes by the clock and costs next to nothing, so both play beside the rest: about 20
# seconds in all. Needs Rust and ffmpeg.
set -eu
cd "$(dirname "$0")/.."
from=$1
music=$PWD/../target/bench-music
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
[ -x oracle/bench/target/release/bench-oracle ] || cargo build -q --release -j4 --manifest-path oracle/bench/Cargo.toml
folder=$(mktemp -d)
trap 'rm -rf "$folder"' EXIT
chmod 700 "$folder"
run() { # who, scene, folder
  case $1 in rust) program=oracle/bench/target/release/bench-oracle ;; c) program=build/bench-release/bench ;; esac
  printf '%-5s %-7s %s\n' "$1" "$2" "$($program "$2" "$3" "$music")"
}
for who in rust c; do
  mkdir -p "$folder/$who/data" "$folder/$who-play"
  cp "$from"/stream.db* "$folder/$who/data/"
  run $who play "$folder/$who-play" > "$folder/$who-play.txt" &
done
# Opened once before it counts, so that bringing the file up to date isn't measured.
for who in rust c; do run $who open "$folder/$who" > /dev/null; done
for scene in open open open lists search; do
  for who in rust c; do run $who $scene "$folder/$who"; done
done
wait
cat "$folder/rust-play.txt" "$folder/c-play.txt"
