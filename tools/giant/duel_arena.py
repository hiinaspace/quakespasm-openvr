"""The duel's arena: a round cave under a broken shaft, half Agarthan temple and half workshop.

Heights are walking surfaces. All of it is func_walls that lift away when the floor breaks, inside a
sealed sky box. info_notnull targetnames place the beacons and supplies for titan_fight.inc.
"""

from math import cos, hypot, pi, sin
from random import Random

TOP = 3904  # ceiling
ROOF = 7168  # top of the shaft
PILLARS = (1, 4, 7.2, 10, 13, 16, 19.2, 22)


def arena(parts, box, entity):
    rng = Random(1224)

    def polar(r, i):
        return round(r * cos(i * pi / 12)), round(r * sin(i * pi / 12))

    def solid(low, high, z0, z1, tex, top=None, scale=4):
        """Convex loft between two similar CCW outlines."""
        n = len(low)
        faces = []
        for k in range(n):
            (x, y), (u, w), (a, b) = low[k], low[(k + 1) % n], high[k]
            faces.append(f"( {x:.2f} {y:.2f} {z0} ) ( {a:.2f} {b:.2f} {z1} ) ( {u:.2f} {w:.2f} {z0} ) {tex}")
        faces.append(f"( 0 0 {z0} ) ( 1 0 {z0} ) ( 0 1 {z0} ) {tex}")
        faces.append(f"( 0 0 {z1} ) ( 0 1 {z1} ) ( 1 0 {z1} ) {top or tex}")
        parts.append("{\n" + "".join(f"{f} 0 0 0 {scale} {scale}\n" for f in faces) + "}")

    def sector(i, inner, outer, bottom, top, tex, up=None, scale=4):
        v = [polar(inner, i), polar(outer, i), polar(outer, i + 1), polar(inner, i + 1)]
        solid(v, v, bottom, top, tex, up, scale)

    def cone(x, y, z0, r0, z1, r1, tex, sides=6, turn=0.0, lean=(0, 0), rough=0.0, scale=4, top=None):
        angles = [turn + 2 * pi * (k + rough * rng.uniform(-0.38, 0.38)) / sides for k in range(sides)]
        low = [(x + r0 * cos(a), y + r0 * sin(a)) for a in angles]
        high = [(x + lean[0] + r1 * cos(a), y + lean[1] + r1 * sin(a)) for a in angles]
        solid(low, high, z0, z1, tex, top, scale)

    def light(x, y, z, value, reach, color):
        value, reach = value * 1.4, reach * 1.35
        entity("light", x, y, z, f'"light" "{value}"\n"wait" "{value / reach:.3f}"\n"_color" "{color}"')

    pieces = [0]

    def piece(tag="ring"):
        if tag == "ring":
            tag = f"ring{pieces[0]}"
            pieces[0] += 1
        parts.append('}\n{\n"classname" "func_wall"\n"_shadow" "1"\n"targetname" "' + tag + '"')

    def temple(i):
        return 6 <= i % 24 < 18

    # The enclosing world stays sealed after all the staging is gone.
    parts[0] += '\n"sky" "cavern"\n"skyfog" "0"\n"_skylight" "128"'
    lo, hi = -4032, ROOF + 448
    for side in (-1, 1):
        a, b = sorted((side * 4032, side * 4096))
        box(a, -4096, lo - 64, b, 4096, hi + 64, tex="sky_inner")
        box(-4032, a, lo - 64, 4032, b, hi + 64, tex="sky_inner")
    box(-4032, -4032, lo - 64, 4032, 4032, lo, tex="sky_inner")
    box(-4032, -4032, hi, 4032, 4032, hi + 64, tex="sky_inner")

    # Temple floor. Pavement with a dark band, so the plates read as slabs.
    rows = [-3968, -1328, 1328, 3968]
    for i in range(12):
        piece(f"plate{i}")
        x, y0, y1 = -3968 + (i % 4) * 1984, rows[i // 4], rows[i // 4 + 1]
        box(x, y0, -64, x + 1984, y1, 0, tex="d_pave" if (i + i // 4) % 2 else "d_stone", scale=4)

    # The hatch: rock on iron ribs, under the shaft.
    for i in range(6):
        piece(f"lid{i}")
        x, y = (i % 3) * 960, (i // 3 - 1) * 1600
        box(x, y, TOP, x + 960, y + 1600, TOP + 64, tex="d_rock", scale=8)
        for dx in (36, 864):
            box(x + dx, y + 16, TOP - 80, x + dx + 60, y + 1584, TOP, tex="d_iron", scale=2)
        cone(x + 480, y + 800, TOP - 210, 40, TOP, 330, "d_rock", 7, rng.random(), rough=1)

    # Cave roof round the hatch.
    piece()
    box(-3968, -3968, TOP, 0, 3968, TOP + 64, tex="d_rock", scale=8)
    box(2880, -3968, TOP, 3968, 3968, TOP + 64, tex="d_rock", scale=8)
    for y in (-3968, 1600):
        box(0, y, TOP, 2880, y + 2368, TOP + 64, tex="d_rock", scale=8)
    # Stalactites hang clear of the mechs, mostly over the galleries.
    for half in (0, 12):
        piece()
        for k in range(20):
            x, y = polar(rng.uniform(2500, 3650), half + rng.uniform(0, 12))
            if -300 < x < 3180 and abs(y) < 1900:
                continue
            cone(x, y, TOP - rng.randint(260, 900), 10, TOP, rng.randint(90, 210), "d_rock", 6, rng.random(), rough=1)

    # The shaft Santa dug: rough rock, drill ribs and work lights up to the dark.
    for side in range(4):
        piece()
        wall = [(-64, -1664, 0, 1664), (2880, -1664, 2944, 1664), (0, -1664, 2880, -1600), (0, 1600, 2880, 1664)][side]
        box(wall[0], wall[1], TOP + 64, wall[2], wall[3], ROOF, tex="d_rock", scale=8)
        for k in range(16):
            along, z = rng.uniform(0.04, 0.96), rng.randint(TOP + 80, ROOF - 700)
            x = wall[0] + 32 if side < 2 else 2880 * along
            y = wall[1] + 32 if side >= 2 else -1600 + 3200 * along
            r = rng.randint(190, 340)
            cone(x, y, z, r * 0.5, z + rng.randint(420, 700), r, "d_rock", 7, rng.random(), rough=1)
        for z in range(TOP + 520, ROOF, 880):
            inset = [(0, -1600, 70, 1600), (2810, -1600, 2880, 1600), (0, -1600, 2880, -1530), (0, 1530, 2880, 1600)][side]
            box(*inset[:2], z, *inset[2:], z + 90, tex="d_iron", scale=2)
            box(*inset[:2], z + 90, *inset[2:], z + 110, tex="d_hazard", scale=1)
    piece()
    box(-64, -1664, ROOF, 2944, 1664, ROOF + 64, tex="d_rock", scale=4)

    for i in range(24):
        old = temple(i)
        piece()
        floor, trim = ("d_pave", "d_fascia") if old else ("d_timber", "d_bulbs")
        # Outer cave wall, then bulges in front of it to break up the round.
        sector(i, 3830, 3968, -64, TOP, "d_rock", scale=8)
        for band in range(4):
            r = rng.randint(200, 330)
            x, y = polar(3850 + rng.randint(-20, 60), i + rng.uniform(0.2, 0.8))
            z = -40 + band * 960 + rng.randint(0, 180)
            cone(x, y, z, r, z + rng.randint(560, 940), r * rng.uniform(0.45, 0.8), "d_rock", 7, rng.random(), rough=1, scale=6)

        def deck(inner, z, outer=3870, thick=72):
            sector(i, inner, outer, z - thick, z - 16, "d_stone" if old else "d_iron", scale=2)
            sector(i, inner, outer, z - 16, z, floor, scale=2)
            sector(i, inner - 14, inner, z - thick + 6, z - 6, trim, scale=1)

        # A full lower ring, two broken terraces, and half steps in the gaps.
        deck(2250, 576)
        if i % 6 in (0, 1, 4, 5):
            deck(2770, 1320)
        else:
            deck(2820, 948, 3500)
        if i in (2, 3, 9, 10, 11, 12, 13, 14, 20, 21):
            deck(2950, 2056)
        elif i % 2 == 0:
            deck(2900, 1690, 3420)
        if i % 6 == 1:
            deck(2980, 2760, 3600)

        if i % 2:
            # Columns: carved octagons on the temple side, braced iron masts on the other.
            x, y = polar(3330, i)
            if old:
                cone(x, y, 0, 120, 70, 120, "d_gold", 8, pi / 8, scale=1)
                cone(x, y, 70, 92, TOP, 80, "d_stone", 8, pi / 8, scale=2)
                for z in (640, 1392, 2130, 3200):
                    cone(x, y, z, 112, z + 60, 112, "d_gold", 8, pi / 8, scale=1)
            else:
                box(x - 66, y - 66, 0, x + 66, y + 66, TOP, tex="d_iron", scale=2)
                for z in (640, 1392, 2130, 3200):
                    box(x - 84, y - 84, z, x + 84, y + 84, z + 70, tex="d_candy", scale=1)
        # Cover on the lower ring and terraces, with gaps to run through.
        for r, z in ((2660, 576), (3060, 576), (3080, 1320)):
            if z == 1320 and i % 6 not in (1, 4):
                continue
            if (i + r // 100) % 3 == 0 or i in (17, 18):
                continue
            x, y = polar(r, i + rng.uniform(0.3, 0.7))
            if any(hypot(x - a, y - b) < 330 for a, b in (polar(2480, j) for j in PILLARS)):
                continue
            if old:
                if rng.random() < 0.5:
                    cone(x, y, z, 84, z + 26, 84, "d_gold", 8, 0, scale=1)
                    cone(x, y, z + 26, 62, z + rng.choice((66, 120, 210)), 58, "d_stone", 8, 0, scale=1)
                else:
                    box(x - 110, y - 34, z, x + 110, y + 34, z + 62, tex="d_relief", scale=1)
                    box(x - 118, y - 42, z + 62, x + 118, y + 42, z + 74, tex="d_lapis", scale=1)
            else:
                box(x - 48, y - 48, z, x + 48, y + 48, z + 96, tex="d_crate", scale=0.75)
                box(x + 52, y - 30, z, x + 116, y + 34, z + 64, tex="d_crate", scale=0.5)
                if rng.random() < 0.5:
                    box(x - 34, y - 30, z + 96, x + 30, y + 34, z + 160, tex="d_crate", scale=0.5)

    # Pillars as thick as a mech's leg on the gallery's edge, to put between you and a pod.
    for i in PILLARS:
        piece()
        x, y = polar(2480, i)
        if temple(int(i)):
            cone(x, y, 0, 215, 90, 205, "d_gold", 8, pi / 8, scale=2)
            cone(x, y, 90, 172, TOP, 158, "d_stone", 8, pi / 8, scale=3)
            for z in (700, 1500, 2300, 3100):
                cone(x, y, z, 178, z + 190, 176, "d_relief", 8, pi / 8, scale=2)
                cone(x, y, z + 190, 192, z + 230, 192, "d_gold", 8, pi / 8, scale=1)
            cone(x, y, TOP - 260, 170, TOP, 270, "d_stone", 8, pi / 8, scale=2)
        else:
            cone(x, y, 0, 210, 70, 200, "d_iron", 10, 0, scale=2)
            cone(x, y, 70, 160, TOP, 160, "d_iron", 10, 0, scale=3)
            for z in (640, 1440, 2240, 3040):
                cone(x, y, z, 176, z + 130, 176, "d_candy", 10, 0, scale=2)
            cone(x, y, TOP - 200, 162, TOP, 250, "d_iron", 10, 0, scale=2)

    # Stairs from the pit, and rock on its rim under the gallery.
    for sign in (-1, 1):
        piece()
        for n in range(36):
            y = sign * (1400 + 24 * n)
            box(-360, y - 12, 0, -72, y + 12, (n + 1) * 16, tex="d_pave", scale=2)
    piece()
    for k in range(18):
        x, y = polar(2330 + rng.randint(0, 260), k * 24 / 18 + 0.4)
        if abs(x) < 520:
            continue
        cone(x, y, 0, rng.randint(110, 200), rng.randint(180, 480), rng.randint(40, 90), "d_rock", 6, rng.random(), rough=1)

    # Fallen masonry in the pit, low enough to vault.
    piece()
    for k in range(16):
        x, y = polar(rng.uniform(1900, 2150), k * 1.5 + rng.uniform(0, 0.8))
        if abs(x) < 460:
            continue
        if temple(int(k * 1.5)):
            box(x - 90, y - 45, 0, x + 90, y + 45, rng.choice((48, 72, 104)), tex="d_stone", scale=1)
        else:
            box(x - 40, y - 40, 0, x + 40, y + 40, 80, tex="d_crate", scale=0.625)

    # The ruined altar between the mechs, and the platform chained over it.
    piece()
    cone(0, 0, 0, 420, 40, 420, "d_gold", 8, pi / 8, scale=2)
    cone(0, 0, 40, 340, 84, 320, "d_pave", 8, pi / 8, scale=2)
    for k in range(4):
        x, y = 260 * cos(pi / 4 + k * pi / 2), 260 * sin(pi / 4 + k * pi / 2)
        cone(x, y, 84, 46, 84 + (150, 330, 90, 250)[k], 40, "d_stone", 8, 0, scale=1)
    piece()
    cone(0, 0, 1960, 150, 2030, 250, "d_stone", 8, pi / 8, scale=2)
    cone(0, 0, 2030, 262, 2056, 262, "d_gold", 8, pi / 8, scale=2, top="d_rune")
    for k in range(4):
        x, y = 125 * cos(pi / 4 + k * pi / 2), 125 * sin(pi / 4 + k * pi / 2)  # clear of the rim, where players climb over
        box(x - 9, y - 9, 2056, x + 9, y + 9, TOP, tex="d_iron", scale=1)

    # Chained crane platforms: a run-up to the mechs' shoulders and heads.
    for k, i in enumerate((2.5, 5.5, 8.5, 14.5, 17.5, 20.5)):
        piece()
        x, y = polar(2560, i)
        z = (2420, 1700, 2420, 1700, 2420, 1700)[k]
        old = temple(int(i))
        box(x - 170, y - 170, z - 40, x + 170, y + 170, z, tex="d_pave" if old else "d_timber", scale=2)
        for dx, dy, ex, ey in ((-182, -182, 182, -170), (-182, 170, 182, 182), (-182, -170, -170, 170), (170, -170, 182, 170)):
            box(x + dx, y + dy, z - 52, x + ex, y + ey, z - 2, tex="d_fascia" if old else "d_bulbs", scale=1)
        for dx in (-150, 150):
            for dy in (-150, 150):
                box(x + dx - 7, y + dy - 7, z, x + dx + 7, y + dy + 7, TOP, tex="d_iron", scale=1)

    # Rune discs and banners of gold on the temple wall, gear on the workshop's.
    piece()
    for i in (7.5, 11.5, 15.5):
        x, y = polar(3690, i)
        cone(x, y, 600, 150, 760, 130, "d_gold", 8, 0, scale=1)
        cone(x, y, 760, 104, 1180, 88, "d_rune", 8, 0, scale=2)
        cone(x, y, 1180, 88, 1250, 10, "d_gold", 8, 0, scale=1)
    piece()
    for i in (0.5, 20.5):
        x, y = polar(3640, i)
        cone(x, y, 576, 120, 860, 120, "d_iron", 12, 0, scale=1)  # boiler
        cone(x, y, 860, 120, 940, 40, "d_candy", 12, 0, scale=1)
        box(x - 18, y - 18, 940, x + 18, y + 18, 1240, tex="d_iron", scale=1)

    # Santa's beacons: a candy mast on a plinth, one per level.
    beacons = [(polar(2900, 22.5), 576), (polar(3120, 10.5), 1320), (polar(3240, 3), 2056)]
    piece()
    for (x, y), z in beacons:
        cone(x, y, z, 80, z + 22, 70, "d_iron", 8, 0, scale=1)
        cone(x, y, z + 22, 13, z + 190, 11, "d_candy", 8, 0, scale=0.5)
    parts.append("}")

    for n, ((x, y), z) in enumerate(beacons):
        entity("info_notnull", x, y, z + 230, f'"targetname" "beacon{n}"')
    supplies = [(3350, 1.5, 576), (3350, 7.5, 576), (3350, 13.5, 576), (3350, 19.5, 576), (3000, 4.5, 1320),
                (3000, 12.5, 1320), (3000, 18.5, 1320), (3250, 11.5, 2056), (3300, 1.5, 2760), (3300, 13.5, 2760),
                (3500, 4.5, 576), (3500, 10.5, 576), (3500, 16.5, 576), (3500, 22.5, 576), (2050, 2.5, 0),
                (2050, 14.5, 0), (3100, 0.5, 1320), (3100, 7.5, 1320), (3100, 13.5, 2056), (3250, 20.5, 2056)]
    for n, (r, i, z) in enumerate(supplies):
        entity("info_notnull", *polar(r, i), z + 40, f'"targetname" "supply{n}"')
    entity("info_notnull", 0, 0, 2130, '"targetname" "mega"')
    for i, x in enumerate((0, 120, -120, 240)):
        entity("info_player_coop" if i else "info_player_start", x, -2830, 1350, '"angles" "-11 90 0"')

    amber, violet, gold, ice = "255 176 96", "190 90 255", "255 206 130", "130 180 255"
    for i in range(24):
        old = temple(i)
        if i % 2:
            light(*polar(2950, i + 0.5), 860, 210, 1100, gold if old else amber)
        if i % 3 == 0:
            light(*polar(3100, i + 0.5), 1640, 190, 1200, violet if old else amber)
        if i % 4 == 2:
            light(*polar(3050, i), 2900, 180, 1500, ice)
    for i in (7.5, 11.5, 15.5):
        light(*polar(3480, i), 980, 260, 800, violet)
    for i in range(0, 24, 4):
        light(*polar(1950, i + 2), 1500, 130, 2600, ice if temple(i + 2) else gold)
    light(0, 0, 260, 200, 1500, violet)
    light(0, 0, 2500, 170, 2600, gold)
    for z, value in ((4700, 240), (5600, 210), (6600, 150)):
        light(420, -900, z, value, 1700, amber)
        light(2460, 900, z, value, 1700, ice)


def duel_sprites(folder):
    import struct

    header = struct.pack("<4siifiiifiiiiii", b"IDSP", 1, 2, 136.0, 192, 192, 1, 0.0, 0, 0, -96, 96, 192, 192)

    def pixel(x, y):
        if min(abs(x), abs(y)) > 34:
            return 255
        return 15 if min(abs(x), abs(y)) > 24 or max(abs(x), abs(y)) > 86 else 106

    def target(x, y):
        d = x * x + y * y
        if 63**2 < d < 90**2 or d < 17**2:
            return 254 if d < 72**2 else 245
        if d < 96**2 and (d > 53**2 or d < 24**2):
            return 0
        return 255

    def star(edge, fill):
        def draw(x, y):
            from math import atan2, hypot

            a = (atan2(x, -y) + pi / 5) % (2 * pi / 5) - pi / 5
            reach = 90 * cos(pi / 5 * 2) / cos(2 * pi / 5 - abs(a))
            r = hypot(x, y)
            return 255 if r > reach else edge if r > reach - 9 else fill

        return draw

    for name, fn in (("repair", pixel), ("open", target), ("star_off", star(8, 3)), ("star_on", star(254, 111))):
        pixels = bytes(fn(x, y) for y in range(-96, 96) for x in range(-96, 96))
        (folder / f"{name}.spr").write_bytes(header + pixels)
