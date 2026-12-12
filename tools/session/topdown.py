"""A top-down and a side view of a cave mesh the server exported (<map>-<seed>-cave.glb, docs/telemetry.md), for
looking at a mission variant's layout without running the game.

    uv run --with mcap --with numpy --with pillow python tools/session/topdown.py CAVE.glb OUT.png [name:x,y,z ...]

Top: every upward-facing triangle (a floor) at 16 units a pixel, coloured by height (dark low, bright high), the
highest floor winning where floors overlap. Bottom: the same seen from the south (x across, z up). Markers
(start, targets, beacon, drill, ...) are drawn as labelled dots in both.
"""
from __future__ import annotations

import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).parent))
import sessionlib  # noqa: E402

CELL = 16.0
COLORS = [(255, 80, 80), (80, 220, 120), (255, 210, 60), (120, 170, 255), (255, 120, 255), (90, 230, 230), (255, 160, 60)]


def ramp(t):
    t = np.clip(t, 0, 1)[..., None]
    lo, mid, hi = np.array([20, 30, 70]), np.array([60, 150, 190]), np.array([235, 245, 255])
    return np.where(t < 0.5, lo + (mid - lo) * (t * 2), mid + (hi - mid) * (t * 2 - 1)).astype(np.uint8)


def main(argv):
    if len(argv) < 2:
        raise SystemExit(__doc__)
    pos, nrm, _col, tri = sessionlib.read_glb(Path(argv[0]))
    markers = []
    for m in argv[2:]:
        name, xyz = m.split(":", 1)
        markers.append((name, [float(v) for v in xyz.split(",")]))
    p = pos[tri]  # (n, 3, 3)
    n = np.cross(p[:, 1] - p[:, 0], p[:, 2] - p[:, 0])
    ln = np.linalg.norm(n, axis=1) + 1e-9
    up = n[:, 2] / ln > 0.55
    c = p.mean(axis=1)
    lo, hi = pos.min(axis=0), pos.max(axis=0)
    w, h = int((hi[0] - lo[0]) / CELL) + 1, int((hi[1] - lo[1]) / CELL) + 1
    d = int((hi[2] - lo[2]) / CELL) + 1
    # top view: highest floor per pixel
    top = np.full((h, w), -1e9)
    fx = ((c[up, 0] - lo[0]) / CELL).astype(int)
    fy = ((hi[1] - c[up, 1]) / CELL).astype(int)
    np.maximum.at(top, (fy, fx), c[up, 2])
    t = (top - lo[2]) / max(1.0, hi[2] - lo[2])
    img_top = np.where((top > -1e8)[..., None], ramp(t), np.array([8, 8, 12], np.uint8))
    # side view: any surface, nearest to the viewer (smallest y) brighter
    side = np.full((d, w), 1e9)
    sx = ((c[:, 0] - lo[0]) / CELL).astype(int)
    sz = ((hi[2] - c[:, 2]) / CELL).astype(int)
    np.minimum.at(side, (sz, sx), c[:, 1])
    ts = 1 - (side - lo[1]) / max(1.0, hi[1] - lo[1])
    img_side = np.where((side < 1e8)[..., None], ramp(ts * 0.85), np.array([8, 8, 12], np.uint8))
    gap = 8
    canvas = np.zeros((h + gap + d, w, 3), np.uint8)
    canvas[:h] = img_top
    canvas[h + gap:] = img_side
    im = Image.fromarray(canvas).resize((w * 2, (h + gap + d) * 2), Image.NEAREST)
    dr = ImageDraw.Draw(im)
    for i, (name, (x, y, z)) in enumerate(markers):
        col = COLORS[i % len(COLORS)]
        px, py = (x - lo[0]) / CELL * 2, (hi[1] - y) / CELL * 2
        qy = (h + gap) * 2 + (hi[2] - z) / CELL * 2
        for cx, cy in ((px, py), (px, qy)):
            dr.ellipse([cx - 7, cy - 7, cx + 7, cy + 7], outline=col, width=3)
            dr.text((cx + 10, cy - 7), name, fill=col)
    dr.text((6, 6), f"{Path(argv[0]).name}  {hi[0] - lo[0]:.0f} x {hi[1] - lo[1]:.0f} x {hi[2] - lo[2]:.0f} units  (top: floors by height; bottom: from the south)", fill=(255, 255, 255))
    im.save(argv[1])
    print(f"{argv[1]}: {im.size[0]}x{im.size[1]}, {int(up.sum())} floor triangles of {len(tri)}")


if __name__ == "__main__":
    main(sys.argv[1:])
