#!/usr/bin/env python3
"""Builds the fourteen modular UTW brush kit modules: Misc/vq_pak/maps/kit/kit_*.bsp.

    uv run --with pillow --with numpy --with scipy python tools/utw_art/build_kit.py [--work /tmp/r3kit] [--only name] [--preview]

Writes a procedural texture wad (utw_kit.wad, 128x128, Quake palette from run/id1/pak0.pak) and one Valve-220
.map per module into the work directory, runs ericw-tools 0.18.1 qbsp (-bsp2 -nofill) and light -extra, via
`nix shell .#lab-qbsp` (qbsp) plus the 2.0-alpha11 light (0.18.1's light has no raytracing backend), copies the .bsp files into Misc/vq_pak/maps/kit/ and verifies each one. Wad and maps are
build intermediates and stay out of the repo.

Coordinate contract: every module is centred on the origin, z = 0 is the ground contact plane, forward is +X, and
each has buried pilings or a stepped foundation down to z = -96 (exposed when players dig the terrain away).
Colours 224-254 are fullbright in Quake: only pixels in a texture's glow mask may take them, and 255 is never used.
"""
import argparse
import math
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import numpy as np
from scipy.spatial import ConvexHull

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools/giant"))
from build_giant import miptex, pak_files, read, wad  # noqa: E402

OUT_DIR = REPO / "Misc/vq_pak/maps/kit"
TS = 128

# =============================================================== textures
rng = np.random.default_rng(1996)
YY, XX = np.mgrid[0:TS, 0:TS]


def canvas(rgb, amp=3):
    img = np.zeros((TS, TS, 3), dtype=int) + np.array(rgb, dtype=int)
    return img + rng.integers(-amp, amp + 1, size=(TS, TS, 1))


def fill(img, x0, y0, x1, y1, rgb):
    img[y0:y1, x0:x1] = rgb


def rivet(img, x, y, rgb=(96, 104, 116), shade=(20, 24, 30), r=3):
    fill(img, x + 1, y + 1, x + 1 + r, y + 1 + r, shade)
    fill(img, x, y, x + r, y + r, rgb)


def tex_iron():
    img = canvas((45, 51, 60))
    for p in (0, 64):
        fill(img, 0, p, TS, p + 2, (24, 28, 34))
        fill(img, p, 0, p + 2, TS, (24, 28, 34))
        fill(img, 0, p + 2, TS, p + 3, (62, 70, 82))
        fill(img, p + 2, 0, p + 3, TS, (62, 70, 82))
    for px in (8, 52, 72, 116):
        for py in (8, 52, 72, 116):
            rivet(img, px, py)
    return img, None


def tex_deck():
    img = canvas((61, 69, 82))
    xl, yl = XX % 16, YY % 16
    par = ((XX // 16) + (YY // 16)) % 2
    d = np.where(par == 0, np.abs(xl - yl), np.abs(xl + yl - 15))
    img[d <= 1] = (96, 106, 122)
    img[d == 2] = (42, 48, 58)
    for p in (0, 64):
        fill(img, 0, p, TS, p + 2, (26, 30, 38))
        fill(img, p, 0, p + 2, TS, (26, 30, 38))
    for px in (4, 60, 68, 124 - 3):
        for py in (4, 60, 68, 124 - 3):
            rivet(img, px, py, (110, 118, 130), (20, 24, 30), 3)
    return img, None


def tex_timber():
    img = canvas((92, 61, 36), 2)
    col = rng.integers(-12, 13, size=TS)
    plank = rng.integers(-8, 9, size=4)
    for x in range(TS):
        s = col[x] + plank[x // 32]
        img[:, x] += s
        streak = rng.integers(-5, 6, size=TS)
        img[:, x] += (streak // 2)[:, None]
    for x in range(0, TS, 32):  # plank joints
        fill(img, x, 0, x + 2, TS, (34, 22, 13))
        fill(img, x + 2, 0, x + 3, TS, (118, 80, 48))
    for y0 in (16, 96):  # iron strap bands
        fill(img, 0, y0 - 1, TS, y0, (24, 26, 32))
        fill(img, 0, y0, TS, y0 + 14, (54, 58, 66))
        fill(img, 0, y0 + 14, TS, y0 + 15, (24, 26, 32))
        for x in range(0, TS, 32):
            rivet(img, x + 14, y0 + 5, (118, 124, 134), (20, 22, 28), 3)
    return img, None


def tex_hazard():
    img = canvas((214, 168, 24), 4)
    black = ((XX + YY) // 16) % 2 == 1
    img[black] = (24, 26, 30) + rng.integers(-2, 3, size=(int(black.sum()), 1))
    fill(img, 0, 0, TS, 3, (18, 20, 24))
    fill(img, 0, TS - 3, TS, TS, (18, 20, 24))
    return img, None


def tex_trim():
    img = canvas((40, 44, 52))
    fill(img, 0, 0, TS, 2, (20, 22, 28))
    fill(img, 0, TS - 2, TS, TS, (20, 22, 28))
    inner = (YY >= 22) & (YY < 106)
    st = ((XX + YY) // 16) % 2 == 0
    red = inner & st
    cream = inner & ~st
    img[red] = (138, 48, 40) + rng.integers(-8, 9, size=(int(red.sum()), 1))
    img[cream] = (196, 180, 136) + rng.integers(-10, 11, size=(int(cream.sum()), 1))
    grime = rng.random((TS, TS)) < 0.06
    img[inner & grime] = (60, 44, 34)
    fill(img, 0, 20, TS, 22, (18, 20, 26))
    fill(img, 0, 106, TS, 108, (18, 20, 26))
    for x in range(8, TS, 32):
        rivet(img, x, 8, (176, 138, 58), (50, 36, 18), 4)
        rivet(img, x, 114, (176, 138, 58), (50, 36, 18), 4)
    return img, None


def tex_lamp():
    img = canvas((30, 34, 40), 2)
    cheb = np.maximum(np.abs(XX - 63.5), np.abs(YY - 63.5))
    lens = cheb < 48
    t = np.clip(cheb / 48.0, 0, 1)[..., None]
    core, edge = np.array([255, 214, 110]), np.array([232, 134, 36])
    glow = (core * (1 - t) + edge * t).astype(int)
    img[lens] = glow[lens]
    bars = np.zeros((TS, TS), dtype=bool)
    for a in (38, 84):
        bars |= ((XX >= a) & (XX < a + 6)) | ((YY >= a) & (YY < a + 6))
    img[bars & lens] = (20, 22, 26)
    mask = lens & ~bars
    for px, py in ((3, 3), (120, 3), (3, 120), (120, 120)):
        rivet(img, px, py, (110, 116, 126), (14, 16, 20), 4)
    fill(img, 0, 0, TS, 1, (14, 16, 20))
    return img, mask


def tex_basalt():
    img = canvas((50, 56, 66), 2)
    for r in range(4):
        off = 32 * (r % 2)
        for k in range(2):
            x0 = (k * 64 - off) % TS
            sh = rng.integers(-14, 20)
            cols = (np.arange(64) + x0) % TS
            for yy in range(32):
                y = r * 32 + yy
                for xx in range(64):
                    x = cols[xx]
                    base = np.array([54, 60, 70]) + sh + rng.integers(-3, 4)
                    if xx < 2 or yy < 2:
                        base = np.array([22, 25, 30])
                    elif xx == 2 or yy == 2:
                        base = base + 18
                    elif xx >= 61 or yy >= 29:
                        base = base - 14
                    img[y, x] = base
    return img, None


def tex_relief():
    img = canvas((42, 48, 57), 2)
    s = np.abs(XX - 64) // 8
    t = (YY - 8 * s) % 32
    img[t < 7] = (18, 21, 26)
    img[t == 7] = (68, 76, 88)
    img[t == 11] = (122, 92, 52)
    fill(img, 0, 0, TS, 2, (20, 23, 28))
    fill(img, 0, 0, 2, TS, (20, 23, 28))
    return img, None


def tex_rune():
    img = canvas((30, 35, 43), 2)
    for p in (0, 64):
        fill(img, 0, p, TS, p + 1, (16, 19, 24))
        fill(img, p, 0, p + 1, TS, (16, 19, 24))
    mask = np.zeros((TS, TS), dtype=bool)
    vert = (XX >= 62) & (XX < 66)
    horz = (YY >= 62) & (YY < 66)
    dia = (np.abs(np.abs(XX - 63.5) + np.abs(YY - 63.5) - 22) < 2)
    near = lambda m: (np.roll(m, 1, 0) | np.roll(m, -1, 0) | np.roll(m, 1, 1) | np.roll(m, -1, 1)) & ~m
    for m, col in ((vert, (150, 232, 214)), (horz, (244, 190, 90)), (dia, (150, 232, 214))):
        img[near(m)] = (12, 15, 19)
    for m, col in ((vert, (150, 232, 214)), (horz, (244, 190, 90)), (dia, (150, 232, 214))):
        img[m] = col
        mask |= m
    return img, mask


def tex_temple_stone():
    """Warm weathered Himalayan ashlar: 64 x 32 blocks in running bond, deep mortar seams, chisel pocking."""
    img = canvas((96, 82, 68), 2)
    for r in range(4):
        off = 32 * (r % 2)
        for k in range(3):
            x0 = k * 64 - off
            sh = int(rng.integers(-12, 14))
            warm = int(rng.integers(-4, 5))
            for yy in range(32):
                y = r * 32 + yy
                for xx in range(64):
                    x = (x0 + xx) % TS
                    base = np.array([96 + warm, 82, 68 - warm]) + sh + int(rng.integers(-4, 5))
                    if xx < 2 or yy < 2:
                        base = np.array([30, 25, 21])
                    elif xx == 2 or yy == 2:
                        base = base + 16
                    elif xx >= 61 or yy >= 29:
                        base = base - 16
                    img[y, x] = base
    chip = rng.random((TS, TS)) < 0.05
    img[chip] = img[chip] - 20
    return img, None


def tex_temple_crimson():
    """Monastery crimson plaster with an ochre-gold banner stripe carrying a dark endless-knot diamond fret."""
    img = canvas((122, 30, 26), 3)
    streak = rng.integers(-6, 7, size=TS)
    img += streak[None, :, None]
    gold, dark = (176, 130, 40), (44, 18, 14)
    fill(img, 0, 40, TS, 88, gold)
    img[40:88] += rng.integers(-5, 6, size=(48, TS, 1))
    fill(img, 0, 38, TS, 40, dark)
    fill(img, 0, 88, TS, 90, dark)
    fill(img, 0, 42, TS, 43, (206, 164, 66))
    fill(img, 0, 85, TS, 86, (120, 84, 24))
    cx = (XX % 32) - 15.5
    cy = YY - 63.5
    manh = np.abs(cx) + np.abs(cy)
    band = (YY >= 44) & (YY < 84)
    img[band & (np.abs(manh - 18) < 2)] = dark
    img[band & (np.abs(manh - 8) < 2)] = dark
    img[band & (np.abs(cx) < 1.5) & (np.abs(cy) < 20)] = (150, 24, 20)
    img[band & (np.abs(cy) < 1.5) & (np.abs(cx) < 15)] = (150, 24, 20)
    return img, None


def tex_temple_eave():
    """Stepped bracket cornice: dark timber, crimson and ochre-gold bands with dovetail bracket ends."""
    img = canvas((58, 38, 24), 2)
    for x in range(0, TS, 32):
        fill(img, x, 0, x + 3, 24, (26, 16, 10))
        fill(img, x + 3, 0, x + 4, 24, (92, 62, 38))
        fill(img, x + 8, 56, x + 12, 80, (30, 20, 12))
        fill(img, x + 20, 112, x + 24, TS, (30, 20, 12))
    fill(img, 0, 24, TS, 48, (126, 30, 26))
    img[24:48] += rng.integers(-4, 5, size=(24, TS, 1))
    fill(img, 0, 24, TS, 26, (176, 56, 44))
    fill(img, 0, 46, TS, 48, (70, 14, 12))
    fill(img, 0, 48, TS, 56, (180, 134, 40))
    fill(img, 0, 54, TS, 56, (116, 80, 22))
    fill(img, 0, 56, TS, 58, (22, 14, 8))
    fill(img, 0, 80, TS, 104, (126, 30, 26))
    img[80:104] += rng.integers(-4, 5, size=(24, TS, 1))
    fill(img, 0, 80, TS, 82, (176, 56, 44))
    fill(img, 0, 102, TS, 104, (70, 14, 12))
    fill(img, 0, 104, TS, 112, (180, 134, 40))
    fill(img, 0, 110, TS, 112, (116, 80, 22))
    fill(img, 0, 112, TS, 114, (22, 14, 8))
    fill(img, 0, 78, TS, 80, (22, 14, 8))
    return img, None


def tex_temple_candle():
    """Warm stone niche backing with a row of four candles; only the flame tips are fullbright."""
    img = canvas((84, 64, 48), 2)
    for r in range(4):
        fill(img, 0, r * 32, TS, r * 32 + 2, (28, 20, 15))
        off = 32 * (r % 2)
        for x in range(off, TS + 64, 64):
            fill(img, x % TS, r * 32, x % TS + 2, r * 32 + 32, (28, 20, 15))
    glow = np.exp(-(((XX - 63.5) / 60.0) ** 2 + ((YY - 100.0) / 34.0) ** 2))[..., None]
    img = (img * (1 - 0.55 * glow) + np.array([210, 120, 40]) * 0.55 * glow).astype(int)
    fill(img, 0, 122, TS, TS, (40, 30, 22))
    mask = np.zeros((TS, TS), dtype=bool)
    for cx in (16, 48, 80, 112):
        fill(img, cx - 3, 108, cx + 3, 122, (206, 184, 140))
        fill(img, cx - 3, 108, cx - 2, 122, (236, 218, 176))
        fill(img, cx + 2, 108, cx + 3, 122, (140, 118, 84))
        fill(img, cx - 1, 105, cx + 1, 108, (30, 22, 16))
        for dy in range(11):
            half = 3.0 * math.sin(math.pi * (dy + 1) / 12.0) ** 0.8
            y = 104 - dy
            t = dy / 10.0
            col = np.array([255, 236, 150]) * (1 - t) + np.array([232, 120, 28]) * t
            for dx in range(-3, 4):
                if abs(dx) <= half:
                    img[y, cx + dx] = col
                    mask[y, cx + dx] = True
    return img, mask


TEXTURES = [("kit_iron", tex_iron), ("kit_deck", tex_deck), ("kit_timber", tex_timber), ("kit_hazard", tex_hazard),
            ("kit_trim", tex_trim), ("kit_lamp", tex_lamp), ("kit_basalt", tex_basalt), ("kit_relief", tex_relief),
            ("kit_rune", tex_rune), ("kit_tstone", tex_temple_stone), ("kit_tcrim", tex_temple_crimson),
            ("kit_teave", tex_temple_eave), ("kit_tcandle", tex_temple_candle)]


def quantize(img, mask, pal):
    p = np.frombuffer(pal, dtype=np.uint8).astype(int).reshape(256, 3)
    px = np.clip(img, 0, 255).reshape(-1, 3)

    def near(lo, hi, v):
        d = ((v[:, None, :] - p[None, lo:hi, :]) ** 2).sum(-1)
        return lo + d.argmin(1)

    out = near(0, 224, px)
    if mask is not None:
        m = mask.reshape(-1)
        out[m] = near(224, 255, px[m])
    return out.astype(np.uint8).reshape(TS, TS)


def build_wad(work, preview=False):
    pal = read(pak_files(str(REPO / "run/id1/pak0.pak")), "gfx/palette.lmp")
    lumps, tiles = [], []
    for name, fn in TEXTURES:
        assert len(name) <= 15, f"WAD2/miptex name > 15 chars: {name}"
        img, mask = fn()
        idx = quantize(img, mask, pal)
        assert idx.max() < 255 and (mask is not None or idx.max() < 224), name
        if mask is not None:
            assert ((idx >= 224) <= mask).all(), name  # fullbright only inside the glow mask
        lumps.append((name, miptex(name, TS, TS, idx.tobytes())))
        if preview:
            p = np.frombuffer(pal, dtype=np.uint8).reshape(256, 3)
            tiles.append(p[idx])
    path = work / "utw_kit.wad"
    path.write_bytes(wad(lumps))
    if preview:
        from PIL import Image
        sheet = np.concatenate(tiles, axis=1)
        Image.fromarray(sheet).resize((sheet.shape[1] * 2, sheet.shape[0] * 2), Image.NEAREST).save(work / "utw_kit_preview.png")
    return path


# =============================================================== brush geometry
WAD_PATH = "/tmp/r3kit/utw_kit.wad"
SQ = math.sqrt(2.0)


def fmt(p):
    return "( %g %g %g )" % tuple(round(float(v), 3) + 0.0 for v in p)


def axes_for(n):
    """Valve-220 texture axes for a face with outward normal n (upright on walls, x/-y on floors)."""
    if abs(n[2]) >= 0.7:
        return np.array([1.0, 0, 0]), np.array([0, -1.0, 0])
    u = np.cross([0, 0, 1.0], n)
    u /= np.linalg.norm(u)
    v = -(np.array([0, 0, 1.0]) - n * n[2])
    v /= np.linalg.norm(v)
    return u, v


def face_key(n):
    k = int(np.abs(n).argmax())
    if abs(n[k]) < 0.85:
        return "bevel"
    return "xyz"[k] + ("p" if n[k] > 0 else "n")


def brush(points, tex, faces=None, fit=False):
    """Convex brush through the points. faces maps xn/xp/yn/yp/zn/zp/bevel/side to a texture name or to
    {'tex', 'fit'} (one copy across the face) or {'tex', 'anchor': (point, utexel, vtexel)} (texel at a world point)."""
    faces = faces or {}
    pts = np.round(np.array(points, dtype=float), 3)
    h = ConvexHull(pts)
    seen, out = {}, []
    for simplex, eq in zip(h.simplices, h.equations):
        key = tuple(np.round(eq, 3) + 0.0)
        if key in seen:
            continue
        seen[key] = 1
        a, b, c = pts[simplex]
        n = eq[:3]
        if np.dot(np.cross(a - b, c - b), n) < 0:
            b, c = c, b
        spec = faces.get(face_key(n)) or faces.get("side") or tex
        if isinstance(spec, str):
            spec = {"tex": spec, "fit": fit}
        u, v = axes_for(n)
        su = sv = 1.0
        ou = ov = 0.0
        if spec.get("fit"):
            on = pts[np.abs(pts @ n + eq[3]) < 1e-3]
            pu, pv = on @ u, on @ v
            su, sv = max(pu.max() - pu.min(), 1.0) / TS, max(pv.max() - pv.min(), 1.0) / TS
            ou, ov = -pu.min() / su, -pv.min() / sv
        elif spec.get("anchor"):
            pt, ut, vt = spec["anchor"]
            ou, ov = ut - float(np.dot(pt, u)), vt - float(np.dot(pt, v))
        f = "%s %s %s %s [ %.4f %.4f %.4f %.3f ] [ %.4f %.4f %.4f %.3f ] 0 %.5f %.5f" % (
            fmt(a), fmt(b), fmt(c), spec["tex"], *u, ou, *v, ov, su, sv)
        out.append(f)
    return "{\n" + "\n".join(out) + "\n}"


def box(x0, x1, y0, y1, z0, z1, tex, faces=None, fit=False):
    pts = [(x, y, z) for x in (x0, x1) for y in (y0, y1) for z in (z0, z1)]
    return brush(pts, tex, faces, fit)


def rotz(pts, deg, around=(0, 0)):
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    return [(c * (x - around[0]) - s * (y - around[1]) + around[0], s * (x - around[0]) + c * (y - around[1]) + around[1], z)
            for x, y, z in pts]


def lbox(x0, x1, y0, y1, z0, z1, tex, yaw=0, faces=None, fit=False, center=(0, 0)):
    """Box in a local frame (x forward) turned by yaw about the origin, then moved to `center`."""
    pts = rotz([(x, y, z) for x in (x0, x1) for y in (y0, y1) for z in (z0, z1)], yaw)
    pts = [(x + center[0], y + center[1], z) for x, y, z in pts]
    return brush(pts, tex, faces, fit)


def prism_xz(poly, y0, y1, tex, faces=None):
    return brush([(x, y, z) for x, z in poly for y in (y0, y1)], tex, faces)


def prism_yz(poly, x0, x1, tex, faces=None):
    return brush([(x, y, z) for y, z in poly for x in (x0, x1)], tex, faces)


def bar(p0, p1, th, tex, faces=None):
    """A square-section bar between two points."""
    p0, p1 = np.array(p0, float), np.array(p1, float)
    d = (p1 - p0) / np.linalg.norm(p1 - p0)
    side = np.cross(d, [0, 0, 1.0])
    if np.linalg.norm(side) < 1e-6:
        side = np.array([1.0, 0, 0])
    side /= np.linalg.norm(side)
    nrm = np.cross(side, d)
    pts = [p + side * a * th / 2 + nrm * b * th / 2 for p in (p0, p1) for a in (-1, 1) for b in (-1, 1)]
    return brush(pts, tex, faces)


def wedge(ap0, ap1, k, z0, z1, tex, faces=None):
    """One of eight octagon segments (apothems ap0..ap1) centred on angle 45k, flats facing 0/45/90... degrees."""
    a1, a2 = math.radians(45 * k - 22.5), math.radians(45 * k + 22.5)
    r = lambda ap: ap / math.cos(math.radians(22.5))
    pts = [(r(ap) * math.cos(a), r(ap) * math.sin(a), z) for ap in (ap0, ap1) for a in (a1, a2) for z in (z0, z1)]
    return brush(pts, tex, faces)


def octagon_poly(ap):
    r = ap / math.cos(math.radians(22.5))
    return [(r * math.cos(math.radians(22.5 + 45 * i)), r * math.sin(math.radians(22.5 + 45 * i))) for i in range(8)]


def clip_poly(poly, nx, ny, d):
    """Keep the part of a convex polygon with nx*x + ny*y <= d."""
    out = []
    for i in range(len(poly)):
        p, q = poly[i], poly[(i + 1) % len(poly)]
        fp, fq = nx * p[0] + ny * p[1] - d, nx * q[0] + ny * q[1] - d
        if fp <= 0:
            out.append(p)
        if (fp < 0 < fq) or (fq < 0 < fp):
            t = fp / (fp - fq)
            out.append((p[0] + t * (q[0] - p[0]), p[1] + t * (q[1] - p[1])))
    return out


def extrude(poly, z0, z1, tex, faces=None):
    return brush([(x, y, z) for x, y in poly for z in (z0, z1)], tex, faces)


def light(x, y, z, val=200, color=None):
    col = '\n"_color" "%g %g %g"' % tuple(color) if color else ""
    return '{\n"classname" "light"\n"origin" "%d %d %d"\n"light" "%d"%s\n}' % (round(x), round(y), round(z), val, col)


IRON, DECK, TIMBER, HAZARD, TRIM, LAMP, BASALT, RELIEF, RUNE = (
    "kit_iron", "kit_deck", "kit_timber", "kit_hazard", "kit_trim", "kit_lamp", "kit_basalt", "kit_relief", "kit_rune")
STONE, CRIMSON, EAVE, CANDLE = "kit_tstone", "kit_tcrim", "kit_teave", "kit_tcandle"


# =============================================================== the fourteen modules
def pier_collar():
    B, L = [], []
    for k in range(8):  # collar segments, apothem 84..128, z 0..108
        B.append(wedge(84, 128, k, 0, 108, IRON if k % 2 == 0 else TIMBER, {"zp": IRON}))
        B.append(wedge(128, 136, k, 56, 88, IRON))  # the riveted band
        B.extend(_piling(k))
    for yaw in (0, 90, 180, 270):  # amber cage lantern brackets at +-X, +-Y
        B.append(lbox(136, 144, -12, 12, 60, 112, IRON, yaw))
        B.append(lbox(144, 162, -4, 4, 66, 74, IRON, yaw))
        B.append(lbox(144, 160, -10, 10, 100, 106, IRON, yaw))
        B.append(lbox(144, 160, -10, 10, 74, 100, LAMP, yaw, fit=True))
        a = math.radians(yaw)
        L.append(light(176 * math.cos(a), 176 * math.sin(a), 88, 190))
    L.append(light(0, 0, 60, 110))
    return B, L


def _piling(k):
    """I-beam piling under collar segment k, z -96..0, web along the radius."""
    ang = 45 * k
    c = (106 * math.cos(math.radians(ang)), 106 * math.sin(math.radians(ang)))
    return [lbox(-12, -7, -14, 14, -96, 0, IRON, ang, center=c),
            lbox(7, 12, -14, 14, -96, 0, IRON, ang, center=c),
            lbox(-7, 7, -3, 3, -96, 0, IRON, ang, center=c)]


def bridge_span():
    B, L = [], []
    B.append(box(-176, 176, -76, 76, -16, 0, IRON, {"zp": DECK}))
    for s in (-1, 1):  # hazard lips over the abutments
        x0, x1 = (176, 192) if s > 0 else (-192, -176)
        B.append(box(x0, x1, -76, 76, -16, 0, IRON, {"zp": HAZARD}))
        # angled abutment pier, wider at the deck, down to z -96
        B.append(prism_xz([(s * 140, -16), (s * 192, -16), (s * 192, -96), (s * 160, -96)], -52, 52, BASALT))
        for sy in (-1, 1):  # steel pilings flanking the abutment
            B.append(box(s * 152 - 8, s * 152 + 8, sy * 64 - 8, sy * 64 + 8, -96, -16, IRON))
    xs = [-184 + 46 * i for i in range(9)]
    for sy in (-1, 1):
        y0, y1 = sorted((sy * 64, sy * 72))
        B.append(box(-184, 184, y0, y1, 0, 8, IRON))
        B.append(box(-184, 184, y0, y1, 32, 40, IRON))
        for x in xs:
            B.append(box(x - 4, x + 4, y0, y1, 8, 32, IRON))
        for i in range(8):
            xa, xb = xs[i] + 4, xs[i + 1] - 4
            za, zb = (8, 32) if i % 2 == 0 else (32, 8)
            B.append(prism_xz([(xa, za), (xa, za + (4 if za == 8 else -4)), (xb, zb + (-4 if zb == 32 else 4)), (xb, zb)], y0, y1, IRON))
    for sx in (-1, 1):  # under-deck cage lamps
        B.append(box(sx * 80 - 8, sx * 80 + 8, -8, 8, -28, -16, LAMP, fit=True))
        L.append(light(sx * 80, 0, -44, 170))
    L.append(light(0, 0, 60, 110))
    return B, L


def gantry_deck():
    B, L = [], []
    B.append(box(-80, -64, -112, 112, -96, 16, IRON))  # wall anchor plate
    for x0, x1, t in ((-64, -40, TIMBER), (-40, -4, DECK), (-4, 20, TIMBER), (20, 60, DECK)):
        B.append(box(x0, x1, -128, 128, -16, 0, IRON, {"zp": t}))
    B.append(box(60, 72, -128, 128, -16, 0, IRON, {"zp": HAZARD}))
    for sy in (-1, 1):
        y0, y1 = sorted((sy * 84, sy * 100))
        B.append(prism_xz([(-64, -88), (-64, -66), (48, -16), (48, -36)], y0, y1, IRON))
        r0, r1 = sorted((sy * 120, sy * 126))
        B.append(box(-64, 72, r0, r1, 30, 38, IRON))
        B.append(box(-64, 72, r0, r1, 14, 18, IRON))
        for x in (-60, 0):
            B.append(box(x - 4, x + 4, r0, r1, 0, 30, IRON))
        B.append(box(68, 72, r0, r1, 0, 30, IRON))
    # tall lantern stanchion at the +x,+y front corner
    B.append(box(56, 64, 112, 120, 0, 72, IRON))
    B.append(box(52, 68, 106, 124, 72, 96, LAMP, fit=True))
    B.append(box(52, 68, 106, 124, 96, 100, IRON))
    L.append(light(78, 116, 84, 180))
    L.append(light(0, 0, 70, 120))
    return B, L


def bulkhead_arch():
    B, L = [], []
    for s in (-1, 1):
        y0, y1 = sorted((s * 84, s * 128))
        B.append(box(-36, 36, y0, y1, 0, 152, TIMBER))
        B.append(box(-28, 28, y0 + (4 if s > 0 else -4), y1 - (4 if s > 0 else -4), -96, 0, IRON))  # jamb pilings
        for z0 in (28, 100):  # iron strap bands, standing 4 proud on both faces
            for fx in (-1, 1):
                xa, xb = sorted((fx * 36, fx * 40))
                B.append(box(xa, xb, y0, y1, z0, z0 + 14, IRON))
        for fx in (-1, 1):  # 45 degree knee gussets on the outer corner of each jamb/lintel joint
            xa, xb = sorted((fx * 36, fx * 46))
            B.append(prism_yz([(s * 84, 120), (s * 84, 152), (s * 116, 152)], xa, xb, IRON))
    B.append(box(-36, 36, -132, 132, 152, 196, TIMBER))
    for fx in (-1, 1):
        xa, xb = sorted((fx * 36, fx * 40))
        B.append(box(xa, xb, -132, 132, 174, 188, TRIM))
    for s in (-1, 1):  # twin survey beacons
        B.append(box(-10, 10, s * 108 - 10, s * 108 + 10, 196, 200, IRON))
        B.append(box(-10, 10, s * 108 - 10, s * 108 + 10, 200, 218, LAMP, fit=True))
        L.append(light(24, s * 108, 212, 170))
        L.append(light(-24, s * 108, 212, 170))
    L.append(light(0, 0, 100, 110))
    return B, L


def headframe():
    B, L = [], []
    R = octagon_poly(108)
    B.append(extrude(R, -12, 0, IRON, {"zp": DECK}))
    for nx, ny, d in ((1, 0, -36), (-1, 0, -36)):  # four plates around a sunken 72 x 72 grate recess, 8 deep
        pass
    east = clip_poly(R, -1, 0, -36)
    west = clip_poly(R, 1, 0, -36)
    mid = clip_poly(clip_poly(clip_poly(R, 1, 0, 36), -1, 0, 36), 0, -1, -36)
    mid2 = clip_poly(clip_poly(clip_poly(R, 1, 0, 36), -1, 0, 36), 0, 1, -36)
    for poly in (east, west, mid, mid2):
        B.append(extrude(poly, 0, 8, DECK))
    B.append(box(-36, 36, -36, 36, -4, 0, IRON, {"zp": HAZARD}))  # recess floor under the grate frame
    for sx in (-1, 1):
        for sy in (-1, 1):
            B.append(box(sx * 66 - 9, sx * 66 + 9, sy * 66 - 9, sy * 66 + 9, -96, -12, IRON))
    for sx in (-1, 1):  # leaning timber A-frame legs, at |y| 66..86, to the crown beam
        for sy in (-1, 1):
            pts = [(sx * 60 + a * 10, sy * 76 + b * 10, 8) for a in (-1, 1) for b in (-1, 1)]
            pts += [(sx * 16 + a * 10, sy * 76 + b * 10, 192) for a in (-1, 1) for b in (-1, 1)]
            B.append(brush(pts, TIMBER))
    for sy in (-1, 1):
        y0, y1 = sorted((sy * 66, sy * 86))
        B.append(box(-27, 27, y0, y1, 96, 108, TIMBER))
        B.append(box(-15, 15, y0, y1, 148, 160, TIMBER))
    B.append(box(-28, 28, -92, 92, 192, 216, IRON))
    for sy in (-1, 1):
        y0, y1 = sorted((sy * 70, sy * 80))
        B.append(box(-31, 31, y0, y1, 190, 218, TRIM))
    B.append(box(-2, 2, -2, 2, 180, 192, IRON))  # chain and hanging cage lamp
    B.append(box(-10, 10, -10, 10, 160, 180, LAMP, fit=True))
    L.append(light(0, 0, 132, 200))
    B.append(box(-28, 28, -72, -52, 8, 44, IRON, {"zp": TRIM}))  # winch box
    L.append(light(0, 0, 60, 80))
    return B, L


def agartha_plinth():
    B, L = [], []
    B.append(box(-128, 128, -128, 128, -96, -48, BASALT))
    B.append(box(-124, 124, -124, 124, -48, 0, BASALT))
    B.append(box(-120, 120, -120, 120, 0, 16, BASALT))
    rel = {"side": RELIEF, "zp": BASALT, "zn": BASALT}
    B.append(box(-104, 104, -88, 88, 16, 32, BASALT, rel))  # step 2 is a cross, its corners notched for the buttresses
    B.append(box(-88, 88, -104, -88, 16, 32, BASALT, rel))
    B.append(box(-88, 88, 88, 104, 16, 32, BASALT, rel))
    # top dais (+-88, z 32..48) with a recessed rune groove 4 wide, 3 deep, inset 12
    for x0, x1, y0, y1 in ((-88, 88, 76, 88), (-88, 88, -88, -76), (76, 88, -76, 76), (-88, -76, -76, 76)):
        B.append(box(x0, x1, y0, y1, 32, 48, BASALT, {"zp": BASALT}))
    B.append(box(-72, 72, -72, 72, 32, 48, BASALT))
    for s in (-1, 1):
        for xa, xb in ((-76, 0), (0, 76)):  # N/S grooves: gold line along x
            yc = s * 74
            B.append(box(xa, xb, yc - 2, yc + 2, 32, 45, BASALT, {"zp": {"tex": RUNE, "anchor": ((xa, yc, 45), 66, 64)}}))
        for ya, yb in ((-72, 0), (0, 72)):  # E/W grooves: teal line along y
            xc = s * 74
            B.append(box(xc - 2, xc + 2, ya, yb, 32, 45, BASALT, {"zp": {"tex": RUNE, "anchor": ((xc, yb, 45), 64, 66)}}))
    for sx in (-1, 1):  # beveled corner buttresses on the step-1 corners
        for sy in (-1, 1):
            pts = [(sx * x, sy * y, 16) for x in (88, 120) for y in (88, 120)]
            pts += [(sx * x, sy * y, 60) for x in (94, 112) for y in (94, 112)]
            B.append(brush(pts, BASALT, {"side": RELIEF, "zp": BASALT, "bevel": BASALT}))
    for x, y in ((0, 0), (0, 0)):
        pass
    L += [light(0, 0, 120, 160), light(150, 150, 70, 90), light(-150, 150, 70, 90), light(150, -150, 70, 90), light(-150, -150, 70, 90)]
    return B, L


def agartha_gate():
    B, L = [], []
    for s in (-1, 1):
        pts = []
        for z, xh, yo, yi in ((0, 44, 148, 84), (156, 40, 138, 84)):
            pts += [(sx * xh, s * y, z) for sx in (-1, 1) for y in (yi, yo)]
        B.append(brush(pts, BASALT, {"side": BASALT, "bevel": RELIEF}))
        y0, y1 = sorted((s * 84, s * 152))
        B.append(box(-52, 52, y0, y1, -96, 0, BASALT))
    for s in (-1, 1):  # lintel halves, trapezoid in y/z, flanking the keystone
        pts = [(sx * 44, s * y, 156) for sx in (-1, 1) for y in (32, 160)]
        pts += [(sx * 38, s * y, 228) for sx in (-1, 1) for y in (32, 136)]
        B.append(brush(pts, BASALT, {"bevel": BASALT}))
    B.append(box(-44, 44, -32, 32, 156, 212, BASALT))
    B.append(box(-38, 38, -32, 32, 212, 236, BASALT))
    for fx in (-1, 1):  # the single rune emblem, 4 proud on both faces
        xa, xb = sorted((fx * 44, fx * 48))
        B.append(box(xa, xb, -20, 20, 172, 204, BASALT, {("xp" if fx > 0 else "xn"): {"tex": RUNE, "fit": True}}))
    L += [light(80, 0, 80, 170), light(-80, 0, 80, 170), light(0, 0, 120, 110)]
    return B, L


def agartha_shrine():
    B, L = [], []
    B.append(extrude(octagon_poly(76), -96, 0, BASALT))
    t = math.tan(math.radians(14))
    for s in (-1, 1):
        B.append(box(-20, 20, s * 76, s * 112, -96, 0, BASALT) if s > 0 else box(-20, 20, -112, -76, -96, 0, BASALT))
    r = lambda ap: ap / math.cos(math.radians(22.5))

    def ring(ap, z):
        return [(r(ap) * math.cos(math.radians(22.5 + 45 * i)), r(ap) * math.sin(math.radians(22.5 + 45 * i)), z) for i in range(8)]
    B.append(brush(ring(56, 0) + ring(52, 20), BASALT, {"bevel": BASALT, "side": BASALT}))
    B.append(brush(ring(52, 20) + ring(52, 44), BASALT, {"side": RELIEF, "bevel": RELIEF, "zp": BASALT}))
    B.append(brush(ring(52, 44) + ring(56, 64), BASALT, {"bevel": BASALT, "side": BASALT, "zp": BASALT}))
    h = 152
    for s in (-1, 1):  # stelae at y +-96, leaning ~14 degrees toward the pedestal
        yb, yt = s * 96, s * 96 - s * h * t
        pts = [(x, yb + s * hy, 0) for x in (-12, 12) for hy in (-12, 12)]
        pts += [(x, yt + s * hy, h) for x in (-8, 8) for hy in (-10, 10)]
        pts += [(x, yt + s * hy, h + 10) for x in (-5, 5) for hy in (-6, 6)]  # chiselled tip
        B.append(brush(pts, BASALT, {"xp": RELIEF, "xn": RELIEF}))
        # inlay strip on the inward face: 4 wide, z 20..136, standing 2 proud
        yin = lambda z: s * 96 - s * z * t - s * (12 - 2 * z / h)
        nrm = np.array([0, -s * math.cos(math.radians(14)), -math.sin(math.radians(14))])  # outward-of-inward-face, toward origin and a little down
        nrm = np.array([0, -s, 0]) * math.cos(math.radians(14)) + np.array([0, 0, 1.0]) * (math.sin(math.radians(14)) * -1)
        nrm /= np.linalg.norm(nrm)
        sp = []
        for z in (20, 136):
            for x in (-2, 2):
                p = np.array([x, yin(z), z])
                sp += [tuple(p), tuple(p + nrm * 2)]
        B.append(brush(sp, RUNE, {"side": {"tex": RUNE, "anchor": ((0, yin(20), 20), 64, 66)}}))
        L.append(light(0, s * 40, 90, 70))
    L.append(light(0, 0, 100, 150))
    return B, L


def _ibeam(cx, cy, z0, z1, tex=IRON):
    """Steel I-beam piling, web along x, centred on (cx, cy)."""
    return [box(cx - 8, cx - 4, cy - 8, cy + 8, z0, z1, tex), box(cx + 4, cx + 8, cy - 8, cy + 8, z0, z1, tex),
            box(cx - 4, cx + 4, cy - 2, cy + 2, z0, z1, tex)]


def scaffold_tower():
    """Two-level Workshop watchtower: ground deck, lookout deck at z 140 with a front parapet over +X, roof canopy with twin
    floodlights, and an eight-step stair outside the -Y face (rise 16, tread 32) that arrives at the deck's -Y side."""
    B, L = [], []
    B.append(box(-76, 76, -76, 76, -12, 0, IRON, {"zp": DECK}))  # ground deck
    for x0, x1, y0, y1 in ((-76, 76, 70, 76), (-76, 76, -76, -70), (70, 76, -70, 70), (-76, -70, -70, 70)):
        B.append(box(x0, x1, y0, y1, -12, 0, IRON, {"zp": HAZARD}))  # hazard rim
    for sx in (-1, 1):
        for sy in (-1, 1):
            cx, cy = sx * 64, sy * 64
            B.extend(_ibeam(cx, cy, -96, -12))  # rock-anchor pilings
            B.append(box(cx - 6, cx + 6, cy - 6, cy + 6, 0, 236, TIMBER if sx > 0 else IRON))  # corner legs
            B.append(box(cx - 8, cx + 8, cy - 8, cy + 8, 0, 14, IRON))  # foot plates
            for z in (62, 188):  # iron strap bands
                B.append(box(cx - 8, cx + 8, cy - 8, cy + 8, z, z + 8, IRON))
    for z0, z1 in ((14, 116), (140, 224)):  # diagonal X-bracing on the +Y and -X faces
        zi0, zi1 = z0 + 4, z1
        for a, b in ((-1, 1), (1, -1)):
            B.append(bar((a * 64, 64, zi0), (b * 64, 64, zi1), 6, IRON))
            B.append(bar((-64, a * 64, zi0), (-64, b * 64, zi1), 6, IRON))
    for z in (60, 116):  # cross girts
        B.append(box(-64, 64, 61, 67, z, z + 6, IRON))
        B.append(box(-67, -61, -64, 64, z, z + 6, IRON))
    B.append(box(-76, 76, -76, 76, 128, 140, IRON, {"zp": DECK}))  # lookout deck
    for x0, x1, y0, y1 in ((-76, 76, 70, 76), (-76, 76, -76, -70), (70, 76, -70, 70), (-76, -70, -70, 70)):
        B.append(box(x0, x1, y0, y1, 128, 140, IRON, {"zp": HAZARD}))
    B.append(box(66, 76, -76, 76, 140, 160, TIMBER, {"zp": IRON}))  # front shooting parapet over +X
    B.append(box(62, 76, -76, 76, 160, 166, IRON))
    for y0, y1 in ((-76, -68), (68, 76)):  # parapet end posts
        B.append(box(62, 76, y0, y1, 140, 176, IRON))
    for y0, y1, x0, x1 in ((70, 76, -76, 62), (-76, -70, -76, 36)):  # waist railings: +Y side, -Y side (open at the stair head)
        B.append(box(x0, x1, y0, y1, 168, 174, IRON))
        B.append(box(x0, x1, y0 + 1, y1 - 1, 152, 156, IRON))
        for x in range(x0 + 4, x1, 56):
            B.append(box(x - 3, x + 3, y0, y1, 140, 168, IRON))
    B.append(box(-76, -70, -76, 76, 168, 174, IRON))  # back railing
    B.append(box(-76, -70, -75, 75, 152, 156, IRON))
    for y in range(-72, 76, 48):
        B.append(box(-76, -70, y - 3, y + 3, 140, 168, IRON))
    B.append(box(-80, 80, -80, 80, 236, 248, TIMBER, {"zp": IRON, "zn": TIMBER}))  # roof canopy
    for x in range(-72, 80, 24):  # corrugation ribs
        B.append(box(x - 3, x + 3, -80, 80, 248, 252, IRON))
    for sy in (-1, 1):  # twin floodlight cages under the roof's front edge
        yc = sy * 38
        B.append(box(46, 50, yc - 2, yc + 2, 232, 236, IRON))
        B.append(box(40, 56, yc - 8, yc + 8, 214, 232, LAMP, fit=True))
        B.append(box(40, 56, yc - 8, yc + 8, 210, 214, IRON))
        L.append(light(48, yc, 196, 210))
    # exterior stair along -Y: tread i spans x (44 - 32 * (7 - i)) .. +32, top 16 * (i + 1); the last step meets the deck
    for i in range(8):
        x1 = 76 - 32 * (7 - i)
        B.append(box(x1 - 32, x1, -116, -76, -12, 16 * (i + 1), IRON, {"zp": DECK if i < 7 else HAZARD}))
    B.append(prism_xz([(-180, -12), (-180, 16), (76, 128), (76, -12)], -120, -116, IRON))
    for x in (-164, 76 - 32 * 7 + 16, 60):  # stair foot/head pilings
        B.extend(_ibeam(x, -100, -96, -12))
    for i in (1, 3, 5, 7):  # outer rail posts + rail
        x = -164 + 32 * i
        B.append(box(x - 3, x + 3, -120, -116, 16 * (i + 1), 16 * (i + 1) + 36, IRON))
    B.append(bar((-132, -118, 32 + 36), (60, -118, 128 + 36), 5, IRON))
    L += [light(0, 0, 70, 130), light(0, 0, 190, 150), light(-100, -96, 60, 120), light(60, -96, 160, 140)]
    return B, L


def stair_flight():
    """Bolted pit-wall stair run, climbing +X from a bottom landing to a top landing 128 up: seven 32-tread steps of
    rise 16 plus the 32-long top landing (z 116..128 deck), iron stringers, outer rail on +Y, lantern post up top."""
    B, L = [], []
    B.append(box(-144, -112, -48, 48, -12, 0, IRON, {"zp": DECK}))  # bottom landing
    B.append(box(-144, -136, -48, 48, -12, 0, IRON, {"zp": HAZARD}))
    for i in range(7):
        x0 = -112 + 32 * i
        B.append(box(x0, x0 + 32, -44, 44, -12, 16 * (i + 1), IRON, {"zp": DECK}))
    B.append(box(112, 144, -44, 44, -12, 116, IRON))
    B.append(box(112, 144, -44, 44, 116, 128, IRON, {"zp": DECK}))  # top landing slab
    B.append(box(112, 120, -44, 44, 116, 128, IRON, {"zp": HAZARD}))
    for sy in (-1, 1):  # stringers hugging the flight
        y0, y1 = sorted((sy * 44, sy * 48))
        B.append(prism_xz([(-112, -12), (-112, 0), (112, 112), (144, 128), (144, -12)], y0, y1, IRON))
    for x in (-128, 128):  # buried wall-anchor brackets under both landings
        for y in (-32, 32):
            B.extend(_ibeam(x, y, -96, -12))
    B.append(box(-144, -136, -48, 48, -96, -12, IRON))
    B.append(box(136, 144, -48, 48, -96, 116, IRON))
    for i in range(8):  # outer rail posts on +Y
        x = -96 + 32 * i if i < 7 else 128
        zt = 16 * (i + 1) if i < 7 else 128
        B.append(box(x - 3, x + 3, 40, 46, zt, zt + 36, IRON))
    B.append(bar((-96, 43, 52), (128, 43, 164), 5, IRON))
    B.append(bar((-96, 43, 36), (128, 43, 148), 4, IRON))
    B.append(box(-144, -112, 40, 46, 0, 36, IRON))  # landing rail
    B.append(box(124, 136, 36, 44, 128, 156, IRON))  # lantern post + cage
    B.append(box(120, 140, 32, 48, 156, 172, LAMP, fit=True))
    L += [light(112, 24, 150, 180), light(-120, 0, 70, 110), light(0, 0, 70, 100)]
    return B, L


def rim_walkway():
    """Cantilevered pit-edge overlook: wall plate and pilings at -X, a grated deck jutting out +X with hazard lip, knee
    struts below, railings on both sides, a low parapet at the nose and a searchlight stanchion in the +X +Y corner."""
    B, L = [], []
    B.append(box(-72, -48, -60, 60, -96, 16, IRON))  # wall anchor plate
    for y in (-44, 44):
        B.extend(_ibeam(-60, y, -96, -16))
    B.append(box(-48, 148, -64, 64, -16, 0, IRON, {"zp": DECK}))  # grated deck
    B.append(box(132, 148, -64, 64, -16, 0, IRON, {"zp": HAZARD}))
    for sy in (-1, 1):
        y0, y1 = sorted((sy * 36, sy * 44))
        B.append(bar((-52, sy * 40, -88), (112, sy * 40, -16), 8, IRON))  # diagonal knee-struts
        B.append(box(-52, 112, y0, y1, -20, -16, IRON))
        r0, r1 = sorted((sy * 58, sy * 64))
        B.append(box(-48, 148, r0, r1, 32, 38, IRON))  # rails
        B.append(box(-48, 148, r0, r1, 16, 20, IRON))
        for x in range(-40, 148, 56):
            B.append(box(x - 3, x + 3, r0, r1, 0, 32, IRON))
    B.append(box(140, 148, -64, 64, 0, 22, TIMBER, {"zp": IRON}))  # nose parapet
    B.append(box(-48, -40, -64, 64, 0, 40, IRON))  # back kick-rail
    B.append(box(124, 136, 44, 52, 0, 72, IRON))  # searchlight stanchion
    B.append(box(120, 140, 40, 56, 72, 96, LAMP, fit=True))
    B.append(box(120, 140, 40, 56, 96, 104, IRON))
    L += [light(124, 32, 88, 190), light(0, 0, 60, 120), light(100, 0, -40, 90)]
    return B, L


# ---- buried Seal Cult / Agartha temple connectors (+X is the travel axis, entry at -X, exit at +X) ----
WARM = None  # the engine reads no .lit, so baked light stays white: colour comes from KitGlow dressing
CYAN = None
ICEBLUE = None


def _banded(x0, x1, y0, y1, z0, z1, inner, zo=0):
    """Wall block whose inward face (key `inner`) carries stone, trim, crimson banner, trim, stone bands about floor zo."""
    out, cuts = [], [(z0, zo + 56, STONE), (zo + 56, zo + 72, EAVE), (zo + 72, zo + 128, CRIMSON), (zo + 128, zo + 144, EAVE), (zo + 144, z1, STONE)]
    for a, b, t in cuts:
        a, b = max(a, z0), min(b, z1)
        if b > a:
            out.append(box(x0, x1, y0, y1, a, b, STONE, {"side": STONE, inner: t}))
    return out


def _portal(sx, xi, xo, hy, zf, opening, ztop, rune):
    """A battered stone portal wall at +-X: 160 clear (y -80..80) and `opening` tall above floor zf, crimson banner lintel,
    stepped eaves and a cyan rune keystone on its inward face."""
    xa, xb = sorted((sx * xi, sx * xo))
    inn = "xn" if sx > 0 else "xp"
    B = []
    for sy in (-1, 1):
        y0, y1 = sorted((sy * 80, sy * hy))
        B.append(box(xa, xb, y0, y1, zf, ztop, STONE, {"side": STONE, inn: CRIMSON}))
        ya, yb = sorted((sy * 80, sy * 128))
        B.append(prism_xz([(sx * xi, zf), (sx * (xi - 24), zf), (sx * xi, zf + opening)], ya, yb, STONE))  # battered pilaster
        a, b = sorted((sy * 20, sy * 80))
        B.append(box(xa, xb, a, b, zf + opening, ztop, CRIMSON))
    key = {"side": STONE, inn: {"tex": RUNE, "fit": True}} if rune else {"side": STONE}
    B.append(box(xa, xb, -20, 20, zf + opening, ztop, STONE, key))
    for i, (d, h) in enumerate(((8, 12), (16, 12))):  # eave steps, the upper one projecting further
        ea, eb = sorted((sx * xi, sx * (xi - d)))
        z0 = zf + opening + 8 + 12 * i
        B.append(box(ea, eb, -96 - 12 * i, 96 + 12 * i, z0, z0 + h, EAVE))
    return B


def _pillar(x, y, ztop):
    cap = ztop - 16
    return [box(x - 18, x + 18, y - 18, y + 18, 0, 32, STONE),
            box(x - 14, x + 14, y - 14, y + 14, 32, 64, STONE),
            box(x - 14, x + 14, y - 14, y + 14, 64, 112, CRIMSON),
            box(x - 14, x + 14, y - 14, y + 14, 112, cap, STONE),
            box(x - 20, x + 20, y - 20, y + 20, cap, ztop, EAVE)]


def _rib(x, w, ylo, yhi, zb, th=28, peak=16):
    top = lambda y: zb + th + peak * (1 - abs(y) / 176.0)
    pts = [(x - w / 2, y, z) for y in (ylo, yhi) for z in (zb, top(y))] + [(x + w / 2, y, z) for y in (ylo, yhi) for z in (zb, top(y))]
    if ylo < 0 < yhi:
        pts += [(x - w / 2, 0, top(0)), (x + w / 2, 0, top(0))]
    return brush(pts, STONE, {"zn": CRIMSON, "side": STONE})


def _niche_wall(xc, hw, sy, yin, ydeep, yout, zlo, zhi, zbase, ztop, xa, xb, zo=0):
    """Wall (inner face yin, outer face yout; sy = +1 for the +Y wall) from xa to xb with a recess hw wide about xc down to
    ydeep, whose back plate is candle-lit stone."""
    inner = "yn" if sy > 0 else "yp"
    ya, yb = sorted((sy * yin, sy * yout))
    B = _banded(xa, xc - hw, ya, yb, zbase, ztop, inner, zo) + _banded(xc + hw, xb, ya, yb, zbase, ztop, inner, zo)
    B.append(box(xc - hw, xc + hw, ya, yb, zhi, ztop, STONE, {"side": STONE, inner: CRIMSON}))
    B.append(box(xc - hw, xc + hw, ya, yb, zbase, zlo, STONE))
    pa, pb = sorted((sy * ydeep, sy * yout))
    B.append(box(xc - hw, xc + hw, pa, pb, zlo, zhi, STONE, {"side": STONE, inner: {"tex": CANDLE, "fit": True}}))
    return B


def temple_cloister():
    """512 u buried monastery hallway: paved central nave between twin colonnades, candle-lit seal niches in the outer
    walls, arch ribs overhead with an ice breach in the roof, battered crimson-lintelled portals at both ends."""
    B, L = [], []
    B.append(box(-256, 256, -176, -48, -96, 0, STONE))
    B.append(box(-256, 256, 48, 176, -96, 0, STONE))
    B.append(box(-256, 256, -48, 48, -96, 0, STONE, {"zp": BASALT}))
    for sx in (-1, 1):
        B += _portal(sx, 240, 256, 176, 0, 156, 228, True)
    for sy in (-1, 1):
        B += _niche_wall(0, 36, sy, 152, 168, 176, 16, 112, 0, 196, -240, 240)
        for x in (-128, 0, 128):
            B += _pillar(x, sy * 96, 164)
    for sy in (-1, 1):  # architraves linking the capitals (the +Y one is broken at the breach)
        ya, yb = sorted((sy * 84, sy * 108))
        spans = [(-240, -48), (48, 240)] if sy > 0 else [(-240, 240)]
        for a, b in spans:
            B.append(box(a, b, ya, yb, 148, 164, STONE, {"zn": EAVE, "zp": STONE}))
    for x in (-128, 0, 128):  # arch ribs; the middle one is cut short at the breach
        B.append(_rib(x, 24, -152, 40 if x == 0 else 152, 164))
    L += [light(-128, 0, 140, 210), light(128, 0, 140, 210), light(0, -80, 150, 190),
          light(0, 100, 215, 170, ICEBLUE)]
    for sy in (-1, 1):
        L.append(light(0, sy * 140, 76, 170, WARM))
        L.append(light(-128, sy * 130, 90, 120, WARM))
        L.append(light(128, sy * 130, 90, 120, WARM))
    for sx in (-1, 1):
        L.append(light(sx * 214, 0, 96, 150, WARM))
        L.append(light(sx * 232, 0, 150, 90, CYAN))
    return B, L


def temple_stairhall():
    """Buried temple stairway climbing +128 over 512 u: lower landing, eight 16 x 32 steps flanked by stepped balustrades
    and a pair of side-aisle perch ledges (reached by small step-ups), upper sanctuary landing with a tall exit portal."""
    B, L = [], []
    B.append(box(-256, -128, -168, 168, -96, 0, STONE, {"zp": STONE}))
    B.append(box(128, 256, -168, 168, -96, 128, STONE, {"zp": BASALT}))
    for i in range(8):
        x0, top = -128 + 32 * i, 16 * (i + 1)
        B.append(box(x0, x0 + 32, -76, 76, -96, top, STONE, {"zp": STONE, "xn": CRIMSON}))
        for sy in (-1, 1):  # stepped balustrade and its eave cap
            ya, yb = sorted((sy * 76, sy * 92))
            B.append(box(x0, x0 + 32, ya, yb, top, top + 36, STONE))
            ca, cb = sorted((sy * 72, sy * 96))
            B.append(box(x0, x0 + 32, ca, cb, top + 36, top + 44, STONE, {"zp": EAVE, "zn": EAVE}))
    for sy in (-1, 1):
        ya, yb = sorted((sy * 92, sy * 156))
        for j in range(4):  # small side step-ups onto the perch ledge
            B.append(box(-128 + 24 * j, -104 + 24 * j, ya, yb, -96, 16 * (j + 1), STONE, {"xn": CRIMSON}))
        B.append(box(-32, 128, ya, yb, -96, 72, STONE, {"zp": STONE, "xp": CRIMSON}))
    for sy in (-1, 1):
        for xa, xb, zo, zt in ((-240, -128, 0, 216), (-128, 0, 32, 248), (0, 128, 64, 296), (128, 240, 128, 336)):
            if xa == 0:  # the candle niche sits over the perch ledge
                B += _niche_wall(32, 24, sy, 156, 164, 168, 88, 184, -96, zt, xa, xb, zo)
            else:
                ya, yb = sorted((sy * 156, sy * 168))
                B += _banded(xa, xb, ya, yb, -96, zt, "yn" if sy > 0 else "yp", zo)
    B += _portal(-1, 240, 256, 168, 0, 152, 216, False)
    B += _portal(1, 240, 256, 168, 128, 152, 336, True)
    for x, zb in ((-192, 172), (-64, 208), (64, 264), (192, 292)):
        B.append(_rib(x, 24, -156, 156, zb))
    L += [light(-192, 0, 140, 200), light(-64, 0, 150, 200), light(64, 0, 230, 210), light(192, 0, 250, 220),
          light(24, 0, 300, 140, ICEBLUE), light(-224, 0, 90, 150, WARM), light(232, 0, 300, 100, CYAN)]
    for sy in (-1, 1):
        L.append(light(32, sy * 140, 150, 160, WARM))
        L.append(light(-96, sy * 120, 80, 100, WARM))
    return B, L


def temple_vault():
    """448 u split-nave seal sanctuary: a stepped seal altar island splits the hall into twin colonnades; crimson-banded
    outer walls with candle niches, battered portals at both ends and a ruined roof open to the ice over the altar."""
    B, L = [], []
    B.append(box(-224, 224, -192, 192, -96, 0, STONE, {"zp": STONE}))
    B.append(box(-224, 224, -48, 48, -96, 0, STONE, {"zp": BASALT}))
    B.append(box(-56, 56, -52, 52, 0, 16, BASALT))
    B.append(box(-44, 44, -40, 40, 16, 32, BASALT, {"side": {"tex": RUNE, "fit": True}, "zp": BASALT}))
    B.append(box(-32, 32, -28, 28, 32, 48, BASALT, {"side": BASALT, "zp": RUNE}))
    for sx in (-1, 1):
        B += _portal(sx, 208, 224, 192, 0, 156, 236, True)
    for sy in (-1, 1):
        B += _niche_wall(0, 32, sy, 168, 184, 192, 16, 112, 0, 196, -208, 208)
        for x in (-140, -70, 70, 140):  # engaged pilasters along the walls
            ya, yb = sorted((sy * 152, sy * 168))
            B.append(box(x - 14, x + 14, ya, yb, 0, 32, STONE))
            B.append(box(x - 12, x + 12, ya, yb, 32, 144, STONE, {"side": STONE, "yn" if sy > 0 else "yp": CRIMSON}))
            B.append(box(x - 16, x + 16, ya, yb, 144, 160, EAVE))
    for xa, xb, ya, yb in ((-224, -88, -192, 192), (88, 224, -192, 192), (-88, 88, 72, 192), (-88, 88, -192, -72)):
        B.append(box(xa, xb, ya, yb, 196, 236, STONE, {"zn": CRIMSON}))  # ruined roof, open over the altar
    L += [light(-120, 0, 150, 200), light(120, 0, 150, 200), light(0, 100, 170, 200), light(0, -100, 170, 200),
          light(0, 0, 120, 170, ICEBLUE), light(0, 0, 60, 120, CYAN)]
    for sy in (-1, 1):
        L.append(light(0, sy * 160, 76, 170, WARM))
    for sx in (-1, 1):
        L.append(light(sx * 196, 0, 96, 150, WARM))
        L.append(light(sx * 214, 0, 150, 90, CYAN))
    return B, L


MODULES = {
    "kit_pier_collar": pier_collar, "kit_bridge_span": bridge_span, "kit_gantry_deck": gantry_deck,
    "kit_bulkhead_arch": bulkhead_arch, "kit_headframe": headframe, "kit_agartha_plinth": agartha_plinth,
    "kit_agartha_gate": agartha_gate, "kit_agartha_shrine": agartha_shrine,
    "kit_scaffold_tower": scaffold_tower, "kit_stair_flight": stair_flight, "kit_rim_walkway": rim_walkway,
    "kit_temple_cloister": temple_cloister, "kit_temple_stairhall": temple_stairhall, "kit_temple_vault": temple_vault,
}


def map_text(name, B, L):
    head = ('{\n"classname" "worldspawn"\n"message" "UTW kit: %s"\n"wad" "%s"\n"_minlight" "48"\n' % (name, WAD_PATH))
    return "// GENERATED by tools/utw_art/build_kit.py (Valve 220)\n" + head + "\n".join(B) + "\n}\n" + "\n".join(L) + "\n"


# =============================================================== compile + verify
def run(cmd, log):
    r = subprocess.run(cmd, cwd=REPO, capture_output=True, text=True)
    log.write_text("$ %s\n%s%s" % (" ".join(cmd), r.stdout, r.stderr))
    if r.returncode:
        raise SystemExit("%s failed (exit %d), see %s" % (" ".join(cmd[:8]), r.returncode, log))
    return r.stdout + r.stderr


def light_cmd():
    """ericw-tools 0.18.1 `light` from nixpkgs has no raytracing backend ("no backend available"), so light comes from
    the 2.0.0-alpha11 build (tools/giant/ericw-tools.nix): $ERICW/light, else the newest one in the nix store."""
    import os
    if os.environ.get("ERICW"):
        return [str(Path(os.environ["ERICW"]) / "light")]
    hits = sorted(Path("/nix/store").glob("*-ericw-tools-2.0.0-alpha11/bin/light"))
    if not hits:
        raise SystemExit("no 2.0 light found: build tools/giant/ericw-tools.nix and set ERICW to its bin dir")
    return [str(hits[-1])]


def bsp_info(path):
    d = Path(path).read_bytes()
    assert d[:4] == b"BSP2", "not BSP2: %s" % path
    lumps = [struct.unpack_from("<ii", d, 4 + 8 * i) for i in range(15)]
    off, ln = lumps[14]
    mins = struct.unpack_from("<3f", d, off)
    maxs = struct.unpack_from("<3f", d, off + 12)
    nfaces = struct.unpack_from("<i", d, off + 60)[0]
    return len(d), mins, maxs, nfaces, lumps[8][1]


def verify(paths):
    ok = True
    for p in paths:
        size, mins, maxs, nf, lit = bsp_info(p)
        inside = all(mins[i] < 0 < maxs[i] for i in range(3))
        good = inside and mins[2] <= -80 and nf > 0
        ok &= good
        print("%-24s %7d B  mins %s  maxs %s  faces %d  lightdata %d B  %s" % (
            Path(p).name, size, tuple(round(v) for v in mins), tuple(round(v) for v in maxs), nf, lit, "OK" if good else "FAIL"))
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--work", default="/tmp/r3kit")
    ap.add_argument("--only", help="build just this module (e.g. kit_pier_collar)")
    ap.add_argument("--preview", action="store_true", help="also write utw_kit_preview.png into the work dir")
    ap.add_argument("--no-extra", action="store_true", help="plain `light` instead of `light -extra`")
    a = ap.parse_args()
    global WAD_PATH
    work = Path(a.work)
    work.mkdir(parents=True, exist_ok=True)
    WAD_PATH = str(work / "utw_kit.wad")
    build_wad(work, a.preview)
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    done = []
    for name, fn in MODULES.items():
        if a.only and a.only != name:
            continue
        B, L = fn()
        m = work / (name + ".map")
        m.write_text(map_text(name, B, L))
        bsp = work / (name + ".bsp")
        nix = ["nix", "shell", ".#lab-qbsp", "-c"]
        run(nix + ["qbsp", "-bsp2", "-nofill", str(m), str(bsp)], work / (name + ".qbsp.log"))
        run(light_cmd() + ([] if a.no_extra else ["-extra"]) + [str(bsp)], work / (name + ".light.log"))
        dest = OUT_DIR / (name + ".bsp")
        shutil.copyfile(bsp, dest)
        done.append(dest)
        print("built", name, "brushes", len(B))
    if not verify(done):
        raise SystemExit("verification failed")


if __name__ == "__main__":
    main()
