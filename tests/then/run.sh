export PATH=$PATH:/nix/store/alba1v6yhnp6j9r61vi1cvvqd613l5xk-cmake-4.5.0/bin
B=/var/tmp/rebuild/stream/target/then; mkdir -p $B
(cd .deps/then/node && CARGO_TARGET_DIR=$B/n cargo build 2>&1 | grep -E "^error|Finished" -A5) ; (cd .deps/then/kit && CARGO_TARGET_DIR=$B/k cargo build -p then 2>&1 | grep -E "^error|Finished" -A5)
mkdir -p $B/bin; cp $B/n/debug/stream-node $B/k/debug/then $B/bin/; ls -la $B/bin
STREAM_THEN=$B/bin cargo test -p stream-core --test core -- node:: --test-threads=2 2>&1 | grep -E "^error|^test |panicked|said|left|right|Couldn|result" -A4
