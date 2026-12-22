#!/usr/bin/env python3
"""Procedural Quake textures for the Workshop hub (tests/maps/workhub.map), as a WAD2 file. Every name is 15 characters or fewer.

    uv run --with pillow --with numpy python tools/utw_art/lobby_textures.py <pak0.pak> <out.wad> [--preview dir]

The palette is read from the game's own pak (gfx/palette.lmp). Colours 224-254 are fullbright in Quake,
so glowing parts (windows, bulbs, lamp lenses, fire, light panels, sign lettering, crystal veins) are drawn
into a mask and only those pixels may take fullbright indices. Colour 255 is never used. Output is a build
input: do not commit it. The map names it in its "wad" key next to the stock-texture wad.
"""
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


def tex_deck(w=128, h=128):
    img = canvas(w, h, (56, 52, 50)) + noise(h, w, 4)
    for y in range(0, h, 32):  # diamond plate: short ribs, alternating direction
        for x in range(0, w, 32):
            for k in range(4):
                if ((x + y) // 32) % 2:
                    rect(img, x + 4, y + 4 + k * 7, x + 28, y + 6 + k * 7, (98, 88, 76))
                else:
                    rect(img, x + 4 + k * 7, y + 4, x + 6 + k * 7, y + 28, (98, 88, 76))
    rect(img, 0, 0, w, 2, (22, 20, 22))
    rect(img, 0, 0, 2, h, (22, 20, 22))
    return img, None


def tex_hazard(w=128, h=128):
    img = canvas(w, h, (20, 20, 22))
    for y in range(h):
        for x in range(w):
            if ((x + y) // 16) % 2 == 0:
                img[y, x] = (214, 170, 24)
    return img + noise(h, w, 4), None


def tex_caution(w=64, h=64):
    img = canvas(w, h, (24, 24, 26))
    for y in range(h):
        for x in range(w):
            if ((x + y) // 10) % 2 == 0:
                img[y, x] = (182, 146, 30)
    img += noise(h, w, 9)
    for k in range(18):  # grime streaks
        x, y = int(rng.integers(0, w - 4)), int(rng.integers(0, h - 10))
        rect(img, x, y, x + 3, y + 8, (30, 28, 24))
    return img, None


def tex_candy(w=128, h=128):
    # palette has no saturated red below fullbright range, so red stripes glow like painted enamel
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
    img = canvas(w, h, (108, 114, 126)) + noise(h, w, 5)
    rect(img, 0, 0, w, 14, (156, 162, 174))
    rect(img, 0, 14, w, 18, (64, 70, 82))
    for x in range(0, w, 64):
        rect(img, x, 0, x + 2, h, (56, 60, 72))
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


def tex_logwall(w=128, h=128):
    """Horizontal stacked spruce cabin logs with rounded shading and pale chinking seams."""
    img = canvas(w, h, (112, 68, 36))
    r = np.random.default_rng(31)
    log_h = 21
    for i in range(6):
        y0 = i * log_h
        y1 = min(h, (i + 1) * log_h)
        tint = r.uniform(0.86, 1.12)
        for y in range(y0, y1):
            t = (y - y0) / max(1, (y1 - y0 - 1))
            shade = (0.48 + 0.62 * np.sin(t * np.pi)) * tint
            grain = r.integers(-6, 7, size=(w, 1))
            row = np.array((124, 76, 40))[None, :] * shade + grain
            img[y, :, :] = row
        # chinking mortar at bottom seam of each log
        if y1 < h:
            rect(img, 0, max(0, y1 - 2), w, y1, (158, 138, 110))
            rect(img, 0, max(0, y1 - 3), w, max(0, y1 - 2), (48, 28, 14))
        # subtle vertical butt joint / knot
        jx = int(r.integers(12, w - 12))
        rect(img, jx, y0 + 2, jx + 2, y1 - 2, (46, 26, 14))
    return img + noise(h, w, 4), None


def tex_plank(w=128, h=128):
    """Warm dark-timber cabin floor planks with rich grain and peg nails."""
    img = canvas(w, h, (98, 60, 32))
    r = np.random.default_rng(42)
    ph = 16
    for row in range(h // ph):
        y0, y1 = row * ph, (row + 1) * ph
        tint = r.uniform(0.82, 1.16)
        base = np.array((106, 66, 36)) * tint
        img[y0:y1, :] = base + noise(ph, w, 5)
        for dy in (3, 7, 11):
            img[y0 + dy, :] = np.clip(img[y0 + dy, :] - 7, 0, 255)
        rect(img, 0, y0, w, y0 + 1, (38, 22, 12))
        rect(img, 0, y0 + 1, w, y0 + 2, (132, 86, 48))
        sx = (row * 47 + 20) % w
        rect(img, sx, y0, sx + 2, y1, (38, 22, 12))
        for dx in (sx - 5, sx + 6):
            rect(img, dx % w, y0 + 4, (dx % w) + 2, y0 + 6, (44, 30, 20))
            rect(img, dx % w, y0 + 11, (dx % w) + 2, y0 + 13, (44, 30, 20))
    return img, None


def tex_shingle(w=128, h=128):
    """Snow-dusted dark cedar cabin roof shingles."""
    img = canvas(w, h, (62, 42, 30)) + noise(h, w, 6)
    r = np.random.default_rng(55)
    for row in range(8):
        y0, y1 = row * 16, (row + 1) * 16
        off = (row % 2) * 8
        for x in range(0, w, 16):
            xx = (x + off) % w
            tint = r.uniform(0.82, 1.18)
            c = np.clip(np.array((68, 46, 32)) * tint, 0, 255)
            rect(img, xx, y0 + 1, min(w, xx + 15), y1 - 1, c)
            rect(img, xx, y1 - 2, min(w, xx + 15), y1, (26, 18, 12))
            if r.random() > 0.62:
                rect(img, xx + 1, y0 + 1, min(w, xx + 14), y0 + 5, (192, 206, 222))
    return img, None


def tex_snow(w=128, h=128):
    """Drifted cool blue-white Arctic snowpack."""
    idx, _ = voronoi(w, h, 18, 91)
    r = np.random.default_rng(92)
    tone = r.uniform(0.88, 1.05, size=18)
    base = np.array((198, 212, 228), dtype=float)
    img = (base[None, None, :] * tone[idx][:, :, None]).astype(int) + noise(h, w, 5)
    return img, None


def tex_brick(w=128, h=128):
    """Warm soot-stained fireplace stone & brick masonry."""
    img = canvas(w, h, (62, 54, 48))
    r = np.random.default_rng(66)
    for row in range(8):
        y0, y1 = row * 16, (row + 1) * 16
        off = (row % 2) * 16
        for x in range(-16, w + 16, 32):
            bx0, bx1 = max(0, x + off + 1), min(w, x + off + 31)
            if bx1 <= bx0:
                continue
            tone = r.uniform(0.75, 1.2)
            col = np.array((124, 68, 46)) * tone + np.array((r.integers(-10, 12), r.integers(-8, 10), r.integers(-8, 10)))
            rect(img, bx0, y0 + 1, bx1, y1 - 1, np.clip(col, 0, 255))
    return img + noise(h, w, 6), None


def tex_fire(w=64, h=64):
    """Roaring hearth fire: glowing ember bed with dancing orange/gold/white flame tongues."""
    img = canvas(w, h, (38, 14, 6))
    mask = np.zeros((h, w), dtype=bool)
    yy, xx = np.mgrid[0:h, 0:w]
    yn = 1.0 - yy / (h - 1.0)  # 0 at bottom, 1 at top
    xn = (xx - w / 2.0) / (w / 2.0)
    wave = 0.22 * np.sin(xx * 0.28) + 0.14 * np.cos(xx * 0.55 + 1.1) + 0.10 * np.sin(yy * 0.18 + xx * 0.12)
    flame = (1.0 - np.abs(xn) * 1.15) * 1.1 - yn * 0.85 + wave
    m_red = flame > 0.18
    m_org = flame > 0.40
    m_yel = flame > 0.62
    m_wht = flame > 0.86
    img[m_red] = (210, 42, 12)
    img[m_org] = (255, 132, 24)
    img[m_yel] = (255, 214, 80)
    img[m_wht] = (255, 248, 200)
    mask |= m_red
    # bright coal embers along bottom edge
    embers = (yy >= h - 10) & (((xx * 7 + yy * 13) % 11) < 5)
    img[embers] = (255, 150, 30)
    mask |= embers
    return img, mask


def tex_rug(w=128, h=128):
    """Cozy woven festive hearth rug (warm burgundy/brown, forest border, gold diamond weave)."""
    img = canvas(w, h, (116, 44, 34)) + noise(h, w, 6)
    rect(img, 0, 0, w, 12, (28, 62, 34))
    rect(img, 0, h - 12, w, h, (28, 62, 34))
    rect(img, 0, 0, 12, h, (28, 62, 34))
    rect(img, w - 12, 0, w, h, (28, 62, 34))
    rect(img, 14, 14, w - 14, 18, (192, 150, 62))
    rect(img, 14, h - 18, w - 14, h - 14, (192, 150, 62))
    rect(img, 14, 14, 18, h - 14, (192, 150, 62))
    rect(img, w - 18, 14, w - 14, h - 14, (192, 150, 62))
    yy, xx = np.mgrid[0:h, 0:w]
    d = np.abs(xx - w / 2) + np.abs(yy - h / 2)
    img[(d > 28) & (d < 34)] = (192, 150, 62)
    img[(d > 14) & (d < 20)] = (36, 76, 42)
    img[d < 8] = (206, 168, 76)
    for y in range(2, h, 4):
        img[y, :, :] = np.clip(img[y, :, :] - 6, 0, 255)
    return img, None


def tex_window(w=64, h=64):
    img = canvas(w, h, (86, 52, 28))
    rect(img, 6, 6, w - 6, h - 6, (240, 190, 100))
    mask = np.zeros((h, w), dtype=bool)
    mask[6:h - 6, 6:w - 6] = True
    for y in range(6, h - 6):
        img[y, 6:w - 6] = (250 - (h - y) // 3, 200 - (h - y) // 2, 110 - (h - y) // 2)
    rect(img, w // 2 - 2, 6, w // 2 + 2, h - 6, (86, 52, 28))
    rect(img, 6, h // 2 - 2, w - 6, h // 2 + 2, (86, 52, 28))
    mask[:, w // 2 - 2:w // 2 + 2] = False
    mask[h // 2 - 2:h // 2 + 2, :] = False
    return img, mask


def tex_frostwin(w=64, h=64):
    """Cozy frosted cabin window looking out into snowy twilight Arctic night."""
    img = canvas(w, h, (78, 46, 24))
    mask = np.zeros((h, w), dtype=bool)
    for y in range(6, h - 6):
        t = (y - 6) / (h - 12)
        c = (int(24 + 28 * t), int(38 + 46 * t), int(76 + 68 * t))
        img[y, 6:w - 6] = c
    # faint starry night specks + subtle frost along pane edges
    r = np.random.default_rng(77)
    for _ in range(12):
        sx, sy = int(r.integers(10, w - 10)), int(r.integers(10, h // 2))
        img[sy, sx] = (210, 224, 245)
        mask[sy, sx] = True
    # snow drift on window sill and corner frost
    rect(img, 6, h - 14, w - 6, h - 6, (186, 204, 224))
    yy, xx = np.mgrid[0:h, 0:w]
    for cy, cx in ((6, 6), (6, w - 6), (h - 6, 6), (h - 6, w - 6)):
        d = np.hypot(xx - cx, yy - cy)
        fr = (d < 12) & (xx >= 6) & (xx < w - 6) & (yy >= 6) & (yy < h - 6)
        img[fr] = (182, 202, 226)
    # timber muntins
    rect(img, w // 2 - 2, 6, w // 2 + 2, h - 6, (78, 46, 24))
    rect(img, 6, h // 2 - 2, w - 6, h // 2 + 2, (78, 46, 24))
    mask[:, w // 2 - 2:w // 2 + 2] = False
    mask[h // 2 - 2:h // 2 + 2, :] = False
    return img, mask


def make_gift(paper, ribbon, bow):
    def fn(w=64, h=64):
        img = canvas(w, h, paper) + noise(h, w, 5)
        # subtle festive polka/stripe
        for y in range(4, h, 16):
            for x in range(4, w, 16):
                rect(img, x, y, x + 3, y + 3, np.clip(np.array(paper) + 28, 0, 255))
        rect(img, w // 2 - 5, 0, w // 2 + 5, h, ribbon)
        rect(img, 0, h // 2 - 5, w, h // 2 + 5, ribbon)
        rect(img, w // 2 - 2, 0, w // 2 + 2, h, bow)
        rect(img, 0, h // 2 - 2, w, h // 2 + 2, bow)
        # crisp border seam
        rect(img, 0, 0, w, 2, np.clip(np.array(paper) // 2, 0, 255))
        rect(img, 0, h - 2, w, h, np.clip(np.array(paper) // 2, 0, 255))
        rect(img, 0, 0, 2, h, np.clip(np.array(paper) // 2, 0, 255))
        rect(img, w - 2, 0, w, h, np.clip(np.array(paper) // 2, 0, 255))
        return img, None
    return fn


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
    rect(img, 24, 46, 40, 56, (206, 30, 36))
    rect(img, 29, 44, 35, 58, (150, 16, 24))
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


def tex_flood(w=64, h=64):
    """High-intensity warm-white industrial floodlight lens for Santa Mech gantry banks."""
    img = canvas(w, h, (36, 38, 44))
    mask = np.zeros((h, w), dtype=bool)
    rect(img, 5, 5, w - 5, h - 5, (255, 238, 196))
    rect(img, 12, 12, w - 12, h - 12, (255, 250, 232))
    mask[5:h - 5, 5:w - 5] = True
    rect(img, w // 2 - 1, 5, w // 2 + 1, h - 5, (80, 76, 70))
    mask[:, w // 2 - 1:w // 2 + 1] = False
    return img, mask


def tex_redlamp(w=64, h=64):
    """Warning crimson beacon lens (Hard Drill bay & gantry tower tips)."""
    img = canvas(w, h, (32, 16, 16))
    mask = np.zeros((h, w), dtype=bool)
    yy, xx = np.mgrid[0:h, 0:w]
    r = np.hypot(xx - w / 2 + .5, yy - h / 2 + .5)
    img[r < 28] = (120, 24, 18)
    img[r < 22] = (255, 36, 18)
    img[r < 11] = (255, 120, 48)
    mask[r < 22] = True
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


def tex_icecliff(w=128, h=128):
    # faceted glacier wall: cool pale blue planes so colored lights & moonlight sculpt them dramatically
    idx, _ = voronoi(w, h, 16, 7)
    r = np.random.default_rng(8)
    tone = r.uniform(0.68, 1.15, size=16)
    base = np.array((124, 160, 198), dtype=float)
    img = (base[None, None, :] * tone[idx][:, :, None]).astype(int) + noise(h, w, 5)
    edge = (np.roll(idx, 1, 0) != idx) | (np.roll(idx, 1, 1) != idx)
    img[edge] = (176, 222, 250)
    for k in range(10):
        x = int(r.integers(0, w - 4))
        y = int(r.integers(0, h - 24))
        rect(img, x, y, x + 2, y + int(r.integers(10, 24)), (204, 236, 255))
    return img, None


def tex_icefloor(w=128, h=128):
    # quarry abyss: dark rock and ice under a faint snow dusting
    idx, _ = voronoi(w, h, 22, 3)
    r = np.random.default_rng(4)
    tone = r.uniform(0.65, 1.15, size=22)
    img = (np.array((24, 34, 50), dtype=float)[None, None, :] * tone[idx][:, :, None]).astype(int) + noise(h, w, 5)
    edge = (np.roll(idx, 1, 0) != idx) | (np.roll(idx, 1, 1) != idx)
    img[edge] = (12, 18, 28)
    snow = r.random((h, w)) > 0.94
    img[snow] = (182, 206, 228)
    return img, None


def tex_basalt(w=128, h=128):
    """Raw jagged dark basalt excavation rock (contrasts sharply against gleaming blue-ice quarry)."""
    idx, _ = voronoi(w, h, 20, 17)
    r = np.random.default_rng(18)
    tone = r.uniform(0.62, 1.18, size=20)
    img = (np.array((32, 32, 42), dtype=float)[None, None, :] * tone[idx][:, :, None]).astype(int) + noise(h, w, 6)
    edge = (np.roll(idx, 1, 0) != idx) | (np.roll(idx, 1, 1) != idx)
    img[edge] = (14, 14, 20)
    for k in range(18):
        x, y = int(r.integers(0, w - 12)), int(r.integers(0, h - 6))
        rect(img, x, y, x + int(r.integers(4, 12)), y + 2, (58, 62, 78))
    return img, None


def tex_iron(w=128, h=128):
    img = canvas(w, h, (46, 48, 56)) + noise(h, w, 4)
    rect(img, 0, 0, w, 10, (82, 86, 98))
    rect(img, 0, h - 10, w, h, (82, 86, 98))
    rect(img, 0, 10, w, 12, (20, 22, 28))
    rect(img, 0, h - 12, w, h - 10, (20, 22, 28))
    for x in range(10, w, 20):
        rect(img, x, 4, x + 4, 8, (148, 148, 138))
        rect(img, x, h - 8, x + 4, h - 4, (148, 148, 138))
    for y in range(30, h - 20, 20):
        rect(img, 0, y, w, y + 1, (38, 40, 48))
    rect(img, 0, 0, 3, h, (26, 28, 34))
    return img, None


def tex_banner(w=64, h=128):
    img = canvas(w, h, (150, 18, 30))
    for x in range(w):
        img[:, x] = np.clip(img[:, x] * (0.82 + 0.22 * np.sin(x / 5.0)), 0, 255)
    img += noise(h, w, 4)
    rect(img, 0, 0, w, 10, (206, 166, 60))
    rect(img, 0, h - 14, w, h - 8, (206, 166, 60))
    for k in range(0, w, 8):
        rect(img, k, h - 8, k + 4, h, (206, 166, 60))
    cx, cy = w // 2, h // 2 - 4
    yy, xx = np.mgrid[0:h, 0:w]
    for ang in np.arange(6) * np.pi / 3:
        u = (xx - cx) * np.cos(ang) + (yy - cy) * np.sin(ang)
        v = (xx - cx) * np.sin(ang) - (yy - cy) * np.cos(ang)
        arm = (u > -1) & (u < 26) & (np.abs(v) < 2.0)
        twig = (u > 8) & (u < 20) & (np.abs(np.abs(v) - (u - 6)) < 1.8)
        img[arm | twig] = (250, 250, 244)
    img[(np.hypot(xx - cx, yy - cy) < 4)] = (250, 250, 244)
    return img, None


def tex_garland(w=128, h=64):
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
    rect(img, w // 2 - 12, 34, w // 2 + 12, 50, (200, 24, 30))
    rect(img, w // 2 - 3, 32, w // 2 + 3, 54, (140, 12, 20))
    rect(img, w // 2 - 10, 50, w // 2 - 4, 62, (200, 24, 30))
    rect(img, w // 2 + 4, 50, w // 2 + 10, 62, (200, 24, 30))
    return img, mask


def tex_pine(w=128, h=128):
    img = canvas(w, h, (14, 52, 26)) + noise(h, w, 8)
    for y in range(0, h, 8):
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
            mask |= m & (k % 2 == 0)
    return img, mask


def tex_star(w=64, h=64):
    img = canvas(w, h, (255, 214, 96))
    yy, xx = np.mgrid[0:h, 0:w]
    r = np.hypot(xx - w / 2, yy - h / 2)
    img[...] = np.stack([255 - r * 1.2, 230 - r * 2.2, 130 - r * 2.4], axis=-1).clip(60, 255).astype(int)
    return img, np.ones((h, w), dtype=bool)


def tex_sleigh(w=128, h=128):
    img = canvas(w, h, (146, 26, 28)) + noise(h, w, 6)
    for y in range(0, h, 64):
        rect(img, 0, y, w, y + 3, (60, 12, 14))
        rect(img, 0, y + 10, w, y + 16, (190, 140, 56))
        for x in range(6, w, 16):
            rect(img, x, y + 12, x + 3, y + 15, (240, 210, 130))
    for x in range(0, w, 64):
        rect(img, x, 0, x + 3, h, (60, 12, 14))
    rect(img, 0, 24, w, 26, (210, 70, 60))
    return img, None


def tex_mil_armor(w=128, h=128):
    """Military olive/gunmetal bolted steel armor with chipped paint and weld seams (Medium Drill)."""
    img = canvas(w, h, (66, 74, 54)) + noise(h, w, 6)
    r = np.random.default_rng(101)
    for y in range(0, h, 64):
        rect(img, 0, y, w, y + 3, (28, 30, 26))
        rect(img, 0, y + 3, w, y + 6, (94, 102, 82))
        for x in range(8, w, 16):
            rect(img, x, y + 9, x + 4, y + 13, (124, 128, 120))
            rect(img, x + 1, y + 10, x + 3, y + 12, (46, 48, 46))
    for x in range(0, w, 64):
        rect(img, x, 0, x + 3, h, (28, 30, 26))
    # gunmetal paint chips & diagonal battle scrapes
    for _ in range(28):
        sx, sy = int(r.integers(0, w - 18)), int(r.integers(0, h - 8))
        rect(img, sx, sy, sx + int(r.integers(6, 18)), sy + int(r.integers(2, 4)), (104, 108, 112))
    # muted caution band
    rect(img, 0, h // 2 - 4, w, h // 2 + 4, (164, 134, 42))
    for x in range(0, w, 16):
        rect(img, x, h // 2 - 4, x + 6, h // 2 + 4, (32, 34, 30))
    return img, None


def tex_ammo(w=64, h=64):
    """Olive drab military wooden ammo crate with metal corners."""
    img = canvas(w, h, (72, 80, 52)) + noise(h, w, 5)
    rect(img, 0, 0, w, 6, (44, 48, 40))
    rect(img, 0, h - 6, w, h, (44, 48, 40))
    rect(img, 0, 0, 6, h, (44, 48, 40))
    rect(img, w - 6, 0, w, h, (44, 48, 40))
    rect(img, 0, 20, w, 22, (36, 40, 32))
    rect(img, 0, 42, w, 44, (36, 40, 32))
    # stencil bars
    rect(img, 14, 27, 36, 31, (196, 178, 96))
    rect(img, 14, 34, 28, 37, (196, 178, 96))
    rect(img, 42, 27, 50, 37, (196, 178, 96))
    return img, None


def tex_drum(w=64, h=64):
    """Ribbed industrial red/grey fuel barrel."""
    img = canvas(w, h, (118, 46, 38)) + noise(h, w, 5)
    for x in range(w):
        f = 0.65 + 0.50 * (np.sin(x / w * np.pi * 2 - 1.0) + 1) / 2
        img[:, x] = np.clip(img[:, x] * f, 0, 255)
    rect(img, 0, 18, w, 24, (74, 78, 84))
    rect(img, 0, 40, w, 46, (74, 78, 84))
    rect(img, 0, 0, w, 3, (40, 40, 44))
    rect(img, 0, h - 3, w, h, (40, 40, 44))
    return img, None


def tex_scorched(w=128, h=128):
    """Heavily charred, battered, riveted dark-iron siege armor (Hard Drill)."""
    img = canvas(w, h, (38, 34, 36)) + noise(h, w, 7)
    r = np.random.default_rng(133)
    for y in range(0, h, 42):
        rect(img, 0, y, w, y + 3, (14, 12, 14))
        for x in range(6, w, 14):
            rect(img, x, y + 6, x + 4, y + 10, (92, 84, 80))
    for x in range(0, w, 64):
        rect(img, x, 0, x + 4, h, (14, 12, 14))
    # soot scorches & rust scars
    yy, xx = np.mgrid[0:h, 0:w]
    for _ in range(7):
        cx, cy, rad = int(r.integers(0, w)), int(r.integers(0, h)), int(r.integers(14, 32))
        m = np.hypot(xx - cx, yy - cy) < rad
        img[m] = np.clip(img[m] * 0.55 + np.array((8, 4, 2)), 0, 255)
    for _ in range(22):
        sx, sy = int(r.integers(0, w - 16)), int(r.integers(0, h - 6))
        rect(img, sx, sy, sx + int(r.integers(6, 16)), sy + 2, (118, 60, 34))
    rect(img, 0, 20, w, 24, (140, 32, 24))
    return img, None


def tex_agartha(w=128, h=128):
    # cyclopean basalt: huge dark blocks, hairline joints, faint dormant carved bands
    img = canvas(w, h, (24, 26, 36)) + noise(h, w, 4)
    for y in range(0, h, 64):
        rect(img, 0, y, w, y + 2, (8, 8, 14))
        off = 0 if (y // 64) % 2 == 0 else 48
        rect(img, off, y, off + 2, y + 64, (8, 8, 14))
        rect(img, y // 2 % w, y + 8, y // 2 % w + 40, y + 10, (40, 44, 62))
    for k in range(40):
        x, y = int(rng.integers(0, w - 10)), int(rng.integers(0, h - 4))
        rect(img, x, y, x + int(rng.integers(3, 10)), y + 2, (36, 38, 52))
    rect(img, 0, 30, w, 32, (46, 42, 70))
    rect(img, 0, 94, w, 96, (46, 42, 70))
    return img, None


def tex_rune(w=64, h=64):
    """Ancient dormant carved Agartha rune stone (subtle etched grey-violet glyphs, unlit)."""
    img = canvas(w, h, (22, 24, 34)) + noise(h, w, 4)
    rect(img, 0, 0, w, 3, (10, 10, 16))
    rect(img, 0, h - 3, w, h, (10, 10, 16))
    rect(img, 0, 0, 3, h, (10, 10, 16))
    rect(img, w - 3, 0, w, h, (10, 10, 16))
    # geometric carved glyph lines (non-fullbright so dormant gate stays dark!)
    g = (62, 58, 96)
    rect(img, 30, 8, 34, 56, g)
    rect(img, 14, 18, 50, 22, g)
    rect(img, 18, 38, 46, 42, g)
    rect(img, 14, 18, 18, 42, g)
    rect(img, 46, 18, 50, 42, g)
    return img, None


def tex_arune_on(w=64, h=64):
    """Awakened glowing violet/cyan carved rune band (only inside titan_gate_glow func_wall)."""
    img = canvas(w, h, (18, 14, 34))
    mask = np.zeros((h, w), dtype=bool)
    g = (176, 128, 255)
    c = (120, 226, 255)
    rect(img, 29, 6, 35, 58, g)
    rect(img, 12, 16, 52, 22, g)
    rect(img, 16, 38, 48, 44, g)
    rect(img, 12, 16, 18, 44, g)
    rect(img, 46, 16, 52, 44, g)
    rect(img, 27, 25, 37, 35, c)
    mask[6:58, 29:35] = mask[16:22, 12:52] = mask[38:44, 16:48] = True
    mask[16:44, 12:18] = mask[16:44, 46:52] = mask[25:35, 27:37] = True
    return img, mask


def tex_acryst(w=64, h=64):
    """Eerie faintly glowing violet/cyan Agartha crystal shard texture (Bay 3 incursion)."""
    img = canvas(w, h, (38, 24, 62)) + noise(h, w, 6)
    mask = np.zeros((h, w), dtype=bool)
    yy, xx = np.mgrid[0:h, 0:w]
    facet = ((xx + yy // 2) // 16) % 2 == 0
    img[facet] = (62, 38, 96)
    vein1 = np.abs(xx * 0.7 - yy * 0.4 - 6) < 2.2
    vein2 = np.abs(xx * 0.3 + yy * 0.6 - 38) < 1.8
    vein3 = np.abs(xx - 32 + np.sin(yy * 0.14) * 8) < 1.8
    img[vein1 | vein2] = (176, 122, 255)
    img[vein3] = (112, 218, 255)
    mask |= vein1 | vein2 | vein3
    return img, mask


def tex_aglow(w=64, h=64):
    # the sigil of the awakened chasm gate: glowing violet rings, cyan eye and radial runes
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
    """A portal pad: dark plate, a bright glowing border at footprint edge, inner frame and chevrons."""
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
    for i in range(3):
        y = 26 + i * 6
        for d in range(8):
            img[y + d // 2, 24 + d] = img[y + d // 2, 40 - d] = inner
            mask[y + d // 2, 24 + d] = mask[y + d // 2, 40 - d] = True
    return img, mask


def _mech_plate(base, *, rivets=True, seed=1, mask_border=None, fullbright=False, stripe=False, vent=False, frost=False):
    def make(w=64, h=64):
        r = np.random.default_rng(seed)
        yy, xx = np.mgrid[0:h, 0:w]
        edge = np.minimum.reduce([xx, w - 1 - xx, yy, h - 1 - yy])
        img = canvas(w, h, base).astype(float)
        n = r.normal(size=(h, w))
        if stripe:
            img[((xx + yy) // 13) % 2 == 0] = [232, 158, 40]
        if vent:
            img[(yy % 8 < 4) & (xx > 8) & (xx < w - 8)] *= 0.24
        img *= (0.98 + 0.06 * n + 0.08 * np.cos(yy / 14.0) + 0.02 * np.sin(xx * 1.6))[:, :, None]
        if not fullbright:
            img[edge < 3] *= 0.48
            img[(edge == 3) | (edge == 8)] *= 1.24
        if rivets:
            riv = (np.minimum(xx, w - 1 - xx) - 7) ** 2 + (np.minimum(yy, h - 1 - yy) - 7) ** 2 < 9
            img[riv] = [118, 112, 102]
            img[riv & (yy % 49 <= 7)] = [196, 186, 160]
        if frost:
            img[:] = [116, 2, 2]
            for angle in np.arange(6) * np.pi / 3:
                u = (xx - 32) * np.cos(angle) + (yy - 32) * np.sin(angle)
                v = (xx - 32) * np.sin(angle) - (yy - 32) * np.cos(angle)
                img[(u > 0) & (u < 25) & ((np.abs(v) < 2.4) | ((np.abs(np.abs(v) - u + 12) < 2.1) & (u < 20)))] = [233, 232, 213]
            img[np.hypot(xx - 32, yy - 32) < 4] = [233, 232, 213]
        mask = None
        if fullbright:
            mask = np.zeros((h, w), dtype=bool)
            b = mask_border or 4
            img[b:h - b, b:w - b] = base
            mask[b:h - b, b:w - b] = True
            img[edge < b] = np.clip(np.array(base) * 0.25, 0, 255)
        return np.clip(img, 0, 255).astype(int), mask
    return make


# Intentionally NO u_s_titan / GLACIER TITAN sign, and NO overhead drill bay signs in Workshop Hub v3
SIGNS = [
    ("s_lift", "PIT ELEVATOR", (255, 190, 90)),
]

TEXTURES = {
    "u_icecliff": tex_icecliff, "u_icefloor": tex_icefloor, "u_basalt": tex_basalt,
    "u_timber": tex_timber, "u_logwall": tex_logwall, "u_plank": tex_plank, "u_shingle": tex_shingle, "u_snow": tex_snow,
    "u_brick": tex_brick, "u_fire": tex_fire, "u_rug": tex_rug,
    "u_iron": tex_iron, "u_deck": tex_deck, "u_hazard": tex_hazard, "u_caution": tex_caution, "u_candy": tex_candy,
    "u_window": tex_window, "u_frostwin": tex_frostwin, "u_banner": tex_banner, "u_garland": tex_garland,
    "u_wreath": tex_wreath, "u_pine": tex_pine, "u_star": tex_star, "u_sleigh": tex_sleigh,
    "u_gift_r": make_gift((146, 30, 32), (218, 178, 62), (242, 216, 120)),
    "u_gift_g": make_gift((26, 94, 44), (218, 186, 96), (242, 224, 152)),
    "u_gift_b": make_gift((34, 62, 126), (206, 216, 232), (240, 244, 248)),
    "u_mil_armor": tex_mil_armor, "u_ammo": tex_ammo, "u_drum": tex_drum, "u_scorched": tex_scorched,
    "u_pipe_r": pipe((170, 14, 14), (230, 70, 60), (60, 4, 4)),
    "u_pipe_g": pipe((10, 130, 30), (90, 210, 110), (4, 50, 12)),
    "u_agartha": tex_agartha, "u_rune": tex_rune, "u_arune_on": tex_arune_on, "u_acryst": tex_acryst, "u_aglow": tex_aglow,
    "u_lamp": tex_lamp_amber, "u_flood": tex_flood, "u_redlamp": tex_redlamp,
    "u_rail": tex_rail, "u_brass": tex_brass, "u_bulbs": tex_bulbs, "u_tie": tex_tie, "u_cable": tex_cable,
    # Baked static Santa Mech materials (names <= 11 chars; non-fullbright reds map to Quake palette 64..79!)
    "u_m_red": _mech_plate((126, 2, 2), rivets=True, seed=201),
    "u_m_wine": _mech_plate((76, 2, 2), rivets=True, seed=202),
    "u_m_gold": _mech_plate((205, 134, 46), rivets=True, seed=203),
    "u_m_iron": _mech_plate((52, 55, 61), rivets=True, seed=204),
    "u_m_steel": _mech_plate((108, 114, 122), rivets=False, seed=205),
    "u_m_white": _mech_plate((208, 204, 188), rivets=False, seed=206),
    "u_m_stripe": _mech_plate((45, 43, 38), rivets=False, seed=207, stripe=True),
    "u_m_vent": _mech_plate((102, 114, 117), rivets=True, seed=208, vent=True),
    "u_m_frost": _mech_plate((116, 2, 2), rivets=False, seed=209, frost=True),
    "u_m_lamp": _mech_plate((255, 146, 33), rivets=False, seed=210, fullbright=True, mask_border=2),
    "u_m_eye": _mech_plate((255, 225, 136), rivets=False, seed=211, fullbright=True, mask_border=1),
    "u_m_saw_r": _mech_plate((127, 0, 0), rivets=False, seed=212),
}
for _n, _c in (("easy", (100, 235, 165)), ("med", (255, 196, 68)), ("hard", (255, 36, 20)), ("titan", (170, 130, 255))):
    TEXTURES["u_pad_" + _n] = (lambda c=_c: tex_pad(c))
for _n, _t, _c in SIGNS:
    TEXTURES["u_" + _n] = (lambda t=_t, c=_c: tex_sign(t, c))
# WAD2 miptex names are 15 characters at most; qbsp would silently turn longer ones into checkerboard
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
