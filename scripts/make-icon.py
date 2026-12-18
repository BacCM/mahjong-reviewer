#!/usr/bin/env python3
"""Build gui/assets/icon.png and app.ico from the 5mr tile."""
import subprocess
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
TILES = ROOT / "gui" / "assets" / "tiles"
OUT = ROOT / "gui" / "assets"
TMP = ROOT / "downloads" / "icon-tile.png"

S = 1024
TILE_H = 940

subprocess.run(
    [
        "rsvg-convert",
        "-w",
        str(int(TILE_H * 320 / 446)),
        "-h",
        str(TILE_H),
        "-o",
        str(TMP),
        str(TILES / "5mr.svg"),
    ],
    check=True,
)

tile = Image.open(TMP).convert("RGBA")
bg = Image.new("RGBA", (S, S), (0, 0, 0, 0))

x = (S - tile.width) // 2
y = (S - tile.height) // 2
bg.alpha_composite(tile, (x, y))

bg.resize((256, 256), Image.LANCZOS).save(OUT / "icon.png")
bg.save(
    OUT / "app.ico",
    sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)],
)
print("OK:", OUT / "icon.png", OUT / "app.ico")
