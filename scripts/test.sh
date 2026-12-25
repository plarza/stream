#!/bin/zsh
# Stream's tests. Neither part touches this Mac's mouse or keyboard.
#
#   scripts/test.sh          core tests, then the UI tests
#   scripts/test.sh core     core tests only: the library, sync between devices, playback,
#                            the queue and History, through the API the apps call. Run
#                            these while working.
#   scripts/test.sh ui ...   UI tests only, in the Simulator; extra args go to xcodebuild,
#                            e.g. -only-testing:StreamUITests-iOS/iOSUITests/testSearchFindsSongs
#
# Builds run at utility priority, so the Mac stays responsive. The UI tests build into
# build/tests, with a quick core for the Simulator alone, rebuild only what changed, run on their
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
  budget 300 "core tests" $T/core-tests.log cargo test --locked -p stream-core \
    || { grep -E '^test .*FAILED|panicked|^  left|^ right|error(\[|:)' -A3 $T/core-tests.log | head -60; exit 1; }
  grep -E '^test result' $T/core-tests.log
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
# Apple/ holds what was asked for last: `cargo xtask apple` makes it whole again.
if changed $T/.core core/src core/Cargo.toml Cargo.lock deps.lock || [[ ! -d Apple/protocol/Library.xcframework/ios-arm64-simulator ]]; then
  budget 1024 "core for the Simulator" $T/core.log cargo xtask apple --dev --only sim || { tail -20 $T/core.log; exit 1; }
  touch $T/.core
fi

budget 60 "boot simulator" $T/boot.log xcrun simctl bootstatus "$SIM" -b
# A booted simulator is a whole iOS left running: about a tenth of a core each, for as long as it's up.
trap 'xcrun simctl shutdown "$SIM" >/dev/null 2>&1 || true' EXIT

run() {
  xcodebuild -project Stream.xcodeproj -scheme Stream-iOS -destination "platform=iOS Simulator,id=$SIM" \
    -derivedDataPath $T/dd "$@"
}
if changed $T/.app project.yml Shared iOS tests/Shared tests/AppTests tests/iOSUITests $T/.core; then
  xcodegen generate >/dev/null
  budget 512 "build" $T/build.log run build-for-testing -quiet \
    || { grep -E 'error:' $T/build.log || tail -20 $T/build.log; exit 1; }
  touch $T/.app
fi

# A run killed over budget can leave its runner hanging in the Simulator, and the next
# run would sit waiting on it; clear both out first.
xcrun simctl terminate "$SIM" network.aza.stream.uitests.xctrunner 2>/dev/null || true
xcrun simctl terminate "$SIM" network.aza.stream 2>/dev/null || true
# One simulator, no clones: parallel testing boots a copy per worker, which costs far
# more than it saves for a suite this size.
budget 512 "app and UI tests" $T/test.log run test-without-building \
  -parallel-testing-enabled NO -collect-test-diagnostics never \
  -test-timeouts-enabled YES -default-test-execution-time-allowance 512 "$@" || rc=$?
grep -E 'Test Case .*(passed|failed)|Test .*(passed|failed) after|recorded an issue|error:|\*\* TEST' $T/test.log
echo "· total $((SECONDS - START))s"
exit ${rc:-0}
