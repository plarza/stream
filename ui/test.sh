#!/bin/sh
# Stream's interface without the app: its screens drawn into a folder, or random gestures under the address and undefined-behaviour checks.
#   ui/test.sh OUT_DIR        ui/test.sh --play 20000        ENGINE: aza's engine, .deps/ui/engine unless set
set -e
cd "$(dirname "$0")"; export ENGINE="${ENGINE:-$(cd ../.deps/ui/engine && pwd)}"; B=../build/ui; mkdir -p $B; [ "$1" = --play ] && S="-O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined" || S=-O2
"$ENGINE/build.sh" >/dev/null
for f in stream.c "$ENGINE"/src/*.c; do clang -std=gnu23 -g $S -Wall -Wextra -Wno-misleading-indentation -I"$ENGINE/src" -c "$f" -o $B/$(basename "$f").o & jobs="$jobs $!"; done
for f in test.m "$ENGINE/hosts/metal.m"; do clang -std=gnu23 -fobjc-arc -g $S -Wno-everything -I"$ENGINE/src" -I"$ENGINE/hosts" -I"$ENGINE/demo" -c "$f" -o $B/$(basename "$f").o & jobs="$jobs $!"; done
for j in $jobs; do wait $j; done
clang $S -o $B/test $B/*.o -framework Metal -framework Foundation -framework CoreGraphics -framework CoreText -framework ImageIO -framework UniformTypeIdentifiers
$B/test "$@"
