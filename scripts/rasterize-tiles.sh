#!/usr/bin/env bash
# Rebuild PNG tile images from the bundled SVG sources.
set -e
export PATH=/mingw64/bin:/usr/bin:/bin:$PATH

ROOT=/d/fun_files/mahjong/application
DIR="$ROOT/gui/assets/tiles"

for f in "$DIR"/*.svg; do
    rsvg-convert -w 96 -h 134 -o "${f%.svg}.png" "$f"
done

echo "OK: $DIR"
