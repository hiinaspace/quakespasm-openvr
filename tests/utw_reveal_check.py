#!/usr/bin/env python3
"""Check scoreboard-reveal stills: for each NAME, NAME_open.png must show the objective marker colours
(gold 255,199,31 diamond or mint 89,255,184 triangle) and NAME_closed.png (same pose, scores released) must not.
usage: utw_reveal_check.py DIR NAME[:gold|mint] ...   (run through `uv run --with pillow`)"""
import sys
from pathlib import Path
from PIL import Image

COLORS = {"gold": (255, 199, 31), "mint": (89, 255, 184)}


def count(path, rgb, tol=22):
    im = Image.open(path).convert("RGB")
    n = 0
    for p in im.getdata():
        if abs(p[0] - rgb[0]) <= tol and abs(p[1] - rgb[1]) <= tol and abs(p[2] - rgb[2]) <= tol:
            n += 1
    return n


def main():
    root = Path(sys.argv[1])
    bad = 0
    for spec in sys.argv[2:]:
        name, _, kind = spec.partition(":")
        rgb = COLORS[kind or "gold"]
        closed = count(root / f"{name}_closed.png", rgb)
        opened = count(root / f"{name}_open.png", rgb)
        ok = opened >= 40 and closed <= 8
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}: {kind or 'gold'} pixels open {opened} closed {closed}")
    sys.exit(1 if bad else 0)


main()
