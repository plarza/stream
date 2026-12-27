#!/bin/sh
# A device on this core and one on the Rust core share an account at a real node: builds those, and runs devices.c.
# SAN=address,undefined or SAN=thread as for `make`.
set -eu
cd "$(dirname "$0")/.."
protocol=${PROTOCOL:-$PWD/../../protocol}
target=$protocol/c/oracle/account/target
(cd "$protocol/c/oracle/account" && cargo build -q --release -j4)
(cd "$protocol" && cargo build -q --release -j4 -p aza-node --target-dir "$target")
cargo build -q --release -j4 --manifest-path oracle/device/Cargo.toml
export AZA_ORACLE="$target/release/account-oracle" AZA_NODE="$target/release/aza-node" DEVICE_ORACLE="$PWD/oracle/device/target/release/device-oracle"
make -s -j4 run-devices SAN="${SAN:-}" WHO=devices
