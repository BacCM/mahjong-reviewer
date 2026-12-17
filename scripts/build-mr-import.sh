#!/usr/bin/env bash
set -e
export PATH=/mingw64/bin:/usr/bin:/bin:$PATH

ROOT=/d/fun_files/mahjong/application
cd "$ROOT/tools/mr-import"
cargo build --release
echo "OK: $ROOT/tools/mr-import/target/release/mr-import.exe"
