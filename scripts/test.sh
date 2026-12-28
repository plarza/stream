#!/bin/zsh
# Stream's tests. Neither part touches this Mac's mouse or keyboard.
#
#   scripts/test.sh          the core's and the app's
#   scripts/test.sh core     the core's only: the library, sync between devices, playback, the queue and History,
#                            through the API the app calls, plain and under the address, undefined-behaviour and
#                            thread sanitizers, all at the same time. Run these while working.
#   scripts/test.sh ui ...   the app's tests only, in the Simulator; extra args go to xcodebuild
#
# Builds run at utility priority, so the Mac stays responsive. The app's tests build into
# build/tests, rebuild only what changed, run on their
# own "Stream Tests" simulator, and take one run at a time: a second run waits for the
# first instead of fighting it for the Simulator. Every stage has a hard budget, and a
# stage that runs over is killed and named.
set -eu
set -o pipefail
# Everything here, builds included, yields to whatever you're doing on the Mac.
[[ -n "${STREAM_TEST_LOW:-}" ]] || STREAM_TEST_LOW=1 exec taskpolicy -c utility "$0" "$@"
cd "$(dirname "$0")/.."
T=$PWD/build/tests
START=$SECONDS
MODE=all
case "${1:-}" in core | ui) MODE=$1; shift ;; esac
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

if [[ $MODE != ui ]]; then
  ./deps.sh
  failed=()
  names=() pids=()
  for san in "" address,undefined thread; do
    name=${san:-plain}
    budget 256 "core, $name" $T/core-$name.log make -C core -s -j3 test SAN=$san &
    pids+=("$!") names+=("$name")
  done
  for i in {1..$#pids}; do wait $pids[$i] || failed+=($names[$i]); done
  for name in $failed; do grep -vE '^ok ' $T/core-$name.log | head -40; done
  grep -hE 'checks, ' $T/core-plain.log || true
  budget 64 "interface" $T/interface.log tests/ui/run.sh check || { tail -20 $T/interface.log; failed+=(interface); }
  (( $#failed == 0 )) || { echo "✗ core: $failed" >&2; exit 1; }
fi
[[ $MODE == core ]] && exit 0

# One UI run at a time, across every checkout and worktree.
if [[ -z "${STREAM_TEST_LOCK:-}" ]]; then
  export STREAM_TEST_LOCK=1
  lockf -s -t 0 /tmp/stream-ui-tests.lock true 2>/dev/null || echo "· waiting for another UI test run to finish"
  exec lockf -s -t 900 /tmp/stream-ui-tests.lock "$0" ui "$@"
fi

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

./deps.sh
budget 60 "boot simulator" $T/boot.log xcrun simctl bootstatus "$SIM" -b
# Left booted for the next run: starting one costs minutes of processor time, leaving it a tenth of a core.

run() {
  xcodebuild -project Stream.xcodeproj -scheme Stream-iOS -destination "platform=iOS Simulator,id=$SIM" \
    -derivedDataPath $T/dd "$@"
}
if changed $T/.app project.yml deps.lock Shared iOS ui core tests/AppTests; then
  xcodegen generate >/dev/null
  budget 512 "build" $T/build.log run build-for-testing -quiet \
    || { grep -E 'error:' $T/build.log || tail -20 $T/build.log; exit 1; }
  touch $T/.app
fi

# A run killed over budget can leave its runner hanging in the Simulator, and the next
# run would sit waiting on it; clear both out first.
xcrun simctl terminate "$SIM" network.aza.stream 2>/dev/null || true
# One simulator, no clones: parallel testing boots a copy per worker, which costs far
# more than it saves for a suite this size.
budget 512 "app tests" $T/test.log run test-without-building \
  -parallel-testing-enabled NO -collect-test-diagnostics never \
  -test-timeouts-enabled YES -default-test-execution-time-allowance 512 "$@" || rc=$?
grep -E 'Test Case .*(passed|failed)|Test .*(passed|failed) after|recorded an issue|error:|\*\* TEST' $T/test.log
echo "· total $((SECONDS - START))s"
exit ${rc:-0}
