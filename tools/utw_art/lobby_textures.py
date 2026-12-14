#!/usr/bin/env python3
"""Procedural Quake textures for the workshop lift lobby (tests/maps/workhub.map), as a WAD2 file.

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
    img = canvas(w, h, (58, 64, 76)) + noise(h, w, 4)
    for y in range(0, h, 32):  # diamond plate: short ribs, alternating direction
        for x in range(0, w, 32):
            for k in range(4):
                if ((x + y) // 32) % 2:
                    rect(img, x + 4, y + 4 + k * 7, x + 28, y + 6 + k * 7, (84, 92, 106))
                else:
                    rect(img, x + 4 + k * 7, y + 4, x + 6 + k * 7, y + 28, (84, 92, 106))
    rect(img, 0, 0, w, 2, (30, 34, 42))
    rect(img, 0, 0, 2, h, (30, 34, 42))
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


def tex_lamp(w=64, h=64):
    img = canvas(w, h, (20, 18, 22))
    mask = np.zeros((h, w), dtype=bool)
    yy, xx = np.mgrid[0:h, 0:w]
    r = np.hypot(xx - w / 2 + .5, yy - h / 2 + .5)
    img[r < 28] = (60, 52, 50)
    img[r < 22] = (120, 14, 12)
    img[r < 12] = (190, 24, 20)
    mask[r < 22] = True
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


SIGNS = [
    ("s_karst", "KARST SURVEY", (92, 60, 200)),
    ("s_flight", "TASTING FLIGHT", (70, 200, 130)),
    ("s_vault", "VAULT RUN", (210, 170, 60)),
    ("s_holdout", "DRILL HOLDOUT", (230, 110, 50)),
    ("s_worm", "WORM HUNT", (70, 140, 230)),
    ("s_titan", "GLACIER TITAN", (200, 40, 40)),
]

TEXTURES = {
    "u_deck": tex_deck, "u_slope": tex_slope, "u_hazard": tex_hazard, "u_candy": tex_candy,
    "u_pipe_r": pipe((170, 14, 14), (230, 70, 60), (60, 4, 4)),
    "u_pipe_g": pipe((10, 130, 30), (90, 210, 110), (4, 50, 12)),
    "u_rail": tex_rail, "u_tie": tex_tie, "u_timber": tex_timber, "u_window": tex_window,
    "u_bulbs": tex_bulbs, "u_wreath": tex_wreath, "u_gate": tex_gate, "u_lamp": tex_lamp,
    "u_shaft": tex_shaft, "u_rock": tex_rock, "u_panel": tex_panel, "u_brass": tex_brass,
    "u_cable": tex_cable,
}
for _n, _c in (("karst", (150, 130, 255)), ("flight", (170, 255, 190)), ("vaults", (255, 220, 120)),
               ("holdout", (255, 140, 70)), ("worm", (120, 190, 255)), ("titan", (255, 70, 60))):
    TEXTURES["u_pad_" + _n] = (lambda c=_c: tex_pad(c))
for _n, _t, _c in SIGNS:
    TEXTURES["u_" + _n] = (lambda t=_t, c=_c: tex_sign(t, c))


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
