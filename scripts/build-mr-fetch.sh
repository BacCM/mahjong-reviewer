#!/usr/bin/env bash
set -e
export PATH=/mingw64/bin:/usr/bin:/bin:$PATH

ROOT=/d/fun_files/mahjong/application
cd "$ROOT/tools/mr-fetch"
cargo build --release
echo "OK: $ROOT/tools/mr-fetch/target/release/mr-fetch.exe"
