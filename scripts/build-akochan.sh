#!/usr/bin/env bash
set -e
export PATH=/mingw64/bin:/usr/bin:/bin:$PATH

ROOT=/d/fun_files/mahjong/application
cd "$ROOT/third_party/akochan"

sed -i 's|^LIBS.*|LIBS = -lws2_32 -L./ -lai -s|' Makefile
sed -i 's|^LIBS.*|LIBS = -lws2_32|' ai_src/Makefile

cd ai_src
make -j8
cd ..
make -j8

echo "BUILD OK"
ls -la system.exe ai.dll libai.dll 2>/dev/null || true
