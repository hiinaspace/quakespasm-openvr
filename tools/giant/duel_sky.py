"""Two skies inside the Earth. All six faces of each use one continuous direction field.

cavern: rock overhead and a dark cloud sea below, for the fight and the credits.
inners: the inner continent under the cloud deck, shown once the players fall through it.
"""

import numpy as np
from PIL import Image, ImageFont, ImageDraw
from pathlib import Path
import struct
import sys


def smooth(x):
    x = np.clip(x, 0, 1)
    return x * x * (3 - 2 * x)


def mix(a, b, t):
    return a + (b - a) * np.asarray(t)[..., None]


def sky(folder):
    folder.mkdir(exist_ok=True, parents=True)
    rng = np.random.default_rng(2412)
    table = rng.standard_normal((512, 512)).astype("f")

    def noise(x, y):
        i, j = np.floor(x).astype(int), np.floor(y).astype(int)
        a, b = smooth(x - i), smooth(y - j)

        def row(r):
            return table[r % 512, i % 512] * (1 - a) + table[r % 512, (i + 1) % 512] * a

        return row(j) * (1 - b) + row(j + 1) * b

    def field(x, y):
        return sum(noise(x * s, y * s) * s**-0.75 for s in (1, 2, 4, 8, 16, 32, 64))

    n = 512
    v, u = np.indices((n, n), dtype="f")
    u, v = (u + 0.5) * 2 / n - 1, 1 - (v + 0.5) * 2 / n
    one = np.ones_like(u)
    for suffix, (x, y, z) in zip(
        ("rt", "lf", "bk", "ft", "up", "dn"),
        [
            (one, -u, v),
            (-one, u, v),
            (u, one, v),
            (-u, -one, v),
            (-v, -u, one),
            (v, -u, -one),
        ],
    ):
        length = np.sqrt(x * x + y * y + z * z)
        x, y, z = x / length, y / length, z / length
        # Sky fades from sunlit cirrus to a dark aurora overhead.
        air = mix(
            np.array([255, 193, 127]),
            np.array([47, 119, 163]),
            smooth((z + 0.12) * 3.6),
        )
        air = mix(air, np.array([11, 17, 53]), smooth((z - 0.06) * 1.6))
        sun = np.maximum(0, x * 0.547 + y * 0.831 + z * 0.102)
        air += np.array([155, 114, 61]) * (0.45 * sun**22 + 2 * sun**1400)[..., None]
        curtain = z - 0.47 - 0.105 * np.sin(x * 9 + y * 4) - 0.06 * np.sin(y * 15)
        air += (
            np.array([13, 150, 103])
            * (np.exp(-abs(curtain) * 12) * (0.75 + 0.25 * np.cos(125 * x + 89 * y)))[
                ..., None
            ]
        )
        # The underside of the cloud sea just fallen through, with the aurora showing in its rifts.
        reach = 1.6 / (0.16 + np.maximum(0.0, z))
        deck = field(x * reach + 40, y * reach + 9)
        under = mix(np.array([92, 112, 150]), np.array([255, 226, 190]), smooth(deck * 0.45 + 0.35))
        air = mix(air, under, smooth((z - 0.16) * 5) * smooth(deck * 0.8 + 0.95))
        # Shallow projection preserves coastlines all the way to the horizon.
        q = 3 / (0.26 + np.maximum(0.0, -z))
        a, b = x * q + 21, y * q - 6
        h = field(a, b) + 0.38
        relief = (np.roll(h, 1, 0) - h) * 48
        land = mix(
            np.array([16, 63, 104]), np.array([41, 171, 178]), smooth((h + 0.8) * 1.3)
        )
        rock = mix(np.array([45, 99, 74]), np.array([107, 86, 95]), smooth(h * 0.62))
        rock = mix(rock, np.array([212, 217, 228]), smooth((h - 1.55) * 1.6))
        land = mix(land, rock + relief[..., None], smooth(h * 14))
        land += np.array([138, 96, 48]) * (np.exp(-abs(h) * 16))[..., None]
        peaks = field(3 * x + 3 * y, 6 * x - 5 * y) * 0.023 - 0.085
        land = mix(land, np.array([152, 156, 184]), smooth((z + 0.44) * 2.75) * 0.9)
        color = mix(land, air, smooth((z - peaks) * 210))
        cloud = field(x * 5 + 1 + z * 2, y * 5 + z * 4) - 0.6
        color = mix(
            color,
            np.array([255, 237, 216]),
            smooth(cloud) * 0.78 * smooth((abs(z) - 0.07) * 5),
        )
        Image.fromarray(np.clip(color, 0, 255).astype("u1")).save(
            folder / f"inners{suffix}.png"
        )

        # The cavern. Ridged rock hangs from above and thins into haze at the horizon.
        q = 2.2 / (0.2 + np.maximum(0.0, z))
        a, b = x * q + 5, y * q + 77
        ridge = 1 - np.abs(field(a, b)) * 0.75
        relief = (np.roll(ridge, 1, 0) - ridge) * 150 + (np.roll(ridge, 1, 1) - ridge) * 90
        strata = np.sin((b * 1.7 + 0.8 * field(a * 0.5, b * 0.5)) * 5) * 0.12
        stone = mix(np.array([15, 17, 27]), np.array([92, 92, 112]), smooth(ridge * 0.95 + strata - 0.12))
        stone = stone + np.clip(relief * 1.6, -34, 46)[..., None]
        vein = np.exp(-abs(field(a * 0.6 + 31, b * 0.6)) * 34) * smooth(field(a * 0.4, b * 0.4 + 9))
        stone += np.array([126, 52, 190]) * vein[..., None]
        teeth = 0.13 + 0.07 * noise(np.arctan2(y, x) * 9 + 40, z * 0) + 0.05 * noise(np.arctan2(y, x) * 31 + 200, z * 0)
        haze = mix(np.array([30, 40, 70]), np.array([88, 80, 104]), np.exp(-abs(z) * 11))
        roof = mix(haze, stone, smooth((z - teeth) * 60) * (0.35 + 0.65 * smooth((z - 0.1) * 2.6)))
        # Unbroken cloud, kept dark and even so the credits stand out against it.
        q = 1.5 / (0.13 + np.maximum(0.0, -z))
        puff = field(x * q + 3, y * q + 51)
        lit = np.clip((np.roll(puff, 2, 0) - puff) * 34, -16, 26)
        sea = mix(np.array([30, 40, 68]), np.array([82, 98, 134]), smooth(puff * 0.32 + 0.5)) + lit[..., None] * 0.6
        sea = mix(haze, sea, smooth(-z * 7))
        color = np.where((z > 0)[..., None], roof, sea)
        Image.fromarray(np.clip(color, 0, 255).astype("u1")).save(
            folder / f"cavern{suffix}.png"
        )


def sprite(path, pixels):
    h, w = pixels.shape
    path.write_bytes(
        struct.pack(
            "<4siifiiifiiiiii",
            b"IDSP",
            1,
            2,
            float(np.hypot(h, w) / 2),
            w,
            h,
            1,
            0.0,
            0,
            0,
            -w // 2,
            h // 2,
            w,
            h,
        )
        + pixels.tobytes()
    )


def credits():
    """(small line, [big rows]) for each card in credits.txt."""
    cards = []
    for line in (Path(__file__).parent / "credits.txt").read_text().splitlines():
        if line.strip() and not line.startswith("#"):
            small, big = line.split("|")
            cards.append((small.strip(), [row.strip() for row in big.split("/")]))
    return cards


def title_cards(folder):
    # Floating title cards in the game world, set in Pillow's bundled font.
    for old in folder.glob("roll*.spr"):
        old.unlink()
    for i, (small, big) in enumerate(credits()):
        image = Image.new("L", (2048, 448), 255)
        draw = ImageDraw.Draw(image)
        limit, step = {1: (200, 0), 2: (130, 142), 3: (86, 88)}[len(big)]
        middle = 300 if len(big) == 3 else 270
        rows = [(small, 84, 90, 111)]
        rows += [(row, limit, middle + step * (n - (len(big) - 1) / 2), 254) for n, row in enumerate(big)]
        for line, size, y, col in rows:
            while draw.textlength(line, ImageFont.load_default(size=size)) > 1960:
                size -= 4
            draw.text(
                (1024, y),
                line,
                font=ImageFont.load_default(size=size),
                anchor="mm",
                fill=col,
                stroke_width=12,
                stroke_fill=1,
            )
        # Indexed sprites need binary edges. Quantize the antialias fringes.
        a = np.array(image)
        ink = np.where(np.arange(a.shape[0])[:, None] < 150, 111, 254)
        a = np.where(a == 255, 255, np.where(a > ink // 2, ink, 1)).astype("u1")
        sprite(folder / f"roll{i}.spr", a)


def fall_art(folder):
    title_cards(folder)
    # Solid billows with a broken rim, lit from above. Sprites cannot blend.
    y, x = np.indices((256, 768))
    rng = np.random.default_rng(87)
    cloud = np.full(x.shape, -1.0)
    lit = np.zeros(x.shape)
    for _ in range(46):
        cx = rng.uniform(110, 658)
        r = rng.uniform(34, 74) * (0.45 + 0.55 * np.sin(np.pi * (cx - 60) / 648))
        cy = 176 - rng.uniform(0, 1) * 92 * np.sin(np.pi * (cx - 60) / 648)
        ball = 1 - ((x - cx) / (r * 1.35)) ** 2 - ((y - cy) / r) ** 2
        lit = np.where(ball > cloud, (cy - y) / r, lit)
        cloud = np.maximum(cloud, ball)
    grain = rng.random(x.shape)
    tone = lit + (grain - 0.5) * 0.35
    shade = np.where(tone > 0.45, 254, np.where(tone > 0.05, 14, 12))
    sprite(
        folder / "mist.spr",
        np.where(cloud > 0.22 * grain, shade, 255).astype("u1"),
    )
    # Quiet slate for the cave, so the credits are the brightest thing there.
    dusk = np.where(tone > 0.45, 40, np.where(tone > 0.05, 39, 38))
    sprite(folder / "dusk.spr", np.where(cloud > 0.22 * grain, dusk, 255).astype("u1"))
    sprite(
        folder / "wind.spr",
        np.where(
            abs(np.arange(12) - 6)[None, :]
            < 3 * np.sin(np.arange(320)[:, None] * np.pi / 320),
            246,
            255,
        ).astype("u1"),
    )


def flight(poses, parts, santa):
    """Pose each rigid casting around its bearing. Root descent is server-side."""
    from rigid_titan import rotation as rot
    from foundry import Forge

    start = len(poses)
    rest = poses[0][1]
    ends = dict(zip(parts, [*list(parts.values())[1:], len(rest)]))
    if santa:
        # Brace, bottom the hydraulic suspension, overshoot, then settle.
        keys = [
            (-8, -8, 41, 101, -25, 18, 81, -6),
            (-4, 1, 40, 98, -20, 14, 67, 3),
            (8, 4, 46, 88, -18, 16, 58, 11),
            (20, 6, 52, 91, -8, 23, 65, 18),
            (26, 8, 53, 94, -3, 26, 69, 20),
            (24, 8, 55, 93, -3, 27, 68, 18),
            (18, 5, 48, 88, -6, 25, 61, 14),
            (9, 1, 41, 79, -14, 16, 49, 8),
            (-4, -4, 34, 68, -19, 2, 38, -4),
            (-6, -6, 27, 60, -19, -4, 33, -6),
            (-2, -3, 20, 57, -16, -9, 26, -2),
            (4, 0, 13, 53, -12, -14, 18, 0),
        ]
        for k, key in enumerate(keys):
            mesh = Forge().build(key)
            assert mesh.parts == parts
            points = np.array(mesh.points)
            scale = np.ptp(rest[: parts["waist"], 2]) / np.ptp(
                points[: parts["waist"], 2]
            )
            p = points * scale - [0, 0, 1056]
            p[parts["waist"] :, 2] -= [0, 0, 55, 170, 262, 230, 150, 80, 0, -25, 0, 0][
                k
            ]
            poses.append((f"land{k}", p))
    begin = len(poses)
    for k in range(8):
        phase = k * np.pi / 4
        xyz = rest.copy()
        for side in (-1, 1):
            beat = np.sin(phase + side * 1.2)
            if santa:
                stem = str(side)
                arm = slice(
                    parts["bicep" + stem], parts["pauldron1"] if side < 0 else len(rest)
                )
                pivot = np.array([0, side * 850, 1040])
                leg = slice(parts["boot" + stem], ends["boot" + stem])
                hip = np.array([0, side * 450, 185])
            else:
                stem = "Right" if side < 0 else "Left"
                arm = [
                    slice(parts[stem + n], ends[stem + n]) for n in ("_arm", "_fist")
                ]
                pivot = np.array([-100, side * 745, 2150])
                leg = slice(parts[stem + "_boot"], ends[stem + "_greave"])
                hip = np.array([0, side * 360, 1520])
            spread = (
                rot(2, -side * (10 + beat * 13))
                @ rot(0, side * ((47 if santa else 66) + beat * 11))
                @ rot(1, 11 * side + 12 * beat)
            )
            for seg in [arm] if santa else arm:
                xyz[seg] = (rest[seg] - pivot) @ spread.T + pivot
            xyz[leg] = (rest[leg] - hip) @ (
                rot(1, side * (15 + 12 * beat)) @ rot(0, side * 10)
            ).T + hip
        poses.append((f"drift{k}", xyz))
    clips = {"Freefall": ([*range(begin, begin + 8), begin], 0.25)}
    if santa:
        clips["Touchdown"] = ([*range(start, begin), 0], 0.15)
    return clips


if __name__ == "__main__":  # only the credit cards: tools/giant/build_credits.sh
    title_cards(Path(sys.argv[1]))
