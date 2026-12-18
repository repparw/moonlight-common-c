#!/usr/bin/env bash
set -euo pipefail
root=$PWD
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
rev=de6a56f9325d844852a29e0e068a7498799500e7
dest="$tmp/src/session/stream/video"
mkdir -p "$dest"
cp generator/Cargo.* "$tmp"
cp generator/src/main.rs "$tmp/src"
for file in shard_batch packetizer; do
    git -C "$1" show "$rev:src/session/stream/video/$file.rs" >"$dest/$file.rs"
done
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$root/target}"
cargo run --locked --manifest-path "$tmp/Cargo.toml" --release -- "${@:2}"
