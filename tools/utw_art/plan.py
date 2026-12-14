#!/usr/bin/env python3
"""Top-down plan of the lobby from the compiled bsp: player-hull walkable cells, trigger footprints, starts.
    uv run --with numpy --with pillow python tools/utw_art/plan.py workhub.bsp OUT.png"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bsp_check as bc  # noqa: E402

bsp, out = sys.argv[1:3]
d, planes, clip, models, ents = bc.load(bsp)
head = int(models["head"][0][1])
es = bc.entities(ents)
S = 0.8  # px per unit
X0, X1, Y0, Y1 = -820, 820, -760, 600
W, H = int((X1 - X0) * S), int((Y1 - Y0) * S)
img = Image.new("RGB", (W, H), (8, 10, 16))
px = img.load()
step = 4
for y in range(Y0, Y1, step):
    for x in range(X0, X1, step):
        if bc.contents(planes, clip, head, np.array([x, y, 24.0])) == -1:
            for dx in range(int(step * S) + 1):
                for dy in range(int(step * S) + 1):
                    X, Y = int((x - X0) * S) + dx, int((Y1 - y) * S) - dy
                    if 0 <= X < W and 0 <= Y < H:
                        px[X, Y] = (52, 60, 78)
dr = ImageDraw.Draw(img, "RGBA")
font = ImageFont.load_default(size=15)
cols = {"karst_new": (150, 120, 255), "flight_first": (110, 230, 150), "vaults_new": (240, 200, 90), "holdout_new": (255, 130, 60), "worm_new": (90, 160, 255), "titan": (255, 70, 60)}
names = [e["map"] for e in es if e.get("classname") == "trigger_changelevel"]
tp = lambda x, y: ((x - X0) * S, (Y1 - y) * S)
for i, n in enumerate(names, start=1):
    mn, mx = models["mins"][i], models["maxs"][i]
    a, b = tp(mn[0], mx[1]), tp(mx[0], mn[1])
    dr.rectangle([a, b], fill=cols[n] + (90,), outline=cols[n] + (255,), width=2)
    dr.text(((a[0] + b[0]) / 2, (a[1] + b[1]) / 2), n, fill=(255, 255, 255), font=font, anchor="mm")
for e in es:
    if e.get("classname", "").startswith("info_player"):
        o = [float(v) for v in e["origin"].split()]
        p = tp(o[0], o[1])
        r = 6 if e["classname"] == "info_player_start" else 4
        dr.ellipse([p[0] - r, p[1] - r, p[0] + r, p[1] + r], fill=(255, 255, 255) if r == 6 else (200, 200, 200))
dr.text((W / 2, 14), "N", fill=(255, 255, 255), font=font, anchor="mm")
img.save(out)
print("wrote", out, img.size)
