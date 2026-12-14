#!/usr/bin/env python3
"""The Holdout drill model: three stepped evergreen tiers, a top beacon, four wide stabilizer feet, a downward auger.

    uv run --with pillow --with numpy python tools/utw_art/build_drill.py [--pak run/id1/pak0.pak] [--out tools/utw_art/drill]

Writes drill.mdl (IDPO v6) and drill.mdl_<n>.png skin previews. Pipeline as tools/giant/build_glacier_titan.py write_relays:
OBJ frames -> mdltool.build (Misc/workshop_assets) with the palette from the game's own pak.

Model space: origin on the floor under the axis (z 0 is where the feet stand; the auger's tip is 44 below it, as if bored into
the floor), x forward. Frames: idle (0), run1 (1), run2 (2: the auger's twist advances, so cycling 1-2-1 reads as turning).
Skins: 0 idle (beacon amber, bands off), 1 running (beacon white-hot, bands lit), 2 stalled (beacon dull red, bands dark).
Radial bands (candy red/white collars and the tiers' bottom bands) echo the lift lobby's pipes and fascia.
"""
import argparse
import json
import math
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "Misc/workshop_assets"))
sys.path.insert(0, str(REPO / "tools/giant"))
import mdltool  # noqa: E402
from build_giant import pak_files, read  # noqa: E402

SW = SH = 128
# skin regions (x0, y0, x1, y1)
R = {"tier": (0, 0, 128, 40), "collar": (0, 40, 128, 56), "feet": (0, 56, 128, 88), "steel": (0, 88, 128, 112), "beacon": (0, 112, 128, 128)}
N = 8


class Mesh:
    def __init__(self):
        self.v, self.vt, self.f = [], [], []

    def uv(self, region, u, v):
        x0, y0, x1, y1 = R[region]
        self.vt.append(((x0 + 0.5 + u * (x1 - x0 - 1)) / SW, 1 - (y0 + 0.5 + v * (y1 - y0 - 1)) / SH))
        return len(self.vt)

    def tri(self, pts, region, uvs):
        base = len(self.v)
        ids = []
        for p, (u, v) in zip(pts, uvs):
            self.v.append(tuple(float(c) for c in p))
            ids.append((len(self.v), self.uv(region, u, v)))
        self.f.append(ids)

    def quad(self, a, b, c, d, region, uv=((0, 0), (1, 0), (1, 1), (0, 1))):
        self.tri((a, b, c), region, (uv[0], uv[1], uv[2]))
        self.tri((a, c, d), region, (uv[0], uv[2], uv[3]))

    def frustum(self, z0, z1, r0, r1, region, twist0=0.0, twist1=0.0, vflip=False, cap_top=None, cap_bot=None, rot=0.0, urep=1):
        """Octagonal frustum, bottom ring radius r0 at z0, top r1 at z1 (v runs from the top, 0, to the bottom, 1)."""
        def ring(r, z, tw):
            return [(r * math.cos(rot + tw + 2 * math.pi * i / N), r * math.sin(rot + tw + 2 * math.pi * i / N), z) for i in range(N)]
        lo, hi = ring(r0, z0, twist0), ring(r1, z1, twist1)
        for i in range(N):
            j = (i + 1) % N
            u0, u1 = i / N * urep, (i + 1) / N * urep
            self.quad(lo[i], lo[j], hi[j], hi[i], region, ((u0, 1), (u1, 1), (u1, 0), (u0, 0)))
        if cap_top:
            c = (0, 0, z1)
            for i in range(N):
                j = (i + 1) % N
                self.tri((c, hi[i], hi[j]), cap_top, ((0.5, 0.5), (0.1, 0.2), (0.9, 0.2)))
        if cap_bot:
            c = (0, 0, z0)
            for i in range(N):
                j = (i + 1) % N
                self.tri((c, lo[j], lo[i]), cap_bot, ((0.5, 0.5), (0.9, 0.2), (0.1, 0.2)))

    def bar(self, p0, p1, w, region, up=(0, 0, 1)):
        p0, p1 = np.array(p0, float), np.array(p1, float)
        d = p1 - p0
        d /= np.linalg.norm(d)
        s = np.cross(d, up)
        s /= np.linalg.norm(s)
        n = np.cross(s, d)
        c0 = [p0 + s * a * w / 2 + n * b * w / 2 for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
        c1 = [p1 + s * a * w / 2 + n * b * w / 2 for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
        for i in range(4):
            j = (i + 1) % 4
            self.quad(c0[i], c0[j], c1[j], c1[i], region)
        self.quad(c1[0], c1[1], c1[2], c1[3], region)
        self.quad(c0[3], c0[2], c0[1], c0[0], region)

    def box(self, x0, y0, z0, x1, y1, z1, region, rot=0.0):
        cs, sn = math.cos(rot), math.sin(rot)
        def P(x, y, z):
            return (x * cs - y * sn, x * sn + y * cs, z)
        c = {(a, b, d): P((x0, x1)[a], (y0, y1)[b], (z0, z1)[d]) for a in (0, 1) for b in (0, 1) for d in (0, 1)}
        self.quad(c[0, 0, 0], c[0, 0, 1], c[1, 0, 1], c[1, 0, 0], region)
        self.quad(c[1, 0, 0], c[1, 0, 1], c[1, 1, 1], c[1, 1, 0], region)
        self.quad(c[1, 1, 0], c[1, 1, 1], c[0, 1, 1], c[0, 1, 0], region)
        self.quad(c[0, 1, 0], c[0, 1, 1], c[0, 0, 1], c[0, 0, 0], region)
        self.quad(c[0, 0, 1], c[0, 1, 1], c[1, 1, 1], c[1, 0, 1], region)

    def bipyramid(self, zc, r, h0, h1, region):
        top, bot = (0, 0, zc + h1), (0, 0, zc - h0)
        ring = [(r * math.cos(2 * math.pi * i / N), r * math.sin(2 * math.pi * i / N), zc) for i in range(N)]
        for i in range(N):
            j = (i + 1) % N
            self.tri((ring[i], ring[j], top), region, ((i / N, 0.5), ((i + 1) / N, 0.5), ((i + .5) / N, 0)))
            self.tri((ring[j], ring[i], bot), region, (((i + 1) / N, 0.5), (i / N, 0.5), ((i + .5) / N, 1)))

    def write(self, path):
        with open(path, "w") as o:
            for p in self.v:
                print("v %.4f %.4f %.4f" % p, file=o)
            for t in self.vt:
                print("vt %.6f %.6f" % t, file=o)
            for f in self.f:
                print("f", *("%d/%d" % c for c in f), file=o)


def build_mesh(phase):
    m = Mesh()
    rot = math.pi / N  # flats face the axes
    # stabilizer feet: 4 wide pads on struts, on the diagonals
    for k in range(4):
        a = math.pi / 4 + k * math.pi / 2
        ca, sa = math.cos(a), math.sin(a)
        m.box(88, -26, 0, 140, 26, 9, "feet", rot=a)  # pad
        m.bar((60 * ca, 60 * sa, 40), (100 * ca, 100 * sa, 9), 14, "feet")  # strut from the base ring to the pad
        m.bar((60 * ca, 60 * sa, 18), (118 * ca, 118 * sa, 9), 8, "feet")  # low brace
    # base ring, tiers and collars
    m.frustum(8, 30, 66, 62, "collar", cap_bot=None, rot=rot)
    tiers = [(30, 82, 62, 46), (82, 126, 52, 34), (126, 164, 38, 16)]
    for z0, z1, r0, r1 in tiers:
        m.frustum(z0, z1, r0, r1, "tier", rot=rot, cap_top="collar", urep=2)
        m.frustum(z0 - 2, z0 + 10, r0 + 6, r0 + 4, "collar", rot=rot, urep=4)  # radial band at the bottom of every tier
    # beacon mast and lamp
    m.frustum(164, 176, 5, 5, "steel", rot=rot)
    m.bipyramid(188, 15, 16, 20, "beacon")
    # the auger: a twisted cone from the base down to the tip, with a flat collar
    rings = 8
    for i in range(rings):
        z0, z1 = 8 - i * 6.5, 8 - (i + 1) * 6.5
        r0, r1 = 30 * (1 - i / rings) + 3, 30 * (1 - (i + 1) / rings) + 3
        tw0, tw1 = math.radians(i * 22) + phase, math.radians((i + 1) * 22) + phase
        m.frustum(z1, z0, r1, r0, "steel", twist0=tw1, twist1=tw0, urep=2)
    return m


def paint(state):
    """Skin for one state: 'idle', 'running' or 'stalled'. Returns the RGB image and a fullbright mask."""
    img = np.zeros((SH, SW, 3), dtype=int)
    mask = np.zeros((SH, SW), dtype=bool)
    rng = np.random.default_rng(7)
    lit = state == "running"
    red = (200, 0, 0) if state != "stalled" else (96, 24, 24)
    # tier: green needles with a candy-banded foot
    x0, y0, x1, y1 = R["tier"]
    for y in range(y0, y1):
        for x in range(x0, x1):
            n = int(rng.integers(-10, 11))
            base = (40, 170, 64) if (x // 4 + y // 6) % 2 else (28, 140, 52)
            img[y, x] = (base[0] + n // 2, base[1] + n, base[2] + n // 2)
    for y in range(y0 + 26, y0 + 40):
        for x in range(x0, x1):
            stripe = ((x // 8 + (y - y0) // 4) % 2) == 0
            img[y, x] = (236, 232, 224) if stripe else red
            mask[y, x] = lit and not stripe and (y - y0) < 38
    # collar: red/white diagonal candy
    x0, y0, x1, y1 = R["collar"]
    for y in range(y0, y1):
        for x in range(x0, x1):
            st = ((x + y) // 6) % 2 == 0
            img[y, x] = (236, 232, 224) if st else red
            mask[y, x] = lit and not st
    # feet: hazard
    x0, y0, x1, y1 = R["feet"]
    for y in range(y0, y1):
        for x in range(x0, x1):
            edge = y in (y0, y1 - 1) or x in (x0, x1 - 1)
            img[y, x] = (120, 96, 14) if edge else (226, 184, 28)  # solid yellow: the feet are long thin bars, stripes only smear
    # steel with a spiral rib
    x0, y0, x1, y1 = R["steel"]
    for y in range(y0, y1):
        for x in range(x0, x1):
            n = int(rng.integers(-6, 7))
            rib = ((x + (y - y0) * 2) // 5) % 3 == 0
            img[y, x] = (150 + n, 156 + n, 168 + n) if rib else (70 + n, 76 + n, 88 + n)
    # beacon
    x0, y0, x1, y1 = R["beacon"]
    col = {"idle": (255, 200, 90), "running": (255, 250, 200), "stalled": (110, 20, 14)}[state]
    for y in range(y0, y1):
        for x in range(x0, x1):
            ring = abs(((x // 4) % 4) - 1.5) < 1
            img[y, x] = col if ring or state != "stalled" else (70, 14, 12)
            mask[y, x] = state != "stalled"
    return img, mask


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pak", default=str(REPO / "run/id1/pak0.pak"))
    ap.add_argument("--out", default=str(REPO / "tools/utw_art/drill"))
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        pal = td / "palette.lmp"
        pal.write_bytes(read(pak_files(a.pak), "gfx/palette.lmp"))
        names = []
        for i, ph in enumerate((0.0, math.radians(30), math.radians(60))):
            build_mesh(ph).write(td / ("f%d.obj" % i))
            names.append("f%d.obj" % i)
        skins = []
        # one fullbright mask for the model: the beacon and the bands light in every state, so the masks are merged and a
        # skin that must stay dark (stalled) simply paints those pixels dark
        full = np.zeros((SH, SW), dtype=bool)
        for i, st in enumerate(("idle", "running", "stalled")):
            img, mk = paint(st)
            full |= mk
            Image.fromarray(np.uint8(np.clip(img, 0, 255))).save(td / ("s%d.png" % i))
            Image.fromarray(np.uint8(np.clip(img, 0, 255))).resize((SW * 3, SH * 3), Image.Resampling.NEAREST).save(out / ("drill.mdl_%d.png" % i))
            skins.append("s%d.png" % i)
        Image.fromarray(np.uint8(full) * 255).save(td / "full.png")
        (td / "drill.json").write_text(json.dumps(dict(frames=names, frame_names=["idle", "run1", "run2"], skins=skins, fullbright="full.png")))
        mdltool.build(td / "drill.json", out / "drill.mdl", pal)
        m = build_mesh(0)
        pts = np.array(m.v)
        print("bounds x %.0f..%.0f y %.0f..%.0f z %.0f..%.0f, horizontal radius %.0f" % (pts[:, 0].min(), pts[:, 0].max(), pts[:, 1].min(), pts[:, 1].max(), pts[:, 2].min(), pts[:, 2].max(), np.hypot(pts[:, 0], pts[:, 1]).max()))


if __name__ == "__main__":
    main()
