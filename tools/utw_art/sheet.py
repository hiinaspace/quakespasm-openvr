#!/usr/bin/env python3
"""Unlabeled contact sheet: the first image large on top, the rest side by side below.
    uv run --with pillow python tools/utw_art/sheet.py OUT.png top.png left.png right.png"""
import sys
from PIL import Image

out, top, *rest = sys.argv[1:]
t = Image.open(top).convert("RGB")
w = t.width // len(rest)
tiles = [Image.open(f).convert("RGB").resize((w, round(Image.open(f).height * w / Image.open(f).width)), Image.Resampling.LANCZOS) for f in rest]
sheet = Image.new("RGB", (t.width, t.height + max(i.height for i in tiles) + 4), (0, 0, 0))
sheet.paste(t, (0, 0))
for i, im in enumerate(tiles):
    sheet.paste(im, (i * w, t.height + 4))
sheet.save(out, optimize=True)
