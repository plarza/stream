#!/bin/zsh
# Stream's tests. None of them touches this Mac's mouse or keyboard.
#
#   scripts/test.sh          everything, side by side: before anything is shipped
#   scripts/test.sh quick    the core's, plain, and the interface's: while working
#   scripts/test.sh core     the core's, plain and under the address, undefined-behaviour and thread sanitizers,
#                            through the API the app calls, and the interface's
#   scripts/test.sh ui       the app's own, in the Simulator
#
# Every test is a process of its own and all of them share one pool (core/tests/run.c). What hasn't changed since it
# passed isn't run again; FRESH=1 runs it all the same. All of it is nice, so the Mac stays responsive (at
# utility priority macOS makes seven milliseconds of every one that is waited). Every stage has a budget, and one that runs over is killed and named.
set -eu
set -o pipefail
# Everything here, builds included, yields to whatever you're doing on the Mac.
[[ -n "${STREAM_TEST_LOW:-}" ]] || STREAM_TEST_LOW=1 exec nice -n 19 "$0" "$@"
cd "$(dirname "$0")/.."
T=$PWD/build/tests
START=$SECONDS
MODE=all
case "${1:-}" in quick | core | ui) MODE=$1; shift ;; esac
mkdir -p $T

# budget <seconds> <stage> <log> <command…>: runs the command into the log, killing it past the budget.
budget() {
  local secs=$1 stage=$2 log=$3; shift 3
  local t=$SECONDS
  "$@" >"$log" 2>&1 &
  local pid=$!
  # Its output goes nowhere: a leftover sleep holding the script's stdout would keep
  # `scripts/test.sh | tail` waiting out the whole budget after the stage finished.
  ( sleep "$secs"; kill -TERM $pid 2>/dev/null && pkill -TERM -P $pid 2>/dev/null ) >/dev/null 2>&1 &
  local watchdog=$!
  local rc=0
  wait $pid || rc=$?
  pkill -P $watchdog 2>/dev/null; kill $watchdog 2>/dev/null || true
  if (( SECONDS - t >= secs )); then
    echo "✗ $stage ran over its ${secs}s budget; see $log" >&2
    exit 1
  fi
  echo "· $stage $((SECONDS - t))s"
  return $rc
}
# changed <stamp> <paths…>: true when the stamp is missing or anything is newer.
changed() {
  local stamp=$1; shift
  [ ! -f "$stamp" ] || [ -n "$(find "$@" -newer "$stamp" -print -quit)" ]
}

fresh() { [[ -n "${FRESH:-}" ]] || changed "$@"; }
./deps.sh

core_build() {
  local sans=("") san name
  [[ $MODE == quick ]] || sans=("" address,undefined thread)
  mkdir -p core/build
  local pids=() names=()
  for san in "$sans[@]"; do
    name=${san:-plain}
    budget 256 "build, $name" $T/build-$name.log make -C core -s -j6 tests SAN=$san &
    pids+=($!) names+=($name)
  done
  for i in {1..$#pids}; do wait $pids[$i] || { grep -E 'error|warning' $T/build-$names[$i].log | head -20; return 1; }; done
  [ core/build/flush.dylib -nt core/tests/flush.c ] || xcrun clang -O2 -dynamiclib core/tests/flush.c -o core/build/flush.dylib
  [ core/build/run -nt core/tests/run.c ] || xcrun clang -std=gnu23 -O2 core/tests/run.c -o core/build/run
}
core_tests() {
  local programs=() t
  for t in core/tests/*.c; do
    t=${${t:t}:r}
    [[ $t == run || $t == flush ]] && continue
    programs+=(build/release/tests/$t)
    [[ $MODE == quick ]] && continue
    programs+=(build/address-undefined/tests/$t)
    # These two do one thing at a time: nothing for the thread sanitizer to see.
    [[ $t == mix || $t == tags ]] || programs+=(build/thread/tests/$t)
  done
  local passed=$T/.core-$MODE; [[ $MODE == all ]] && passed=$T/.core-core
  if fresh $passed core/${^programs} core/tests tests/library; then
    [[ $MODE == quick ]] || export LARGE=1
    (cd core && build/run build/times-$([[ $MODE == quick ]] && echo quick || echo core) $PWD/build/flush.dylib $programs) || { rm -f $passed; return 1; }
    touch $passed
  else echo "· the core is as it was when it passed"; fi
}
interface_build() {
  ! fresh $T/.interface ui tests/ui core/stream_core.h deps.lock || budget 256 "build, interface" $T/build-interface.log tests/ui/run.sh build || { grep -A4 error: $T/build-interface.log | head -20; return 1; }
}
interface() {
  if fresh $T/.interface ui tests/ui core/stream_core.h deps.lock; then
    budget 64 "interface" $T/interface.log sh -c 'tests/ui/run.sh check && tests/ui/run.sh whole' || { rm -f $T/.interface; tail -20 $T/interface.log; return 1; }
    touch $T/.interface
  else echo "· the interface is as it was when it passed"; fi
}
robot() {
  # Somebody who has all day opens all there is, at seven sizes, and a list moves as the system's do.
  if fresh $T/.robot ui tests/ui core/stream_core.h deps.lock; then
    local e=.deps/std/engine
    budget 100 "robot" $T/robot.log tests/ui/run.sh robot 160 || { rm -f $T/.robot; grep -v '^[0-9]' $T/robot.log | head -40; return 1; }
    clang -std=gnu23 -fobjc-arc -w -I$e/src $e/tests/scroll.m $e/src/*.c -framework AppKit -o $T/scroll && $T/scroll || return 1
    touch $T/.robot
  else echo "· the robot found nothing the last time, and nothing changed"; fi
}

app_build() {
  # Its own simulator, a regular iPhone: the newest "iPhone N Pro" on the newest iOS that runs one, never a
  # special model such as the iPhone Duo, whose runtime runs nothing else. One of any other model is replaced.
  SIM=$(xcrun simctl list devices available -j | python3 -c '
import json, re, subprocess, sys
for ds in json.load(sys.stdin)["devices"].values():
    for d in ds:
        if d["name"] != "Stream Tests": continue
        if re.search(r"iPhone-\d+-Pro$", d["deviceTypeIdentifier"]): print(d["udid"]); sys.exit()
        subprocess.run(["xcrun", "simctl", "delete", d["udid"]], check=True)')
  if [[ -z $SIM ]]; then
    read -r RUNTIME TYPE < <(xcrun simctl list runtimes available -j | python3 -c '
import json, re, sys
best = max((tuple(map(int, r["version"].split("."))), int(m[1]), r["identifier"], t["identifier"])
           for r in json.load(sys.stdin)["runtimes"] if r["platform"] == "iOS"
           for t in r["supportedDeviceTypes"] if (m := re.fullmatch(r"iPhone (\d+) Pro", t["name"])))
print(best[2], best[3])')
    SIM=$(xcrun simctl create "Stream Tests" "$TYPE" "$RUNTIME")
  fi

  if fresh $T/.app-built project.yml deps.lock Shared iOS ui core/*.[ch] core/*/*.[chm](N) ; then
    xcodegen generate -q
    budget 256 "build, app" $T/build-app.log xcodebuild -project Stream.xcodeproj -scheme Stream-iOS \
      -destination "platform=iOS Simulator,id=$SIM" -derivedDataPath $T/dd build -quiet \
      || { grep -E 'error:' $T/build-app.log || tail -20 $T/build-app.log; return 1; }
    touch $T/.app-built
  fi
  echo $SIM > $T/.sim
}
app_tests() {
  # One run at a time, across every checkout and worktree.
  exec 9>/tmp/stream-ui-tests.lock; lockf -s -t 256 9 || return 1
  local SIM=$(cat $T/.sim)
  # Left booted for the next run: starting one costs minutes of processor time, leaving it a tenth of a core.
  budget 64 "boot simulator" $T/boot.log xcrun simctl bootstatus "$SIM" -b
  if ! fresh $T/.app-passed $T/.app-built tests/library; then echo "· the app is as it was when it passed"; return 0; fi
  xcrun simctl install "$SIM" $T/dd/Build/Products/Debug-iphonesimulator/Stream.app
  budget 64 "app" $T/app.log xcrun simctl launch --console --terminate-running-process "$SIM" network.aza.stream \
    -uiTesting YES -signInAnswered YES -musicFolder $PWD/tests/library/Music -check all || true
  grep -E '^FAIL|^iOS/Checks|checks of the app' $T/app.log || tail -20 $T/app.log
  grep -q 'checks of the app, 0 failed' $T/app.log || { rm -f $T/.app-passed; return 1; }
  touch $T/.app-passed
}

# All at once, and then what they say. What fails to build isn't tested.
together() {
  local pids=() part i
  for part in $@; do $part & pids+=($!); done
  for i in {1..$#pids}; do wait $pids[$i] || failed+=($@[$i]); done
}
stop() { (( $#failed == 0 )) || { echo "✗ $failed" >&2; exit 1; }; }
failed=()
# Everything is built before anything is tested: tests listen to sound as it goes, and a compiler takes every processor.
case $MODE in
quick | core) together core_build interface_build; stop; together core_tests interface ;;
ui) together app_build; stop; together app_tests ;;
*) together core_build interface_build app_build; stop; together core_tests interface app_tests ;;
esac
# By itself: it takes every processor there is, and the others listen to sound as it goes.
[[ $MODE == (all|core) ]] && { robot || failed+=(robot); }
echo "· total $((SECONDS - START))s"
stop
