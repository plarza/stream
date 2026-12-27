#!/bin/sh
# Holds the C services against the Rust core's. `make.sh vectors` and `make.sh tour` write c/tests/services/vectors.txt
# and tour.txt; `make.sh wide 4000` compares so many more of each kind, and keeps none.
# `make.sh time`: both fetch the same songs from the same servers.
#
# The Rust is a copy with nothing changed but where Spotify's servers are, what they sign with, and what is private.
set -e
cd "$(dirname "$0")"
root=../../..
registry=$(ls -d "$HOME"/.cargo/registry/src/*/librespot-metadata-0.8.0)
rm -rf made && mkdir made
cp -R $root/core/src made/core
cp -R $root/vendor/librespot-core made/librespot-core
cp -R "$registry" made/librespot-metadata
python3 - <<'P'
import re

def change(path, *pairs):
    text = open(path).read()
    for old, new in pairs:
        assert old in text, (path, old)
        text = text.replace(old, new)
    open(path, "w").write(text)

world = 'std::env::var("WORLD").unwrap()'
core = "made/librespot-core/src/"
change(core + "apresolve.rs", ('.uri("https://apresolve.spotify.com/', f'.uri(format!("{{}}/resolve/?type=accesspoint&type=dealer&type=spclient", {world})) //'))
change(core + "login5.rs", ('.uri("https://login5.spotify.com/v3/login")', f'.uri(format!("{{}}/login5", {world}))'))
change(core + "spclient.rs", ('.uri("https://clienttoken.spotify.com/v1/clienttoken")', f'.uri(format!("{{}}/client-token", {world}))'), ('format!("https://{}:{}"', 'format!("http://{}:{}"'))
change(core + "lib.rs", ("mod connection;", "pub mod connection;"))
change(core + "connection/mod.rs", ("mod handshake;", "pub mod handshake;"))
change(core + "connection/handshake.rs", ("fn compute_keys", "pub fn compute_keys"))
key = open("../../tests/services/key.h").read()
bytes_ = re.findall(r"0x[0-9a-f]{2}", key)[12:12 + 256]
text = open(core + "connection/handshake.rs").read()
start = text.index("const SERVER_KEY")
end = text.index("];", start)
text = text[:start] + "const SERVER_KEY: [u8; 256] = [" + ", ".join(bytes_) + text[end:]
open(core + "connection/handshake.rs", "w").write(text)
change("made/core/spotify/librespot.rs", ('.post("https://api-partner.spotify.com/pathfinder/v2/query")', f'.post(format!("{{}}/partner", {world}))'), ("fn song(", "pub fn song("), ("fn image(", "pub fn image("))
change("made/librespot-metadata/src/audio/item.rs", ("fn available_for_user(", "pub fn available_for_user("))
P
cargo build --release -j4 --quiet
oracle=target/release/services-oracle
tests=../../tests/services
case "$1" in
  vectors) $oracle vectors 16 > $tests/vectors.txt ;;
  wide)
    $oracle vectors "$2" > made/wide.txt
    make -s -C ../.. build/services-release/tests/services WHO=services PARTS=services AZA_PARTS=
    STREAM_VECTORS="$PWD/made/wide.txt" ../../build/services-release/tests/services vectors ;;
  time)
    make -s -C ../.. build/services-release/tests/services WHO=services PARTS=services AZA_PARTS=
    mkfifo made/stop
    ../../build/services-release/tests/services serve 48125 48126 < made/stop > made/asked.txt &
    exec 3> made/stop
    while ! grep -q ready made/asked.txt; do sleep 0.1; done
    WORLD=http://127.0.0.1:48125 /usr/bin/time -l $oracle time 2>&1 | grep -E "Rust|panicked|unwrap|user|maximum resident"
    ../../build/services-release/tests/services time 48125
    echo stop >&3
    wait ;;
  tour)
    make -s -C ../.. build/services-release/tests/services WHO=services PARTS=services AZA_PARTS=
    mkfifo made/stop
    ../../build/services-release/tests/services serve 48123 48124 < made/stop > made/asked.txt &
    exec 3> made/stop
    while ! grep -q ready made/asked.txt; do sleep 0.1; done
    WORLD=http://127.0.0.1:48123 $oracle tour > made/told.txt
    echo stop >&3
    wait
    { cat made/told.txt; echo '--- asked'; grep -v '^ready$' made/asked.txt; } > $tests/tour.txt ;;
esac
