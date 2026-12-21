"""Textures for giant_duel: cave rock, the Agarthan temple and workshop gear.

Each is a miptex (the size reference and the fallback) plus a sharper PNG in textures/giant_duel,
which the engine loads over it. A _glow PNG next to it is drawn fullbright.
"""

from pathlib import Path

import numpy as np
from PIL import Image

REPO = Path(__file__).resolve().parents[2]
RNG = np.random.default_rng(1224)
N = 512


def tile_noise(cells, seed):
    """Smooth value noise that wraps, one octave, N x N in -1..1."""
    g = np.random.default_rng(seed).uniform(-1, 1, (cells, cells))
    t = np.arange(N) * cells / N
    i = t.astype(int)
    f = t - i
    f = f * f * (3 - 2 * f)
    j = (i + 1) % cells
    rows = g[i][:, i] * (1 - f) + g[i][:, j] * f
    low = g[j][:, i] * (1 - f) + g[j][:, j] * f
    return rows * (1 - f[:, None]) + low * f[:, None]


def fbm(first, octaves, seed):
    return sum(tile_noise(first * 2**k, seed + k) * 0.55**k for k in range(octaves))


def ramp(value, stops):
    xs = [s[0] for s in stops]
    return np.stack([np.interp(value, xs, [s[1][c] for s in stops]) for c in range(3)], -1)


def rock():
    # Ridged strata with a lit upper edge, the cave shader's blue basalt.
    h = 0.62 * (1 - np.abs(fbm(4, 6, 10))) + 0.38 * fbm(8, 5, 40)
    h += 0.16 * np.sin((np.arange(N)[:, None] / N * 10 + 1.2 * fbm(3, 3, 70)) * 2 * np.pi)
    slope = np.roll(h, -2, 0) - np.roll(h, 2, 0) + 0.6 * (np.roll(h, -2, 1) - np.roll(h, 2, 1))
    base = ramp(h, [(-0.3, (24, 29, 42)), (0.3, (62, 72, 92)), (0.75, (104, 114, 132)), (1.1, (150, 160, 174))])
    return 1.1 * base * (1 + np.clip(slope * 1.9, -0.5, 0.6))[..., None]


def planks(tone, width, seed):
    x = np.arange(N)
    board = x // width
    shade = np.random.default_rng(seed).uniform(0.78, 1.15, N // width + 1)[board]
    grain = np.repeat(tile_noise(64, seed)[:1], N, 0) * 0.5 + fbm(8, 5, seed + 3) * 0.5
    img = np.array(tone)[None, None] * (shade[None, :, None] * (1 + 0.24 * grain[..., None]))
    edge = np.minimum(x % width, width - 1 - x % width)
    return img * np.clip(0.3 + edge / 5, 0.3, 1)[None, :, None]


def timber():
    return planks((142, 96, 56), 64, 5)


def crate():
    img = planks((168, 118, 66), 64, 8)
    y, x = np.indices((N, N))
    d = np.minimum.reduce([x, y, N - 1 - x, N - 1 - y])
    brace = (d < 52) | (np.abs(x - y) < 34)
    img[brace] = np.array((128, 84, 44)) * (0.9 + 0.2 * RNG.random((brace.sum(), 1)))
    img[(np.abs(d - 52) < 4) | ((np.abs(np.abs(x - y) - 34) < 4) & (d > 52))] = (52, 34, 20)
    for cx in (26, N // 2, N - 26):
        for cy in (26, N - 26):
            img[np.hypot(x - cx, y - cy) < 9] = (206, 196, 170)
    return img


def iron():
    y, x = np.indices((N, N))
    img = np.array((74, 82, 98)) * (1 + 0.14 * fbm(8, 5, 90))[..., None]
    seam = np.minimum(x % 256, y % 256)
    img[seam < 5] = (28, 32, 42)
    img[(seam >= 5) & (seam < 10)] = (128, 138, 154)
    for cx in range(28, N, 50):
        for cy in (26, 230, 282, 486):
            r = np.hypot(x - cx, y - cy)
            img[r < 9] = (156, 164, 176)
            img[(r >= 9) & (r < 12)] = (34, 38, 48)
    rust = np.clip(fbm(5, 5, 120) - 0.35, 0, 1)[..., None]
    return img * (1 - rust) + np.array((132, 74, 40)) * rust


def stripes(a, b, seed):
    y, x = np.indices((N, N))
    img = np.where((((x + y) // 64) % 2 == 0)[..., None], a, b).astype(float)
    return img * (1 + 0.1 * fbm(8, 4, seed))[..., None]


def bulbs():
    # Pine garland with lit bulbs, for platform edges on the workshop side.
    y, x = np.indices((N, N))
    img = ramp(fbm(32, 3, 200), [(-1, (8, 28, 14)), (0, (22, 70, 34)), (1, (62, 128, 66))])
    glow = np.zeros_like(img)
    colors = [(255, 70, 50), (255, 205, 90), (90, 220, 120), (110, 170, 255)]
    for row in range(4):
        for col in range(8):
            cx, cy = col * 64 + 32, row * 128 + 64 + 18 * np.sin(col * 1.57)
            r = np.hypot(x - cx, y - cy)
            c = np.array(colors[(row + col) % 4])
            img[r < 15] = c
            glow += (np.clip(1 - r / 30, 0, 1) ** 1.6)[..., None] * c
    return img, glow


def picture(path):
    return np.asarray(Image.open(REPO / "Misc" / path).convert("RGB").resize((N, N), Image.Resampling.LANCZOS)).astype(float)


def textures():
    hb, titan = "hyperborea_assets/textures/", "vq_pak/textures/giant_glacier/"
    garland, garland_glow = bulbs()
    return {
        "d_rock": (rock(), None),
        "d_stone": (picture(titan + "titan_stone.png") * 1.35, None),
        "d_fascia": (picture(titan + "titan_fascia.png") * 1.25, picture(titan + "titan_fascia_glow.png")),
        "d_rune": (picture(titan + "titan_rune.png") * 1.25, picture(titan + "titan_rune_glow.png")),
        "d_gold": (picture(hb + "hb_gold.png"), None),
        "d_relief": (picture(hb + "hb_relief.png"), None),
        "d_lapis": (picture(hb + "hb_lapis.png") * 1.3, None),
        "d_pave": (picture(hb + "hb_stone.png") * 0.72, None),
        "d_snow": (picture(hb + "hb_snow.png"), None),
        "d_timber": (timber(), None),
        "d_crate": (crate(), None),
        "d_iron": (iron(), None),
        "d_candy": (stripes((196, 26, 30), (232, 228, 218), 150), None),
        "d_hazard": (stripes((214, 160, 28), (30, 30, 34), 160), None),
        "d_bulbs": (garland, garland_glow),
    }


def install(folder, palette, miptex):
    """Write the PNGs and return the wad lumps."""
    folder.mkdir(parents=True, exist_ok=True)
    pal = np.frombuffer(palette, "u1").reshape(256, 3)[:224].astype(float)
    lumps = []
    for name, (img, glow) in textures().items():
        img = np.clip(img, 0, 255).astype("u1")
        Image.fromarray(img).save(folder / f"{name}.png")
        if glow is not None:
            Image.fromarray(np.clip(glow, 0, 255).astype("u1")).save(folder / f"{name}_glow.png")
        small = np.asarray(Image.fromarray(img).resize((128, 128), Image.Resampling.BOX)).astype(float)
        index = ((small[:, :, None] - pal) ** 2).sum(-1).argmin(-1).astype("u1")
        lumps.append((name, miptex(name, 128, 128, index.tobytes())))
    return lumps
