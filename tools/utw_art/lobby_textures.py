#!/usr/bin/env python3
"""Procedural Quake textures for the Workshop hub (tests/maps/workhub.map), as a WAD2 file. Every name is 15 characters or fewer.

    uv run --with pillow --with numpy python tools/utw_art/lobby_textures.py <pak0.pak> <out.wad> [--preview dir]

The palette is read from the game's own pak (gfx/palette.lmp). Colours 224-254 are fullbright in Quake,
so glowing parts (windows, bulbs, lamp lenses, light panels, sign lettering) are drawn into a mask and
only those pixels may take fullbright indices. Colour 255 is never used. Output is a build input: do
not commit it. The map names it in its "wad" key next to the stock-texture wad.
"""
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools/giant"))
from build_giant import miptex, pak_files, read, wad  # noqa: E402

rng = np.random.default_rng(1214)


def noise(h, w, amp):
    return rng.integers(-amp, amp + 1, size=(h, w, 1))


def canvas(w, h, rgb):
    return np.zeros((h, w, 3), dtype=int) + np.array(rgb, dtype=int)


def rect(img, x0, y0, x1, y1, rgb):
    img[y0:y1, x0:x1] = rgb


def tex_deck(w=128, h=128):
    img = canvas(w, h, (66, 60, 56)) + noise(h, w, 4)
    for y in range(0, h, 32):  # diamond plate: short ribs, alternating direction
        for x in range(0, w, 32):
            for k in range(4):
                if ((x + y) // 32) % 2:
                    rect(img, x + 4, y + 4 + k * 7, x + 28, y + 6 + k * 7, (112, 98, 84))
                else:
                    rect(img, x + 4 + k * 7, y + 4, x + 6 + k * 7, y + 28, (112, 98, 84))
    rect(img, 0, 0, w, 2, (26, 24, 24))
    rect(img, 0, 0, 2, h, (26, 24, 24))
    return img, None


def tex_slope(w=128, h=128):
    img = canvas(w, h, (44, 52, 66)) + noise(h, w, 5)
    rect(img, 0, 0, w, 3, (24, 28, 38))
    rect(img, 0, 0, 3, h, (24, 28, 38))
    for x in (12, 116):
        for y in (12, 116):
            rect(img, x - 2, y - 2, x + 2, y + 2, (96, 104, 118))
    for y in range(40, h, 40):  # plate seams
        rect(img, 0, y, w, y + 1, (30, 36, 46))
    return img, None


def tex_hazard(w=128, h=128):
    img = canvas(w, h, (20, 20, 22))
    for y in range(h):
        for x in range(w):
            if ((x + y) // 16) % 2 == 0:
                img[y, x] = (214, 170, 24)
    return img + noise(h, w, 4), None


def tex_candy(w=128, h=128):
    # the palette has no saturated red below the fullbright range, so the red stripes glow like painted enamel under bulbs
    img = canvas(w, h, (236, 232, 224))
    mask = np.zeros((h, w), dtype=bool)
    for y in range(h):
        for x in range(w):
            if ((x + y) // 16) % 2 == 0:
                img[y, x] = (250, 0, 0)
                mask[y, x] = True
    return img, mask


def pipe(base, light, dark):
    def make(w=128, h=128):
        img = canvas(w, h, base) + noise(h, w, 5)
        for x in range(w):  # shading across the pipe's width (axis along v)
            f = (np.sin(x / w * np.pi * 2 - 1.2) + 1) / 2
            img[:, x] = np.clip(np.array(base) * (0.6 + 0.6 * f), 0, 255)
        rect(img, 0, 0, w, 3, dark)
        rect(img, 0, h // 2, w, h // 2 + 2, dark)
        rect(img, 0, 6, w, 8, light)
        rect(img, 0, h // 2 + 6, w, h // 2 + 8, light)
        return img, None
    return make


def tex_rail(w=128, h=128):
    img = canvas(w, h, (112, 118, 128)) + noise(h, w, 5)
    rect(img, 0, 0, w, 14, (156, 162, 172))
    rect(img, 0, 14, w, 18, (70, 76, 86))
    for x in range(0, w, 64):
        rect(img, x, 0, x + 2, h, (60, 64, 74))
    return img, None


def tex_tie(w=128, h=128):
    img = canvas(w, h, (74, 50, 30)) + noise(h, w, 8)
    for x in range(0, w, 32):
        rect(img, x, 0, x + 2, h, (38, 24, 14))
    for y in range(0, h, 4):
        img[y, :, :] = np.clip(img[y, :, :] - 8, 0, 255)
    return img, None


def tex_timber(w=128, h=128):
    img = canvas(w, h, (132, 88, 48)) + noise(h, w, 9)
    for x in range(0, w, 16):
        rect(img, x, 0, x + 2, h, (62, 38, 20))
        img[:, x + 4:x + 8] = np.clip(img[:, x + 4:x + 8] + 10, 0, 255)
    for y in (30, 77, 110):
        rect(img, (y * 7) % w, y, (y * 7) % w + 6, y + 2, (70, 44, 24))
    return img, None


def tex_window(w=64, h=64):
    img = canvas(w, h, (86, 52, 28))
    rect(img, 6, 6, w - 6, h - 6, (240, 190, 100))
    mask = np.zeros((h, w), dtype=bool)
    mask[6:h - 6, 6:w - 6] = True
    # warm gradient, brighter low like a lamp in the room
    for y in range(6, h - 6):
        img[y, 6:w - 6] = (250 - (h - y) // 3, 200 - (h - y) // 2, 110 - (h - y) // 2)
    rect(img, w // 2 - 2, 6, w // 2 + 2, h - 6, (86, 52, 28))
    rect(img, 6, h // 2 - 2, w - 6, h // 2 + 2, (86, 52, 28))
    mask[:, w // 2 - 2:w // 2 + 2] = False
    mask[h // 2 - 2:h // 2 + 2, :] = False
    return img, mask


def tex_bulbs(w=128, h=16):
    img = canvas(w, h, (28, 22, 18))
    mask = np.zeros((h, w), dtype=bool)
    rect(img, 0, 3, w, 5, (16, 14, 12))
    cols = [(255, 40, 30), (255, 214, 96), (255, 255, 235), (255, 150, 40), (130, 190, 255)]
    for i in range(8):
        cx = 8 + i * 16
        c = cols[i % len(cols)]
        rect(img, cx - 5, 5, cx + 5, 14, c)
        rect(img, cx - 2, 3, cx + 2, 5, (60, 60, 60))
        mask[5:14, cx - 5:cx + 5] = True
    return img, mask


def tex_wreath(w=64, h=64):
    img = canvas(w, h, (16, 12, 12))
    yy, xx = np.mgrid[0:h, 0:w]
    r = np.hypot(xx - w / 2 + .5, yy - h / 2 + .5)
    ring = (r > 17) & (r < 29)
    img[ring] = (22, 82, 34) + noise(h, w, 14)[ring]
    for k in range(18):
        a = k / 18 * 6.283
        cx, cy = int(w / 2 + 23 * np.cos(a)), int(h / 2 + 23 * np.sin(a))
        rect(img, cx - 1, cy - 1, cx + 2, cy + 2, (200, 30, 32) if k % 3 == 0 else (46, 120, 54))
    rect(img, 24, 46, 40, 56, (206, 30, 36))  # bow
    rect(img, 29, 44, 35, 58, (150, 16, 24))
    return img, None


def tex_gate(w=128, h=128):
    img = canvas(w, h, (16, 20, 30)) + noise(h, w, 3)
    for y in range(0, h, 32):  # big dark blocks, a hair lighter at the joints
        rect(img, 0, y, w, y + 2, (30, 38, 54))
        off = 0 if (y // 32) % 2 == 0 else 32
        for x in range(off, w, 64):
            rect(img, x, y, x + 2, y + 32, (30, 38, 54))
    for k in range(5):  # a few carved runes, barely lighter than the stone
        x, y = 20 + k * 20, 56
        rect(img, x, y, x + 3, y + 16, (34, 46, 70))
        rect(img, x, y + 6, x + 10, y + 9, (34, 46, 70))
    return img, None


def tex_lamp_amber(w=64, h=64):
    img = canvas(w, h, (28, 22, 18))
    mask = np.zeros((h, w), dtype=bool)
    yy, xx = np.mgrid[0:h, 0:w]
    r = np.hypot(xx - w / 2 + .5, yy - h / 2 + .5)
    img[r < 30] = (80, 54, 30)
    img[r < 25] = (255, 190, 90)
    img[r < 12] = (255, 236, 170)
    mask[r < 25] = True
    return img, mask


def tex_shaft(w=128, h=128):
    img = canvas(w, h, (34, 46, 62)) + noise(h, w, 6)
    for y in range(0, h, 64):
        rect(img, 0, y, w, y + 3, (20, 28, 40))
    for x in range(0, w, 64):
        rect(img, x, 0, x + 3, h, (20, 28, 40))
    for x in (10, 54):
        for y in (10, 54):
            rect(img, x, y, x + 4, y + 4, (84, 106, 130))
    # frost streaks
    for k in range(10):
        x = int(rng.integers(0, w - 4))
        y = int(rng.integers(0, h - 20))
        rect(img, x, y, x + 2, y + 18, (110, 150, 180))
    return img, None


def tex_rock(w=128, h=128):
    img = canvas(w, h, (28, 44, 66)) + noise(h, w, 10)
    for k in range(60):
        x, y = int(rng.integers(0, w - 14)), int(rng.integers(0, h - 8))
        rect(img, x, y, x + int(rng.integers(4, 14)), y + 3, (70, 108, 150))
    return img, None


def tex_panel(w=64, h=64):
    img = canvas(w, h, (210, 230, 255))
    mask = np.ones((h, w), dtype=bool)
    rect(img, 0, 0, w, 3, (120, 160, 210))
    rect(img, 0, 0, 3, h, (120, 160, 210))
    mask[:3, :] = False
    mask[:, :3] = False
    return img, mask


def tex_brass(w=128, h=128):
    img = canvas(w, h, (150, 112, 44)) + noise(h, w, 6)
    rect(img, 0, 0, w, 6, (214, 176, 84))
    rect(img, 0, h - 6, w, h, (80, 56, 20))
    for x in range(0, w, 32):
        rect(img, x, 0, x + 2, h, (100, 72, 28))
    return img, None


def tex_cable(w=64, h=64):
    img = canvas(w, h, (46, 44, 42)) + noise(h, w, 5)
    for y in range(h):
        for x in range(w):
            if ((x * 2 + y) // 6) % 2 == 0:
                img[y, x] = (92, 88, 82)
    return img, None


def tex_sign(text, accent, w=256, h=64):
    img = canvas(w, h, (14, 18, 26))
    mask = np.zeros((h, w), dtype=bool)
    rect(img, 0, 0, w, 4, accent)
    rect(img, 0, h - 4, w, h, accent)
    rect(img, 0, 0, 4, h, accent)
    rect(img, w - 4, 0, w, h, accent)
    for size in range(44, 12, -2):
        font = ImageFont.load_default(size=size)
        box = font.getbbox(text)
        if box[2] - box[0] <= w - 28 and box[3] - box[1] <= h - 20:
            break
    layer = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(layer)
    d.text(((w - (box[2] - box[0])) // 2 - box[0], (h - (box[3] - box[1])) // 2 - box[1]), text, font=font, fill=255)
    m = np.asarray(layer) > 110
    img[m] = (255, 244, 200)
    mask |= m
    return img, mask


def tex_pad(accent, w=64, h=64):
    """A portal pad: dark plate, a bright glowing border exactly at the footprint edge, a dimmer inner frame and chevrons."""
    img = canvas(w, h, (24, 28, 38)) + noise(h, w, 3)
    mask = np.zeros((h, w), dtype=bool)
    rect(img, 0, 0, w, 6, accent)
    rect(img, 0, h - 6, w, h, accent)
    rect(img, 0, 0, 6, h, accent)
    rect(img, w - 6, 0, w, h, accent)
    mask[:6, :] = mask[-6:, :] = mask[:, :6] = mask[:, -6:] = True
    inner = tuple(int(c * 0.55) for c in accent)
    for k in range(12, 15):
        img[k, 12:w - 12] = img[h - 1 - k, 12:w - 12] = inner
        img[12:h - 12, k] = img[12:h - 12, w - 1 - k] = inner
    mask[12:15, 12:w - 12] = mask[h - 15:h - 12, 12:w - 12] = True
    mask[12:h - 12, 12:15] = mask[12:h - 12, w - 15:w - 12] = True
    for i in range(3):  # three chevrons pointing in, to the middle
        y = 26 + i * 6
        for d in range(8):
            img[y + d // 2 - 0, 24 + d] = img[y + d // 2, 40 - d] = inner
            mask[y + d // 2, 24 + d] = mask[y + d // 2, 40 - d] = True
    return img, mask


def voronoi(w, h, n, seed, wrap=True):
    """Cell index per pixel for n random seeds (tiling when wrap)."""
    r = np.random.default_rng(seed)
    pts = r.uniform(0, [w, h], size=(n, 2))
    yy, xx = np.mgrid[0:h, 0:w]
    best = np.full((h, w), 1e9)
    idx = np.zeros((h, w), dtype=int)
    for k, (px, py) in enumerate(pts):
        dx, dy = np.abs(xx - px), np.abs(yy - py)
        if wrap:
            dx, dy = np.minimum(dx, w - dx), np.minimum(dy, h - dy)
        d = dx * dx + dy * dy
        m = d < best
        best[m] = d[m]
        idx[m] = k
    return idx, best


def tex_icecliff(w=128, h=128):
    # faceted glacier wall: bright cyan-blue planes, pale seams, a few frost streaks; bright enough to read under lantern bounce
    idx, _ = voronoi(w, h, 16, 7)
    r = np.random.default_rng(8)
    tone = r.uniform(0.72, 1.15, size=16)
    base = np.array((134, 168, 200), dtype=float)  # the palette has no cyan: stay near-neutral, the cyan comes from the coloured lights
    img = (base[None, None, :] * tone[idx][:, :, None]).astype(int) + noise(h, w, 5)
    edge = (np.roll(idx, 1, 0) != idx) | (np.roll(idx, 1, 1) != idx)
    img[edge] = (176, 222, 250)
    for k in range(10):
        x = int(r.integers(0, w - 4))
        y = int(r.integers(0, h - 24))
        rect(img, x, y, x + 2, y + int(r.integers(10, 24)), (206, 238, 255))
    return img, None


def tex_icefloor(w=128, h=128):
    # the quarry abyss: dark rock and ice under a snow dusting
    idx, _ = voronoi(w, h, 22, 3)
    r = np.random.default_rng(4)
    tone = r.uniform(0.7, 1.2, size=22)
    img = (np.array((30, 40, 56), dtype=float)[None, None, :] * tone[idx][:, :, None]).astype(int) + noise(h, w, 5)
    edge = (np.roll(idx, 1, 0) != idx) | (np.roll(idx, 1, 1) != idx)
    img[edge] = (16, 22, 32)
    snow = r.random((h, w)) > 0.93
    img[snow] = (200, 220, 240)
    return img, None


def tex_iron(w=128, h=128):
    img = canvas(w, h, (48, 50, 58)) + noise(h, w, 4)
    rect(img, 0, 0, w, 10, (84, 88, 98))  # flange top and bottom
    rect(img, 0, h - 10, w, h, (84, 88, 98))
    rect(img, 0, 10, w, 12, (22, 24, 30))
    rect(img, 0, h - 12, w, h - 10, (22, 24, 30))
    for x in range(10, w, 20):  # rivet rows on the flanges
        rect(img, x, 4, x + 4, 8, (150, 150, 140))
        rect(img, x, h - 8, x + 4, h - 4, (150, 150, 140))
    for y in range(30, h - 20, 20):  # weathering streaks
        rect(img, 0, y, w, y + 1, (40, 42, 50))
    rect(img, 0, 0, 3, h, (28, 30, 36))
    return img, None


def tex_banner(w=64, h=128):
    img = canvas(w, h, (150, 18, 30))
    for x in range(w):  # cloth folds
        img[:, x] = np.clip(img[:, x] * (0.82 + 0.22 * np.sin(x / 5.0)), 0, 255)
    img += noise(h, w, 4)
    rect(img, 0, 0, w, 10, (206, 166, 60))  # gold hem and rod
    rect(img, 0, h - 14, w, h - 8, (206, 166, 60))
    for k in range(0, w, 8):
        rect(img, k, h - 8, k + 4, h, (206, 166, 60))
    cx, cy = w // 2, h // 2 - 4
    yy, xx = np.mgrid[0:h, 0:w]
    for ang in np.arange(6) * np.pi / 3:  # the white snowflake emblem
        u = (xx - cx) * np.cos(ang) + (yy - cy) * np.sin(ang)
        v = (xx - cx) * np.sin(ang) - (yy - cy) * np.cos(ang)
        arm = (u > -1) & (u < 26) & (np.abs(v) < 2.0)
        twig = (u > 8) & (u < 20) & (np.abs(np.abs(v) - (u - 6)) < 1.8)
        img[arm | twig] = (250, 250, 244)
    img[(np.hypot(xx - cx, yy - cy) < 4)] = (250, 250, 244)
    return img, None


def tex_garland(w=128, h=64):
    # a pine rope along a rail: dark needles, warm fairy bulbs, a red bow at the middle
    img = canvas(w, h, (14, 40, 24)) + noise(h, w, 8)
    for k in range(60):
        x, y = int(rng.integers(0, w - 6)), int(rng.integers(0, h - 4))
        rect(img, x, y, x + 6, y + 2, (28, 84, 40))
    mask = np.zeros((h, w), dtype=bool)
    for cx in range(8, w, 16):
        cy = 16 + (cx // 16 % 3) * 10
        col = ((255, 220, 120), (255, 120, 60), (255, 250, 220))[cx // 16 % 3]
        rect(img, cx - 2, cy - 2, cx + 3, cy + 3, col)
        mask[cy - 2:cy + 3, cx - 2:cx + 3] = True
    rect(img, w // 2 - 12, 34, w // 2 + 12, 50, (200, 24, 30))  # bow
    rect(img, w // 2 - 3, 32, w // 2 + 3, 54, (140, 12, 20))
    rect(img, w // 2 - 10, 50, w // 2 - 4, 62, (200, 24, 30))
    rect(img, w // 2 + 4, 50, w // 2 + 10, 62, (200, 24, 30))
    return img, mask


def tex_pine(w=128, h=128):
    # tree-drill needles, thick and dark, studded with coloured ornaments
    img = canvas(w, h, (14, 52, 26)) + noise(h, w, 8)
    for y in range(0, h, 8):  # drooping needle rows
        for x in range(0, w, 8):
            xx = x + (4 if (y // 8) % 2 else 0)
            rect(img, xx, y, xx + 6, y + 3, (32, 100, 46))
            rect(img, xx + 1, y + 3, xx + 5, y + 5, (8, 30, 14))
    cols = [(220, 30, 30), (240, 200, 60), (80, 140, 255), (240, 240, 235), (230, 90, 200)]
    mask = np.zeros((h, w), dtype=bool)
    k = 0
    for gy in range(14, h, 32):
        for gx in range(10, w, 28):
            ox = gx + (14 if (gy // 32) % 2 else 0)
            c = cols[k % len(cols)]
            k += 1
            yy, xx = np.mgrid[0:h, 0:w]
            m = np.hypot(xx - ox % w, yy - gy) < 5
            img[m] = c
            mask |= m & (k % 2 == 0)  # every second bulb is lit
    return img, mask


def tex_star(w=64, h=64):
    img = canvas(w, h, (255, 214, 96))
    yy, xx = np.mgrid[0:h, 0:w]
    r = np.hypot(xx - w / 2, yy - h / 2)
    img[...] = np.stack([255 - r * 1.2, 230 - r * 2.2, 130 - r * 2.4], axis=-1).clip(60, 255).astype(int)
    return img, np.ones((h, w), dtype=bool)


def tex_sleigh(w=128, h=128):
    img = canvas(w, h, (146, 26, 28)) + noise(h, w, 6)
    for y in range(0, h, 64):  # plate seams with a brass strap and rivets
        rect(img, 0, y, w, y + 3, (60, 12, 14))
        rect(img, 0, y + 10, w, y + 16, (190, 140, 56))
        for x in range(6, w, 16):
            rect(img, x, y + 12, x + 3, y + 15, (240, 210, 130))
    for x in range(0, w, 64):
        rect(img, x, 0, x + 3, h, (60, 12, 14))
    rect(img, 0, 24, w, 26, (210, 70, 60))  # chipped highlight
    return img, None


def tex_agartha(w=128, h=128):
    # cyclopean basalt: huge dark blocks, hairline joints, faint carved bands
    img = canvas(w, h, (26, 28, 40)) + noise(h, w, 4)
    for y in range(0, h, 64):
        rect(img, 0, y, w, y + 2, (10, 10, 18))
        off = 0 if (y // 64) % 2 == 0 else 48
        rect(img, off, y, off + 2, y + 64, (10, 10, 18))
        rect(img, y // 2 % w, y + 8, y // 2 % w + 40, y + 10, (44, 48, 70))
    for k in range(40):
        x, y = int(rng.integers(0, w - 10)), int(rng.integers(0, h - 4))
        rect(img, x, y, x + int(rng.integers(3, 10)), y + 2, (38, 40, 56))
    rect(img, 0, 30, w, 32, (52, 46, 84))  # a carved band
    rect(img, 0, 94, w, 96, (52, 46, 84))
    return img, None


def tex_aglow(w=64, h=64):
    # the sigil of the chasm gate: glowing violet rings, a cyan eye and radial runes on dark stone
    img = canvas(w, h, (14, 12, 28))
    mask = np.zeros((h, w), dtype=bool)
    yy, xx = np.mgrid[0:h, 0:w]
    r = np.hypot(xx - w / 2 + .5, yy - h / 2 + .5)
    th = np.arctan2(yy - h / 2 + .5, xx - w / 2 + .5)
    for lo, hi, c in ((26, 29, (150, 110, 255)), (19, 21, (110, 190, 255)), (11, 13, (150, 110, 255))):
        m = (r > lo) & (r < hi)
        img[m] = c
        mask |= m
    runes = (r > 13) & (r < 26) & (np.abs(np.sin(th * 8)) < 0.14)
    img[runes] = (180, 140, 255)
    mask |= runes
    eye = r < 7
    img[eye] = (130, 235, 255)
    mask |= eye
    img[r < 3] = (255, 255, 255)
    return img, mask


def tex_sign(text, accent, w=256, h=64):
    img = canvas(w, h, (10, 12, 18))
    mask = np.zeros((h, w), dtype=bool)
    rect(img, 0, 0, w, 5, accent)
    rect(img, 0, h - 5, w, h, accent)
    rect(img, 0, 0, 5, h, accent)
    rect(img, w - 5, 0, w, h, accent)
    mask[:5, :] = mask[-5:, :] = mask[:, :5] = mask[:, -5:] = True
    for size in range(52, 12, -2):
        font = ImageFont.load_default(size=size)
        box = font.getbbox(text)
        if box[2] - box[0] <= w - 24 and box[3] - box[1] <= h - 20:
            break
    layer = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(layer)
    d.text(((w - (box[2] - box[0])) // 2 - box[0], (h - (box[3] - box[1])) // 2 - box[1]), text, font=font, fill=255, stroke_width=1, stroke_fill=255)
    m = np.asarray(layer) > 110
    img[m] = (255, 244, 200)
    mask |= m
    return img, mask


def tex_pad(accent, w=64, h=64):
    """A portal pad: dark plate, a bright glowing border exactly at the footprint edge, a dimmer inner frame and chevrons."""
    img = canvas(w, h, (24, 28, 38)) + noise(h, w, 3)
    mask = np.zeros((h, w), dtype=bool)
    rect(img, 0, 0, w, 6, accent)
    rect(img, 0, h - 6, w, h, accent)
    rect(img, 0, 0, 6, h, accent)
    rect(img, w - 6, 0, w, h, accent)
    mask[:6, :] = mask[-6:, :] = mask[:, :6] = mask[:, -6:] = True
    inner = tuple(int(c * 0.55) for c in accent)
    for k in range(12, 15):
        img[k, 12:w - 12] = img[h - 1 - k, 12:w - 12] = inner
        img[12:h - 12, k] = img[12:h - 12, w - 1 - k] = inner
    mask[12:15, 12:w - 12] = mask[h - 15:h - 12, 12:w - 12] = True
    mask[12:h - 12, 12:15] = mask[12:h - 12, w - 15:w - 12] = True
    for i in range(3):  # three chevrons pointing in, to the middle
        y = 26 + i * 6
        for d in range(8):
            img[y + d // 2 - 0, 24 + d] = img[y + d // 2, 40 - d] = inner
            mask[y + d // 2, 24 + d] = mask[y + d // 2, 40 - d] = True
    return img, mask


SIGNS = [
    ("s_easy", "EASY DRILL", (70, 210, 110)),
    ("s_med", "MEDIUM DRILL", (240, 180, 50)),
    ("s_hard", "HARD DRILL", (230, 50, 40)),
    ("s_titan", "GLACIER TITAN", (150, 110, 255)),
    ("s_lift", "PIT ELEVATOR", (255, 190, 90)),
]

TEXTURES = {
    "u_icecliff": tex_icecliff, "u_icefloor": tex_icefloor, "u_timber": tex_timber, "u_iron": tex_iron, "u_deck": tex_deck,
    "u_hazard": tex_hazard, "u_candy": tex_candy, "u_window": tex_window, "u_banner": tex_banner, "u_garland": tex_garland,
    "u_wreath": tex_wreath, "u_pine": tex_pine, "u_star": tex_star, "u_sleigh": tex_sleigh,
    "u_pipe_r": pipe((170, 14, 14), (230, 70, 60), (60, 4, 4)),
    "u_pipe_g": pipe((10, 130, 30), (90, 210, 110), (4, 50, 12)),
    "u_agartha": tex_agartha, "u_aglow": tex_aglow, "u_lamp": tex_lamp_amber,
    "u_rail": tex_rail, "u_brass": tex_brass, "u_bulbs": tex_bulbs, "u_tie": tex_tie, "u_cable": tex_cable,
}
for _n, _c in (("easy", (130, 205, 255)), ("med", (255, 200, 80)), ("hard", (255, 20, 10)), ("titan", (170, 130, 255))):
    TEXTURES["u_pad_" + _n] = (lambda c=_c: tex_pad(c))
for _n, _t, _c in SIGNS:
    TEXTURES["u_" + _n] = (lambda t=_t, c=_c: tex_sign(t, c))
# WAD2 miptex names are 15 characters at most; qbsp would truncate or mangle longer ones
for _name in TEXTURES:
    assert len(_name) <= 15, _name


def quantize(img, mask, pal):
    h, w, _ = img.shape
    img = np.clip(img, 0, 255)
    out = bytearray(w * h)
    cache = {}
    for y in range(h):
        for x in range(w):
            fb = bool(mask is not None and mask[y, x])
            key = (tuple(img[y, x]), fb)
            if key not in cache:
                lo, hi = (224, 255) if fb else (0, 224)
                cache[key] = min(range(lo, hi), key=lambda i: sum((int(a) - pal[i * 3 + k]) ** 2 for k, a in enumerate(key[0])))
            out[y * w + x] = cache[key]
    return w, h, bytes(out)


def build(pak, out, preview=None):
    pal = read(pak_files(pak), "gfx/palette.lmp")
    lumps = []
    for name, fn in TEXTURES.items():
        img, mask = fn()
        w, h, pix = quantize(img, mask, pal)
        lumps.append((name, miptex(name, w, h, pix)))
        if preview:
            Path(preview).mkdir(parents=True, exist_ok=True)
            rgb = np.array([[list(pal[p * 3:p * 3 + 3]) for p in pix[y * w:(y + 1) * w]] for y in range(h)], dtype=np.uint8)
            Image.fromarray(rgb).resize((w * 3, h * 3), Image.Resampling.NEAREST).save(Path(preview) / (name + ".png"))
    Path(out).write_bytes(wad(lumps))
    print("%d textures -> %s" % (len(lumps), out))


if __name__ == "__main__":
    args = sys.argv[1:]
    prev = None
    if "--preview" in args:
        i = args.index("--preview")
        prev = args[i + 1]
        del args[i:i + 2]
    build(args[0], args[1], prev)
