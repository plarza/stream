#!/bin/sh
# The interface without the app: `shots OUT` draws its screens, `records OUT` coloured pressings, `bench` times frames, `window` paces them on this screen, `web` builds it for Chrome into build/web,
# `check` does what went wrong once; `robot [N]` opens all there is at every size and holds it against what every app promises; `play N [SEED]` does N random things under the sanitizers.
set -e
cd "$(dirname "$0")/../.."
export ENGINE="${ENGINE:-$PWD/.deps/std/engine}"
if [ "$1" = web ]; then exec "$ENGINE/web.sh" build/web "$ENGINE/assets/covers" -Iui -Icore -Itests/ui ui/*.c tests/ui/fake.c tests/ui/web.c; fi
B=build/ui; S=-O2; case "$1" in play | check | build) B=build/ui-play && S="-O2 -fsanitize=address,undefined -fno-sanitize-recover=undefined";; esac
mkdir -p $B; "$ENGINE/build.sh"
same=; [ "$(cat $B/engine 2>/dev/null)" = "$ENGINE" ] && same=1; echo "$ENGINE" > $B/engine   # another copy of the engine: nothing made with the last one counts
I="-I$ENGINE/tests -I$ENGINE/src -I$ENGINE/hosts -Iui -Icore -Itests/ui"
for f in ui/*.c tests/ui/fake.c "$ENGINE"/src/*.c "$ENGINE/tests/robot.c"; do o=$B/$(basename "$f").o; all="$all $o"; [ "$same" ] && [ "$o" -nt "$f" ] && [ -z "$(find ui core/stream_core.h "$ENGINE/src" -name '*.h' -newer "$o")" ] || clang -std=gnu23 -g $S -Wall -Wextra $I -c "$f" -o "$o" & jobs="$jobs $!"; done
for f in tests/ui/main.m "$ENGINE/hosts/metal.m" "$ENGINE/hosts/view.m" "$ENGINE/hosts/words.m" "$ENGINE/hosts/pictures.m"; do o=$B/$(basename "$f").o; all="$all $o"; [ "$same" ] && [ "$o" -nt "$f" ] && [ -z "$(find tests/ui ui core/stream_core.h "$ENGINE/src" "$ENGINE/hosts" '(' -name '*.h' -o -name 'hands.m' ')' -newer "$o")" ] || clang -std=gnu23 -fobjc-arc -g $S -Wno-everything $I -c "$f" -o "$o" & jobs="$jobs $!"; done
for j in $jobs; do wait $j; done
[ "$same" ] && [ -x $B/main ] && [ -z "$(find $all -newer $B/main)" ] || clang $S -o $B/main $all -framework Metal -framework Foundation -framework CoreGraphics -framework CoreText -framework ImageIO -framework UniformTypeIdentifiers -framework QuartzCore -framework AppKit
if [ "$1" = build ]; then exec "$0" built; fi   # and the one without the sanitizers
[ "$1" = built ] && exit 0
if [ "$1" = robot ]; then for i in 0 1 2 3 4 5 6; do $B/main robot "${2:-256}" $i > $B/robot.$i & jobs_="$jobs_ $!"; done; bad=0; for j in $jobs_; do wait $j || bad=1; done; cat $B/robot.?; exit $bad; fi
if [ "$1" = shots ]; then $B/main shots "$2" & $B/main shots "$2" window; wait $!; exit; fi
exec $B/main "$@"
