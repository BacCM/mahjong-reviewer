#!/usr/bin/env bash
# Build on Linux (Debian/Ubuntu-style dependencies:
#   sudo apt install build-essential pkg-config libgtk-3-dev libboost-all-dev
#   Rust: https://rustup.rs
set -e

ROOT="$(cd "$(dirname "$0")/.." && pwd)"

echo "== mjai-reviewer =="
cd "$ROOT/third_party/mjai-reviewer"
cargo build --release

echo "== akochan =="
cd "$ROOT/third_party/akochan"
( cd ai_src && make -f Makefile_Linux -j"$(nproc)" )
make -f Makefile_Linux -j"$(nproc)"

echo "== GUI =="
cd "$ROOT/gui"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

echo "== mr-import =="
cd "$ROOT/tools/mr-import"
cargo build --release

echo "== mr-batch =="
cd "$ROOT/tools/mr-batch"
cargo build --release

echo "== mr-fetch =="
cd "$ROOT/tools/mr-fetch"
cargo build --release

echo "OK: $ROOT/gui/build/mahjong-reviewer-gtk"
