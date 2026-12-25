#!/bin/sh
# What the core costs, against the core of the app before it, under the same scenes (bench/src/scenes.rs): playing,
# paused, from tap to sound, reading a library, finding a new song. No audio device, account or network; the songs are
# invented. Prints a line of JSON per scene, before and after in turn. Pass scene names for some of them: play pause tap library.
set -eu
cd "$(dirname "$0")/.."
./deps.sh
music=$PWD/target/bench-music
if [ ! -d "$music" ]; then
  mkdir -p "$music.new"
  # Five minutes each of tones and noise, so there is something to decode: 44.1 kHz, as most music is.
  for n in 1 2 3; do
    ffmpeg -nostdin -loglevel error -f lavfi -i "sine=frequency=$((110 * n)):sample_rate=44100:duration=300" \
      -f lavfi -i "anoisesrc=colour=pink:amplitude=0.25:sample_rate=44100:duration=300:seed=$n" \
      -filter_complex "[0][1]amerge=inputs=2" -t 300 -ac 2 -c:a flac -sample_fmt s16 \
      -metadata "title=Song $n" -metadata "artist=Bench" -metadata "album=Long" -metadata "track=$n" "$music.new/$n.flac"
  done
  mv "$music.new" "$music"
fi
cargo build --quiet --release --locked -p stream-bench
cargo build --quiet --release --manifest-path bench/before/Cargo.toml
for i in $(seq "${ROUNDS:-1}"); do
  bench/before/target/release/stream-bench-before "$music" "$@"
  target/release/stream-bench "$music" "$@"
done
