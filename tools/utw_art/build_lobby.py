#!/usr/bin/env python3
"""Writes and compiles the Workshop hub: tests/maps/workhub.map (-> Misc/vq_pak/maps/workhub.bsp).

    uv run --with pillow --with numpy --with scipy python tools/utw_art/build_lobby.py [--out tests/maps/workhub.map] [--compile]

The hub is a carved blue-ice quarry pit. Players spawn on the south rim overlook (z 480) and look north across the pit at the
docked Santa mech (west gantry), the staging deck (z 0) with the three Christmas-Tree Sleigh Drills (Easy, Medium, Hard) on its
east flank, and, across a bridged chasm, the Boss Launch Bay in front of a cyclopean Agartha gate. The Akira Workshop Lift
(func_door "akira_lift", toggled by two func_buttons) carries players from the rim to the deck; a switchback stair on the east
side is the backup. Every trigger is a trigger_changelevel whose "map" is a name the engine reserves (Quake/sv_hub.c):
drill_easy, drill_medium, drill_hard, titan. The Santa mech is an info_notnull "hub_santa_mech" the engine turns into a static
model (progs/hub/santa_mech.mdl, tools/utw_art/build_hub_mech.py).

--compile builds a texture wad (lobby_textures.py) next to the stock-texture wad (tests/maps/pak-textures-to-wad.py), then runs
ericw-tools qbsp -bsp2, vis -fast and light -bounce 1 -extra (2.0 alpha, tools/giant/ericw-tools.nix; set ERICW to its bin dir) and
copies workhub.bsp (and .lit) to --bsp-out (default Misc/vq_pak/maps). GENERATED: do not hand-edit the .map.
"""
import argparse
import math
import os
import re
import subprocess
import sys
import time
from pathlib import Path

import numpy as np
from scipy.spatial import ConvexHull

REPO = Path(__file__).resolve().parents[2]
THIS = Path(__file__).resolve().parent


# ---------------------------------------------------------------- brush helpers
def fmt(p):
    return "( %.3f %.3f %.3f )" % tuple(float(v) for v in p)


def face(a, b, c, tex, sx=1.0, sy=1.0, ox=0, oy=0):
    return "%s %s %s %s %g %g 0 %g %g" % (fmt(a), fmt(b), fmt(c), tex, ox, oy, sx, sy)


def box(x0, y0, z0, x1, y1, z1, tex, faces=None, scale=1.0):
    """Axis-aligned brush. faces: {'xn','xp','yn','yp','zn','zp': (tex, sx, sy[, ox, oy])} overrides one side."""
    f = faces or {}
    SIZE = {"u_window": (64, 64), "u_wreath": (64, 64), "u_lamp": (64, 64), "u_banner": (64, 128), "u_aglow": (64, 64), "u_star": (64, 64),
            "u_garland": (128, 64)}
    SIZE.update({"u_pad_" + n: (64, 64) for n in ("easy", "med", "hard", "titan")})
    SIZE.update({"u_s_" + n: (256, 64) for n in ("easy", "med", "hard", "titan", "lift")})

    def t(k):
        v = f.get(k)
        name = v[0] if v else tex
        if k[0] in "xy" and name == "u_bulbs":  # bulbs keep their size, aligned to the strip's top
            return (name, 1, 1, 0, z1)
        if v is None:
            return (tex, scale, scale, 0, 0)
        if len(v) > 1 and v[1] == "fit" and k == "zp":  # a floor pad: one copy across the top, s = +x, t = -y
            tw, th = SIZE[name]
            sx, sy = (x1 - x0) / tw, (y1 - y0) / th
            return (name, sx, sy, -x0 / sx, y1 / sy)
        if len(v) > 1 and v[1] == "fit":  # one copy of the texture across the face, upright, not mirrored
            tw, th = SIZE[name]
            wd = (x1 - x0) if k[0] == "y" else (y1 - y0)
            ht = z1 - z0
            sx, sy = wd / tw, ht / th
            lo = x0 if k[0] == "y" else y0
            hi = x1 if k[0] == "y" else y1
            if k in ("yn", "xp"):
                return (name, sx, sy, -lo / sx, z1 / sy)
            return (name, -sx, sy, hi / sx, z1 / sy)  # yp and xn read mirrored under Quake's axes
        v = tuple(v) + (0, 0)
        return (v[0], v[1], v[2], v[3], v[4])
    pl = [
        ((x0, 0, 0), (x0, 1, 0), (x0, 0, 1), t("xn")),
        ((x1, 0, 0), (x1, 0, 1), (x1, 1, 0), t("xp")),
        ((0, y0, 0), (0, y0, 1), (1, y0, 0), t("yn")),
        ((0, y1, 0), (1, y1, 0), (0, y1, 1), t("yp")),
        ((0, 0, z0), (1, 0, z0), (0, 1, z0), t("zn")),
        ((0, 0, z1), (0, 1, z1), (1, 0, z1), t("zp")),
    ]
    return "{\n" + "\n".join(face(a, b, c, *tx) for a, b, c, tx in pl) + "\n}"


def hull(points, tex, top=None, scale=1.0, side_tex=None):
    """Convex brush through the points (planes merged per face)."""
    pts = np.array(points, dtype=float)
    h = ConvexHull(pts)
    seen = {}
    for simplex, eq in zip(h.simplices, h.equations):
        key = tuple(np.round(eq, 3))
        if key in seen:
            continue
        a, b, c = pts[simplex]
        n = np.cross(a - b, c - b)
        if np.dot(n, eq[:3]) < 0:
            b, c = c, b
        seen[key] = (a, b, c, eq[:3])
    lines = []
    for a, b, c, n in seen.values():
        tx = top if (top and n[2] > 0.7) else tex
        lines.append(face(a, b, c, tx, scale, scale))
    return "{\n" + "\n".join(lines) + "\n}"


class Frame:
    """Orthonormal frame: u along the axis (heading phi about z, pitch theta), v across, w up."""

    def __init__(self, origin, phi_deg, theta_deg=0.0):
        p, t = math.radians(phi_deg), math.radians(theta_deg)
        self.o = np.array(origin, dtype=float)
        self.u = np.array([math.cos(p) * math.cos(t), math.sin(p) * math.cos(t), math.sin(t)])
        self.v = np.array([-math.sin(p), math.cos(p), 0.0])
        # u x v points up for any heading and pitch
        self.w = np.cross(self.u, self.v)
        if self.w[2] < 0:
            self.w = -self.w

    def pt(self, a, b, c):
        return self.o + self.u * a + self.v * b + self.w * c

    def obox(self, a0, a1, b0, b1, c0, c1, tex, top=None, scale=1.0):
        pts = [self.pt(a, b, c) for a in (a0, a1) for b in (b0, b1) for c in (c0, c1)]
        return hull(pts, tex, top, scale)

    def prism(self, a0, a1, bc_poly, tex, top=None, scale=1.0):
        pts = [self.pt(a, b, c) for a in (a0, a1) for b, c in bc_poly]
        return hull(pts, tex, top, scale)


def cyl(center, axis_phi, axis_theta, radius, length, sides, tex, scale=1.0, spin=0.0):
    fr = Frame(center, axis_phi, axis_theta)
    pts = []
    for s in (-length / 2, length / 2):
        for k in range(sides):
            a = spin + 2 * math.pi * k / sides
            pts.append(fr.pt(s, math.cos(a) * radius, math.sin(a) * radius))
    return hull(pts, tex, None, scale)


def seg(p0, p1, th, tex, scale=1.0):
    """A thin square-section bar from p0 to p1 (strings of bulbs, cables)."""
    p0, p1 = np.array(p0, float), np.array(p1, float)
    d = p1 - p0
    L = np.linalg.norm(d)
    d /= L
    up = np.array([0, 0, 1.0])
    side = np.cross(d, up)
    if np.linalg.norm(side) < 1e-6:
        side = np.array([1.0, 0, 0])
    side /= np.linalg.norm(side)
    nrm = np.cross(side, d)
    pts = [p + side * sx * th / 2 + nrm * sz * th / 2 for p in (p0, p1) for sx in (-1, 1) for sz in (-1, 1)]
    return hull(pts, tex, None, scale)


HEADER = """// The coop hub ("Workshop Hub"): a blue-ice quarry pit with portals. Stock entities only; the portals are trigger_changelevel
// volumes whose "map" is a name the engine reserves (Quake/sv_hub.c): drill_easy, drill_medium, drill_hard, titan.
// GENERATED by tools/utw_art/build_lobby.py. Do not hand-edit: change the script.
// Build: ERICW=<ericw-tools 2.0 bin> uv run --with pillow --with numpy --with scipy python tools/utw_art/build_lobby.py --compile
"""


# ---------------------------------------------------------------- the map
WARM, CYAN, VIOLET = "1.0 0.745 0.431", "0.392 0.725 1.0", "0.549 0.431 1.0"
RED, GREEN = "1.0 0.3 0.25", "0.4 1.0 0.5"

# the shell: a sealed ice cavern
SX0, SX1, SY0, SY1, SZ0, SZ1 = -1408, 1408, -1280, 1792, -320, 1280
RIM_Z = 480            # the south rim overlook
LIFT = (-144, 144, -720, -432)  # x0, x1, y0, y1 of the Akira lift platform
# the bays on the east flank (y centres) and what they launch
BAYS = [("easy", "drill_easy", 60, "u_s_easy", "0.5 1.0 0.8"), ("med", "drill_medium", 360, "u_s_med", "1.0 0.8 0.35"),
        ("hard", "drill_hard", 660, "u_s_hard", "1.0 0.3 0.2")]
# the carved pit wall: the inner face x at grid points (y edge, z level), mirrored for the east wall
Y_EDGES = [-1280, -1024, -720, -432, -70, 190, 230, 490, 530, 790, 1100, 1450, 1792]
Z_EDGES = [-320, 0, 480, 900, 1280]
X_BASE = [930, 1010, 1090, 1200, 1330]
X_JIT = [20, 25, 35, 45, 30]
ALCOVE_X = 1230        # the bore alcove behind each drill bay (east wall, z -320..480)
ALCOVES = [(-70, 190), (230, 490), (530, 790)]


class Map:
    def __init__(self):
        self.B, self.L, self.E = [], [], []
        self.rng = np.random.default_rng(2112)

    def box(self, *a, **k):
        self.B.append(box(*a, **k))

    def hull(self, pts, tex, **k):
        self.B.append(hull(pts, tex, **k))

    def seg(self, a, b, th, tex):
        self.B.append(seg(a, b, th, tex))

    def light(self, x, y, z, val, color=None):
        assert SX0 < x < SX1 and SY0 < y < SY1 and SZ0 < z < SZ1, (x, y, z)  # a light in the void would leak the map
        s = '{\n"classname" "light"\n"origin" "%d %d %d"\n"light" "%d"\n' % (round(x), round(y), round(z), val)
        if color:
            s += '"_color" "%s"\n' % color
        self.L.append(s + "}")

    def ent(self, cls, keys, brushes=()):
        kv = "".join('"%s" "%s"\n' % kv for kv in [("classname", cls)] + list(keys.items()))
        self.E.append("{\n" + kv + "\n".join(brushes) + ("\n" if brushes else "") + "}")


def grid(side, rng):
    """X[iy][iz]: the inner face of the west (-1) or east (+1) pit wall, all positive magnitudes."""
    g = [[X_BASE[k] + int(rng.integers(-X_JIT[k], X_JIT[k] + 1)) for k in range(len(Z_EDGES))] for _ in Y_EDGES]
    return g


class Walls:
    def __init__(self, rng):
        self.g = {-1: grid(-1, rng), 1: grid(1, rng)}

    def xin(self, side, y, z):
        """Inner wall x (signed) at (y, z), bilinear on the grid."""
        iy = max(0, min(len(Y_EDGES) - 2, int(np.searchsorted(Y_EDGES, y, side="right")) - 1))
        iz = max(0, min(len(Z_EDGES) - 2, int(np.searchsorted(Z_EDGES, z, side="right")) - 1))
        ty = (y - Y_EDGES[iy]) / (Y_EDGES[iy + 1] - Y_EDGES[iy])
        tz = (z - Z_EDGES[iz]) / (Z_EDGES[iz + 1] - Z_EDGES[iz])
        g = self.g[side]
        v = (g[iy][iz] * (1 - ty) * (1 - tz) + g[iy + 1][iz] * ty * (1 - tz) + g[iy][iz + 1] * (1 - ty) * tz + g[iy + 1][iz + 1] * ty * tz)
        return side * v


def shell(m):
    T = 64
    m.box(SX0 - T, SY0 - T, SZ0 - 64 - T, SX1 + T, SY1 + T, SZ0 - 64, "u_icefloor", scale=2)  # the abyss floor (below -384)
    m.box(SX0 - T, SY0 - T, SZ1, SX1 + T, SY1 + T, SZ1 + T, "u_icecliff", scale=3)
    m.box(SX0 - T, SY0 - T, SZ0 - 64, SX0, SY1 + T, SZ1, "u_icecliff", scale=3)
    m.box(SX1, SY0 - T, SZ0 - 64, SX1 + T, SY1 + T, SZ1, "u_icecliff", scale=3)
    m.box(SX0, SY0 - T, SZ0 - 64, SX1, SY0, SZ1, "u_icecliff", scale=3)
    m.box(SX0, SY1, SZ0 - 64, SX1, SY1 + T, SZ1, "u_icecliff", scale=3)
    # the pit floor proper: dark snow-dusted rock, a little above the shell floor
    m.box(SX0, SY0, SZ0 - 64, SX1, SY1, SZ0, "u_icefloor", scale=2)


def cliffs(m, W):
    """Faceted glacier walls: one hull per (y panel, z tier), sharing corner values, so the surface is continuous."""
    for side in (-1, 1):
        for iy in range(len(Y_EDGES) - 1):
            ya, yb = Y_EDGES[iy], Y_EDGES[iy + 1]
            for iz in range(len(Z_EDGES) - 1):
                z0, z1 = Z_EDGES[iz], Z_EDGES[iz + 1]
                alcove = side == 1 and iz <= 1 and (ya, yb) in ALCOVES
                xs = lambda jy, jz: side * (ALCOVE_X if alcove else W.g[side][jy][jz])
                xo = side * 1440
                pts = []
                for y, jy in ((ya, iy), (yb, iy + 1)):
                    for z, jz in ((z0, iz), (z1, iz + 1)):
                        pts += [(xo, y, z), (xs(jy, jz), y, z)]
                m.hull(pts, "u_icecliff", scale=2)


def icicles(m):
    r = m.rng
    for k in range(70):
        x, y = r.uniform(-1250, 1250), r.uniform(-1150, 1700)
        ln, rad = r.uniform(80, 260), r.uniform(18, 46)
        pts = [(x + rad * math.cos(a), y + rad * math.sin(a), SZ1 + 6) for a in np.arange(5) * 2 * math.pi / 5 + r.uniform(0, 1)]
        pts.append((x + r.uniform(-8, 8), y + r.uniform(-8, 8), SZ1 - ln))
        m.hull(pts, "u_icecliff", scale=1)


def lantern(m, x, y, z0, h=90, val=320):
    m.box(x - 5, y - 5, z0, x + 5, y + 5, z0 + h, "u_iron")
    m.box(x - 11, y - 11, z0 + h, x + 11, y + 11, z0 + h + 22, "u_lamp", scale=1)
    m.box(x - 14, y - 14, z0 + h + 22, x + 14, y + 14, z0 + h + 28, "u_brass")
    m.light(x, y, z0 + h + 40, val, WARM)  # above the lens: a light inside the lamp brush cannot be nudged out of solid


def rail(m, x0, y0, x1, y1, z0, h=40, tex="u_garland", post=True):
    """A garland-draped rail along an axis-aligned run, with posts at the ends."""
    m.box(x0, y0, z0 + h - 8, x1, y1, z0 + h, "u_timber")
    m.box(x0, y0, z0 + 8, x1, y1, z0 + h - 8, tex, scale=1)


def rim(m, W):
    # the south block: ice below, a snowy ledge and the timber overlook deck on top
    m.box(-1440, -1344, SZ0 - 64, 1440, -720, RIM_Z - 8, "u_icecliff", scale=2)
    for a in ((-1440, -1344, -480, -720), (480, -1344, 1440, -720), (-480, -1344, 480, -1120)):
        m.box(a[0], a[1], RIM_Z - 8, a[2], a[3], RIM_Z, "u_icefloor", scale=2)
    m.box(-480, -1120, RIM_Z - 8, 480, -720, RIM_Z, "u_timber", scale=1)
    # timber planking pattern strips and a candy/brass lip along the edge
    for x0, x1 in ((-480, -152), (200, 480)):
        m.box(x0, -740, RIM_Z - 90, x1, -720, RIM_Z, "u_timber")
        m.box(x0, -744, RIM_Z - 8, x1, -740, RIM_Z + 8, "u_candy")
        rail(m, x0, -736, x1, -728, RIM_Z + 8, h=44)
        for x in np.linspace(x0 + 24, x1 - 24, 5):
            lantern(m, x, -732, RIM_Z + 8, h=70, val=280)
    # clip fences: everything on the rim edge except the lift and the stair
    for x0, x1 in ((-1440, -152), (200, 692), (820, 1440)):
        m.box(x0, -744, RIM_Z, x1, -720, RIM_Z + 200, "clip")
    # the stair head: iron arch and lamps
    for x in (686, 826):
        m.box(x - 6, -722, RIM_Z, x + 6, -706, RIM_Z + 110, "u_iron")
    m.box(680, -724, RIM_Z + 100, 832, -704, RIM_Z + 118, "u_candy")
    # the back of the overlook: timber windbreak, banners and a cabin on the snow
    m.box(-480, -1130, RIM_Z, 480, -1116, RIM_Z + 140, "u_timber")
    for x in (-420, -250, -80, 90, 260, 400):
        m.box(x - 32, -1116, RIM_Z + 12, x + 32, -1110, RIM_Z + 124, "u_banner", faces={"yp": ("u_banner", "fit")})
    for x in (-340, 340):
        m.box(x - 30, -1128, RIM_Z + 50, x + 30, -1116, RIM_Z + 110, "u_window", faces={"yp": ("u_window", "fit")})
    m.light(0, -1050, RIM_Z + 120, 420, WARM)
    m.light(-300, -900, RIM_Z + 140, 360, WARM)
    m.light(300, -900, RIM_Z + 140, 360, WARM)
    m.light(0, -760, RIM_Z + 160, 300, WARM)
    # buttresses of faceted ice below the rim so its face is not a flat wall
    for x in range(-1200, 1300, 220):
        r = m.rng
        w = r.uniform(70, 110)
        d = r.uniform(30, 90)
        pts = [(x - w, -720, SZ0), (x + w, -720, SZ0), (x - w * .5, -720 + d, SZ0 + 120), (x + w * .5, -720 + d, SZ0 + 120),
               (x - w * .6, -720, RIM_Z - 8), (x + w * .6, -720, RIM_Z - 8)]
        if abs(x) < 400 or 600 < x < 900:
            continue
        m.hull(pts, "u_icecliff", scale=1)
    # sign over the way down, facing the spawn
    m.box(-150, -1140, RIM_Z + 150, 150, -1126, RIM_Z + 150 + 75, "u_iron", faces={"yp": ("u_s_lift", "fit")})


def lift(m):
    x0, x1, y0, y1 = LIFT
    # the Akira Workshop Lift: platform top flush with the rim (z 480) at rest, flush with the deck (z 0) lowered.
    # The pushed entity is the platform with its fascia, corner posts and wreath rails; lip makes the travel exactly 480.
    br = []
    z_min, z_max = 440, 566
    br.append(box(x0, y0, 448, x1, y1, 480, "u_deck", faces={"zp": ("u_deck", 1, 1), "zn": ("u_iron", 1, 1)}, scale=1))
    for a, b, c, d in ((x0 - 6, y0, x0, y1), (x1, y0, x1 + 6, y1)):  # candy fascia down both sides
        br.append(box(a, b, 440, c, d, 480, "u_candy", scale=1))
    br.append(box(x0, y1 - 4, 440, x1, y1, 480, "u_candy", scale=1))
    br.append(box(x0 - 6, y0, 436, x1 + 6, y1 + 4, 440, "u_brass"))
    for sx, (a, b) in ((-1, (x0 - 6, x0 + 6)), (1, (x1 - 6, x1 + 6))):
        for yy in (y0 + 6, y1 - 18):  # corner posts, candy striped with a brass cap
            br.append(box(a, yy, 480, b, yy + 12, 560, "u_candy", scale=1))
            br.append(box(a - 2, yy - 2, 560, b + 2, yy + 14, z_max, "u_brass"))
        br.append(box(a, y0 + 18, 540, b, y1 - 18, 552, "u_timber"))
        br.append(box(a, y0 + 18, 500, b, y1 - 18, 508, "u_timber"))
        # garland panel and wreath between the posts
        face_ = "xp" if sx > 0 else "xn"
        br.append(box(a, y0 + 18, 508, b, y1 - 18, 540, "u_garland", scale=1))
        br.append(box(a, (y0 + y1) / 2 - 30, 482, b, (y0 + y1) / 2 + 30, 536, "u_timber", faces={face_: ("u_wreath", "fit")}))
    assert br
    height = z_max - 436
    lip = height - 480
    m.ent("func_door", {"targetname": "akira_lift", "spawnflags": "32", "angle": "-2", "speed": "96", "sounds": "2", "lip": str(lip),
                        "wait": "-1"}, br)
    m.lift_lip = lip
    # the fixed structure: four iron guide columns (x +-160) from the pit floor to z 800, an overhead hoist beam, pipes
    for sx in (-1, 1):
        for ya, yb in ((-708, -692), (-464, -448)):
            a, b = (152, 172) if sx > 0 else (-172, -152)
            m.box(a, ya, SZ0, b, ya + 16, 800, "u_iron", scale=1)  # slim guide rails: the spawn must see over them
            m.box(a - 4, ya - 4, 780, b + 4, ya + 20, 800, "u_brass")
        # vertical pipes plunging into the pit beside the shaft: red west, green east
        pt = "u_pipe_g" if sx > 0 else "u_pipe_r"
        m.B.append(cyl((sx * 300, -596, 420), 0, 90, 20, 1480, 10, pt, spin=0.2))
        m.B.append(cyl((sx * 346, -596, 420), 0, 90, 12, 1480, 8, "u_pipe_g" if sx < 0 else "u_pipe_r", spin=0.2))
        for zc in range(-200, 1100, 260):
            m.B.append(cyl((sx * 300, -596, zc), 0, 90, 27, 20, 10, "u_brass", spin=0.2))
    m.box(-172, -708, 790, 172, -692, 806, "u_iron")  # a slim cross-tie at the top of the guide rails
    m.box(-172, -464, 790, 172, -448, 806, "u_iron")
    m.box(-80, -708, 806, 80, -692, 806 + 40, "u_iron", faces={"yn": ("u_s_lift", "fit")})
    m.light(0, -576, 700, 600, WARM)
    m.light(0, -576, 300, 500, WARM)
    m.light(0, -576, -100, 500, CYAN)
    # the north clip: stops a player riding at the top from stepping off into the pit (far above the lowered deck)
    m.box(x0, y1, 440, x1, y1 + 12, 640, "clip")
    # consoles: amber-faced buttons, pressed by touch; both toggle the lift
    for name, (bx0, by0, bz0), ang, extra in (("rim", (160, -740, 480), "90", {"delay": "1.0"}), ("deck", (160, -448, 0), "270", {})):
        b = box(bx0, by0, bz0, bx0 + 32, by0 + 32, bz0 + 48, "u_iron", faces={"xn": ("u_lamp", "fit"), "zp": ("u_lamp", "fit"),
                                                                              "yn" if name == "rim" else "yp": ("u_lamp", "fit")})
        keys = {"target": "akira_lift", "wait": "2", "health": "0", "angle": ang}
        keys.update(extra)
        m.ent("func_button", keys, [b])
    # the plinth the rim console stands on (the rim does not reach it) and the deck console's post
    m.box(152, -716, 440, 200, -708, 528, "u_iron")
    m.light(176, -760, 560, 160, WARM)
    m.light(176, -400, 80, 160, WARM)


def deck(m):
    # the staging deck, its annex and the docks, slabs with iron sides; trestle legs along the edges
    def slab(x0, y0, x1, y1, top=0):
        m.box(x0, y0, top - 64, x1, y1, top, "u_iron", faces={"zp": ("u_deck", 1, 1)})
    slab(-760, -432, 760, 860)
    slab(520, -720, 840, -432)        # the annex under the stair
    slab(760, -70, 1240, 790)         # the east flank and the drill alcoves
    slab(-980, -200, -760, 360)       # the mech dock
    for x in range(-720, 760, 240):
        for y in (-424, 852):
            m.box(x - 14, y - 6, SZ0, x + 14, y + 6, -64, "u_timber")
    for y in range(-360, 860, 240):
        m.box(-768, y - 14, SZ0, -752, y + 14, -64, "u_timber") if not (-200 <= y <= 360) else None
    for x in (-700, -420, 420, 700):
        m.seg((x, -432, -64), (x + 120, -432, SZ0 + 40), 18, "u_timber")
        m.seg((x, 860, -64), (x + 120, 860, SZ0 + 40), 18, "u_timber")
    # parapets (hazard stripe) along the edges, with the gaps the lift, the bridge and the docks need
    HZ = 30
    for x0, x1 in ((-760, -148), (148, 520)):
        m.box(x0, -438, 0, x1, -432, HZ, "u_hazard")
    for x0, x1 in ((-760, -120), (120, 760)):
        m.box(x0, 854, 0, x1, 860, HZ, "u_hazard")
    for y0, y1 in ((-432, -200), (360, 860)):
        m.box(-766, y0, 0, -760, y1, HZ, "u_hazard")
    m.box(760, -432, 0, 766, -70, HZ, "u_hazard")
    m.box(840, -720, 0, 846, -432, HZ, "u_hazard")
    # lanterns along the south and north edges, and the floodlights of the deck
    for x in (-700, -520, -340, 340, 480):
        lantern(m, x, -420, 0)
    for x in (-700, -520, -340, 340, 520, 700):
        lantern(m, x, 846, 0)
    for x, y in ((-300, -200), (-300, 200), (-300, 600), (200, -200), (0, 300), (-100, 760), (500, -560), (680, -250)):
        m.light(x, y, 260, 520, WARM)
    # the east and west pit rims of the deck, banners on trestle masts
    for y in (-300, 840):
        m.box(-752, y - 5, 0, -744, y + 5, 230, "u_iron")
        m.box(-760, y - 40, 150, -752, y + 40, 230, "u_banner", faces={"xp": ("u_banner", "fit")})


def stair(m):
    """The cliffside backup stair: 15 treads down from the rim (x 692..820, going north), a landing at z 240, 14 treads back south
    (x 560..688) to the annex at z 0. 16 high, 32 deep, each tread a thin timber slab on iron stringers and trestles."""
    xa0, xa1, xb0, xb1 = 692, 820, 560, 688
    for i in range(15):
        y0 = -720 + 32 * i
        top = RIM_Z - 16 * (i + 1)
        m.box(xa0, y0, top - 8, xa1, y0 + 32, top, "u_timber", faces={"zp": ("u_deck", 1, 1)})
    m.box(xa0 - 8, -720, 224, xa0, -240, 472, "u_iron") if False else None
    for sx in (xa0 - 6, xa1):
        m.hull([(sx, -720, RIM_Z - 8), (sx + 6, -720, RIM_Z - 8), (sx, -240, 232), (sx + 6, -240, 232), (sx, -720, RIM_Z - 40),
                (sx + 6, -720, RIM_Z - 40), (sx, -240, 200), (sx + 6, -240, 200)], "u_iron")
        for y in (-640, -480, -320):
            top = RIM_Z - 16 * ((y + 720) // 32 + 1)
            m.box(sx, y - 4, 0, sx + 6, y + 4, top - 8, "u_timber")
        for y in (-720 + 16, -240 - 16):
            top = RIM_Z - 16 * ((y + 720) // 32 + 1)
            lantern(m, sx + 3, y, top, h=60, val=240)
    m.box(xa0 - 12, -240, 232, xb1 + 12 if False else xa1 + 6, -96, 240, "u_timber", faces={"zp": ("u_deck", 1, 1)})
    m.box(xb0 - 6, -240, 232, xa0, -96, 240, "u_timber", faces={"zp": ("u_deck", 1, 1)})
    m.box(xb0 - 6, -240, 220, xa1 + 6, -96, 232, "u_iron")
    for x in (xb0 - 6, xa1):
        m.box(x, -104, 0, x + 6, -96, 232, "u_iron")
    for j in range(14):
        y1 = -240 - 32 * j
        top = 224 - 16 * j
        m.box(xb0, y1 - 32, top - 8, xb1, y1, top, "u_timber", faces={"zp": ("u_deck", 1, 1)})
    for sx in (xb0 - 6, xb1):
        m.hull([(sx, -240, 232), (sx + 6, -240, 232), (sx, -688, 8), (sx + 6, -688, 8), (sx, -240, 200), (sx + 6, -240, 200),
                (sx, -688, 0), (sx + 6, -688, 0)], "u_iron")
    # landing rails with garland
    rail(m, xb0 - 6, -100, xa1 + 6, -96, 240, h=44)
    rail(m, xb0 - 6, -240, xb0, -96, 240, h=44)
    rail(m, xa1, -240, xa1 + 6, -96, 240, h=44)
    for k in range(6):
        m.box(xa1 - 6 - (k % 2) * 60, -230 + k * 20, 240, xa1 - 0, -222 + k * 20, 242, "u_timber") if False else None
    m.light(756, -160, 330, 300, WARM)
    m.light(756, -560, 520, 300, WARM)
    m.light(624, -500, 120, 260, WARM)
    m.box(xb0 - 6, -720, 0, xb1 + 12, -716, 8, "u_hazard")  # foot of the stair


def mech_dock(m):
    # the maintenance gantry around the Santa mech: iron columns, timber back wall, roof frame, floodlights and banners
    x0, x1, y0, y1 = -980, -440, -200, 360
    m.box(x0, y0, 0, x0 + 24, y1, 500, "u_timber", scale=1)           # back wall (west)
    for y in (y0, y1 - 24):
        m.box(x0, y, 0, x1, y + 24, 8, "u_hazard")
    for cx, cy in ((x1 - 24, y0), (x1 - 24, y1 - 24), (x0 + 24, y0), (x0 + 24, y1 - 24), (-720 - 12, y0), (-720 - 12, y1 - 24)):
        m.box(cx, cy, 0, cx + 24, cy + 24, 470, "u_iron")
        m.box(cx - 4, cy - 4, 470, cx + 28, cy + 28, 482, "u_brass")
    for z in (230, 462):  # beams around the frame, front side (south, east) and across
        m.box(x0, y0, z, x1, y0 + 24, z + 16, "u_iron")
        m.box(x0, y1 - 24, z, x1, y1, z + 16, "u_iron")
        m.box(x1 - 24, y0, z, x1, y1, z + 16, "u_iron")
    for x in range(-940, -440, 120):  # roof frame
        m.box(x, y0, 470, x + 16, y1, 486, "u_timber")
    # diagonal bracing on the back wall, hazard striped
    m.seg((x0 + 24, y0 + 10, 20), (x0 + 24, y0 + 200, 440), 16, "u_hazard")
    m.seg((x0 + 24, y1 - 10, 20), (x0 + 24, y1 - 200, 440), 16, "u_hazard")
    # snowflake banners on the back wall and the front columns
    for y in (y0 + 100, 80, y1 - 100):
        m.box(x0 + 24, y - 40, 120, x0 + 30, y + 40, 120 + 160, "u_banner", faces={"xp": ("u_banner", "fit")})
    for cy in (y0 - 6, y1):
        m.box(x1 - 40, cy, 280, x1 - 8, cy + 6, 280 + 64, "u_banner", faces={"yn" if cy < 0 else "yp": ("u_banner", "fit")})
    # a catwalk on the north side, over the dock, with garland rail
    m.box(x0 + 24, y1 - 90, 236, x1 - 24, y1 - 24, 244, "u_timber", faces={"zp": ("u_deck", 1, 1)})
    rail(m, x0 + 24, y1 - 94, x1 - 24, y1 - 90, 244, h=44)
    # floodlights on the roof frame: housings (amber lens) and warm light on the mech
    for x, y in ((-900, -150), (-900, 310), (-700, -170), (-700, 340), (-520, -150), (-520, 310), (-600, 80)):
        m.box(x - 18, y - 18, 440, x + 18, y + 18, 470, "u_lamp", scale=1)
        m.light(x, y, 430, 700, WARM)
    m.light(-720, 80, 200, 600, WARM)
    m.light(-640, 80, 340, 500, "1.0 0.9 0.7")
    # the mech itself: info_notnull the engine replaces with progs/hub/santa_mech.mdl (angle -25: facing the deck)
    m.ent("info_notnull", {"targetname": "hub_santa_mech", "origin": "-720 80 0", "angle": "-25"})
    # the sign on the dock edge
    m.box(-980, y0 - 6, 500, -440, y0 + 6, 530, "u_candy")


def bays(m):
    for name, mp, cy, sign, col in BAYS:
        k = ("easy", "med", "hard").index(name)
        R = (88, 100, 112)[k]
        tiers = (3, 4, 4)[k]
        # boarding pad: the visible pad IS the trigger footprint
        px0, px1, py0, py1 = 232, 368, cy - 88, cy + 88
        m.box(px0, py0, 0, px1, py1, 8, "u_deck", faces={"zp": ("u_pad_" + name, "fit")})
        m.ent("trigger_changelevel", {"map": mp}, [box(px0, py0, 8, px1, py1, 120, "trigger")])
        # sleigh drill: skids, hull, cabin
        for sy in (-1, 1):
            yy = cy + sy * 104
            m.hull([(380, yy - 12, 0), (700, yy - 12, 0), (380, yy + 12, 0), (700, yy + 12, 0), (400, yy - 12, 26), (700, yy - 12, 26),
                    (400, yy + 12, 26), (700, yy + 12, 26), (352, yy - 12, 40), (352, yy + 12, 40)], "u_iron")
        m.box(396, cy - 110, 26, 720, cy + 110, 96, "u_sleigh", faces={"zp": ("u_sleigh", 1, 1)})
        for yy in (cy - 112, cy + 108):  # brass trim and rivet strip
            m.box(396, yy, 70, 720, yy + 4, 82, "u_brass")
        m.box(420, cy - 84, 96, 580, cy + 84, 176, "u_sleigh")
        m.box(414, cy - 90, 172, 586, cy + 90, 188, "u_candy")
        m.box(406, cy - 58, 112, 420, cy + 58, 166, "u_window", faces={"xn": ("u_window", "fit")})
        m.box(420, cy - 90, 116, 580, cy - 84, 160, "u_window", faces={"yn": ("u_window", "fit")})
        m.box(420, cy + 84, 116, 580, cy + 90, 160, "u_window", faces={"yp": ("u_window", "fit")})
        m.box(396, cy - 28, 36, 400, cy + 28, 92, "u_wreath", faces={"xn": ("u_wreath", "fit")}) if False else None
        m.box(392, cy - 28, 40, 396, cy + 28, 92, "u_sleigh", faces={"xn": ("u_wreath", "fit")})
        # side pipes, red and green, running along the hull
        m.B.append(cyl((560, cy - 118, 70), 0, 0, 10, 300, 8, "u_pipe_r", spin=.2))
        m.B.append(cyl((560, cy + 118, 70), 0, 0, 10, 300, 8, "u_pipe_g", spin=.2))
        # drive mount and the tiered Christmas-tree bit
        m.B.append(cyl((755, cy, 120), 0, 0, 40, 100, 8, "u_iron"))
        m.B.append(cyl((730, cy, 120), 0, 0, 52, 24, 8, "u_brass"))
        zc = 124
        x = 780
        for t in range(tiers):
            ra = R * (1 - 0.2 * t)
            rb = ra * 0.5
            L = 92
            pts = []
            for ang in np.arange(8) * math.pi / 4 + t * 0.2:
                pts.append((x, cy + ra * math.cos(ang), zc + ra * math.sin(ang)))
                pts.append((x + L, cy + rb * math.cos(ang), zc + rb * math.sin(ang)))
            m.hull(pts, "u_pine", scale=1)
            x += 72
        tip = x + 92 - 72 + 10
        m.hull([(tip + dx, cy + dy, zc + dz) for dx, dy, dz in ((0, 0, 0), (28, 0, 0), (14, 14, 0), (14, -14, 0), (14, 0, 14), (14, 0, -14))], "u_star", scale=1)
        m.light(tip + 10, cy, zc, 240, "1.0 0.9 0.5")
        if name == "hard":  # extra hazard bracing over the hull
            m.seg((400, cy - 110, 30), (600, cy + 110, 180), 14, "u_hazard")
            m.seg((400, cy + 110, 30), (600, cy - 110, 180), 14, "u_hazard")
            m.box(640, cy - 112, 96, 720, cy + 112, 112, "u_hazard")
        if name == "med":
            m.box(640, cy - 112, 96, 720, cy + 112, 106, "u_hazard")
        # the bore mouth: an iron arch over the alcove, with an amber lamp on each post
        for sy in (-1, 1):
            m.box(1000, cy + sy * 150 - 12, 0, 1024, cy + sy * 150 + 12, 330, "u_iron")
            lantern(m, 1012, cy + sy * 150 - sy * 22, 0, h=250, val=0) if False else None
        m.box(1000, cy - 162, 306, 1024, cy + 162, 330, "u_iron")
        m.box(1004, cy - 150, 298, 1020, cy + 150, 306, "u_hazard")
        m.light(1060, cy, 240, 380, "1.0 0.8 0.55")
        # gantry over the pad: two posts, a beam, and the sign (two copies so it reads from the rim and from the pad)
        for sy in (-1, 1):
            m.box(226, cy + sy * 100 - 12, 0, 250, cy + sy * 100 + 12, 290, "u_iron")
            m.box(220, cy + sy * 100 - 18, 290, 256, cy + sy * 100 + 18, 300, "u_brass")
        m.box(226, cy - 112, 270, 250, cy + 112, 296, "u_candy")
        m.box(236, cy - 140, 300, 250, cy + 140, 300 + 70, "u_iron", faces={"xn": (sign, "fit")})
        m.box(236, cy - 140 + 0, 300, 256, cy - 132, 330, "u_iron") if False else None
        m.box(250, cy - 150, 330, 506, cy - 136, 394, "u_iron", faces={"yn": (sign, "fit")})
        for xx in (270, 486):
            m.box(xx - 8, cy - 150, 0, xx + 8, cy - 136, 330, "u_iron")
        lantern(m, 300, cy - 140, 0, h=60, val=0) if False else None
        # glow of the bay: colour of its accent on the pad, warm in the cabin
        m.light((px0 + px1) / 2, cy, 90, 380, col)
        m.light(300, cy, 200, 380, WARM)
        m.light(560, cy, 150, 320, WARM)


def titan_bay(m):
    # Boss Launch Bay: heavy bolted gantry on the north centre of the deck, facing the bridge and the Agartha gate
    m.box(-160, 640, 0, 160, 840, 8, "u_deck", faces={"zp": ("u_pad_titan", "fit")})
    m.ent("trigger_changelevel", {"map": "titan"}, [box(-160, 640, 8, 160, 840, 120, "trigger")])
    for sx in (-1, 1):
        for yy in (644, 812):
            a, b = (sx * 200, sx * 232) if sx > 0 else (sx * 232, sx * 200)
            m.box(a - 4 * sx, yy - 4, 0, b + 4 * sx, yy + 28, 30, "u_iron")
            m.box(a, yy, 0, b, yy + 24, 440, "u_iron")
            for z in range(60, 440, 70):
                m.box(a - 3, yy - 3, z, a, yy + 27, z + 12, "u_brass")
                m.box(b, yy - 3, z, b + 3, yy + 27, z + 12, "u_brass")
        m.seg((sx * 216, 656, 20), (sx * 120, 656, 372), 14, "u_hazard")
    for y in (644, 812):
        m.box(-240, y, 372, 240, y + 24, 440, "u_iron")
        m.box(-240, y, 362, 240, y + 24, 372, "u_hazard")
    m.box(-240, 644, 428, 240, 836, 440, "u_iron")
    m.box(-150, 616, 446, 150, 632, 446 + 76, "u_iron", faces={"yn": ("u_s_titan", "fit")})
    m.box(-150, 844, 446, 150, 860, 446 + 76, "u_iron", faces={"yp": ("u_s_titan", "fit")}) if False else None
    for x in (-180, 180):
        m.box(x - 12, 628, 446, x + 12, 632, 446 + 60, "u_lamp", scale=1)
    m.light(0, 740, 120, 420, "0.7 0.55 1.0")
    m.light(0, 640, 380, 500, "1.0 0.85 0.6")
    m.light(0, 800, 330, 400, "0.6 0.5 1.0")


def chasm_and_gate(m):
    # bridge across the chasm (y 860..1180) and the far plateau under the Agartha monolith
    m.box(-112, 860, -24, 112, 1180, 0, "u_agartha", faces={"zp": ("u_deck", 1, 1)})
    for sx in (-1, 1):
        a, b = (sx * 104, sx * 112) if sx > 0 else (sx * 112, sx * 104)
        m.box(a, 860, 0, b, 1180, 36, "u_agartha")
        for y in range(880, 1180, 80):
            m.box(a - 3 * sx, y - 8, 0, b + 3 * sx, y + 8, 56, "u_agartha")
    for y in (950, 1090):
        m.box(-52, y - 20, SZ0, 52, y + 20, -24, "u_agartha", scale=2)
    m.box(-700, 1180, SZ0, 700, 1792, 0, "u_agartha", faces={"zp": ("u_deck", 2, 2)}, scale=2)
    m.box(-700, 1176, -12, 700, 1180, 0, "u_hazard")
    # the monolith archway: two stepped piers, a lintel, a dark back wall with the glowing sigil
    m.box(-400, 1300, 0, -190, 1500, 640, "u_agartha", scale=2)
    m.box(190, 1300, 0, 400, 1500, 640, "u_agartha", scale=2)
    m.box(-430, 1290, 600, 430, 1510, 720, "u_agartha", scale=2)
    m.box(-460, 1280, 700, 460, 1520, 760, "u_agartha", scale=2)
    for sx in (-1, 1):
        a, b = (sx * 380, sx * 430) if sx > 0 else (sx * 430, sx * 380)
        m.box(a, 1290, 0, b, 1510, 90, "u_agartha", scale=2)
    m.box(-200, 1500, 0, 200, 1560, 600, "u_agartha", scale=2)
    m.box(-150, 1496, 150, 150, 1500, 450, "u_aglow", faces={"yn": ("u_aglow", "fit")})
    m.box(-90, 1300, 600, 90, 1304, 690, "u_aglow", faces={"yn": ("u_aglow", "fit")})  # keystone sigil on the lintel front
    for sx in (-1, 1):  # glowing sigils down the piers' inner faces
        a = (sx * 190 - 4, sx * 190) if sx > 0 else (sx * 190, sx * 190 + 4)
        m.box(a[0], 1340, 200, a[1], 1460, 320, "u_aglow", faces={("xn" if sx > 0 else "xp"): ("u_aglow", "fit")}) if False else None
    # two massive stepped guardian reliefs, flanking the gate
    for sx in (-1, 1):
        for k, (w0, w1, z0, z1) in enumerate(((430, 700, 0, 170), (470, 660, 170, 320), (510, 620, 320, 430), (545, 585, 430, 520))):
            a, b = (sx * w0, sx * w1) if sx > 0 else (sx * w1, sx * w0)
            m.box(a, 1330 - k * 10, z0, b, 1500, z1, "u_agartha", scale=2)
        face_ = "xn" if sx > 0 else "xp"
        fx = sx * 470
        m.box(min(fx, fx + sx * 4), 1360, 190, max(fx, fx + sx * 4), 1440, 310, "u_aglow", faces={face_: ("u_aglow", "fit")}) if False else None
        m.box(sx * 560 - 20, 1318, 200, sx * 560 + 20, 1322, 300, "u_aglow", faces={"yn": ("u_aglow", "fit")})
    # braziers with violet fire at the plateau's front
    for x in (-420, -200, 200, 420):
        m.box(x - 14, 1220, 0, x + 14, 1248, 70, "u_agartha")
        m.box(x - 20, 1214, 70, x + 20, 1254, 84, "u_brass")
        m.box(x - 10, 1224, 84, x + 10, 1244, 112, "u_aglow", faces={"yn": ("u_aglow", "fit"), "zp": ("u_aglow", 1, 1)})
        m.light(x, 1234, 130, 360, VIOLET)
    m.light(0, 1400, 300, 900, VIOLET)
    m.light(0, 1250, 420, 800, "0.55 0.75 1.0")
    m.light(-500, 1350, 300, 500, VIOLET)
    m.light(500, 1350, 300, 500, VIOLET)
    m.light(0, 1050, 200, 400, "0.6 0.5 1.0")
    m.light(0, 1700, 200, 500, VIOLET)


def ledges(m, W):
    """Three tiers of warm-lit timber ledges with cabins, banners and garland along the east and west walls, braced into the ice."""
    for side in (-1, 1):
        for tier, ztop in enumerate((560, 800, 1040)):
            ys = [y for y in range(-960 + 150 * tier, 1700, 440) if SY0 + 250 < y < SY1 - 250]
            for yc in ys:
                xw = W.xin(side, yc, ztop)
                xf = xw - side * 160          # the front (pit-side) edge of the ledge
                lo, hi = sorted((xw + side * 30, xf))
                m.box(lo, yc - 220, ztop - 16, hi, yc + 220, ztop, "u_timber", scale=1)
                lo2, hi2 = sorted((xf - 6 * side, xf))
                m.box(lo2, yc - 220, ztop, hi2, yc + 220, ztop + 8, "u_timber")
                m.box(*sorted((xf, xf - side * 6))[:1], yc - 220, ztop + 8, *sorted((xf, xf - side * 6))[1:], yc + 220, ztop + 40, "u_garland", scale=1)
                for dy in (-200, 200):  # trestle braces into the wall and a vertical strut
                    xl = W.xin(side, yc + dy, ztop - 230)
                    m.seg((xf - side * 14, yc + dy, ztop - 16), (xl + side * 6, yc + dy, ztop - 240), 18, "u_timber")
                    m.seg((xf - side * 14, yc + dy, ztop - 16), (xf - side * 14, yc + dy, ztop - 150), 12, "u_timber")
                    lantern(m, xf - side * 12, yc + dy, ztop + 8, h=50, val=300)
                # the cabin, backed against the wall, with lit windows on its pit-side face
                cx_back, cx_front = xw + side * 20, xw - side * 130
                m.box(*sorted((cx_back, cx_front))[:1], yc - 110, ztop, *sorted((cx_back, cx_front))[1:], yc + 110, ztop + 150, "u_timber", scale=1)
                wf = "xp" if side < 0 else "xn"
                for wy in (yc - 62, yc + 62):
                    a, b = sorted((cx_front, cx_front + side * 5))
                    m.box(a, wy - 28, ztop + 60, b, wy + 28, ztop + 116, "u_window", faces={wf: ("u_window", "fit")})
                a, b = sorted((cx_front + side * 4, cx_front - side * 20))
                m.box(a, yc - 124, ztop + 150, b + 0, yc + 124, ztop + 168, "u_candy", scale=1)
                m.hull([(cx_back, yc - 122, ztop + 150), (cx_front - side * 20, yc - 122, ztop + 150), (cx_back, yc + 122, ztop + 150),
                        (cx_front - side * 20, yc + 122, ztop + 150), (cx_back, yc, ztop + 232), (cx_front - side * 20, yc, ztop + 232)], "u_timber")
                m.light(cx_front - side * 60, yc, ztop + 92, 330, WARM)
                m.light(cx_front - side * 40, yc - 150, ztop + 80, 220, WARM)
                # snowflake banner hanging from the ledge over the pit
                a, b = sorted((xf - side * 2, xf + side * 6))
                bf = "xp" if side > 0 else "xn"
                m.box(a, yc + 150, ztop - 150, b, yc + 214, ztop - 22, "u_banner", faces={("xn" if side > 0 else "xp"): ("u_banner", "fit")})
                m.box(a, yc - 214, ztop - 150, b, yc - 150, ztop - 22, "u_banner", faces={("xn" if side > 0 else "xp"): ("u_banner", "fit")})
    # the south and north ends: a window row each, so the cavern reads as lived in all round
    for yy, face_ in ((SY0 + 4, "yp"), (SY1 - 4, "yn")):
        for x in range(-900, 901, 300):
            for z in (760, 1000):
                m.box(x - 40, yy - 6 if face_ == "yn" else yy, z, x + 40, yy if face_ == "yn" else yy + 6, z + 60, "u_window", faces={face_: ("u_window", "fit")})
                if yy < 0:
                    m.light(x, yy + 60, z + 30, 260, WARM)


def lights(m):
    # cold glacier light on the ice, from the ceiling and out of the pit
    for z in (200, 640, 1060):
        for y in range(-1000, 1700, 360):
            m.light(-1000, y, z, 300, CYAN)
            m.light(1000, y, z, 300, CYAN)
    for x in range(-1000, 1100, 500):
        for y in range(-1000, 1700, 500):
            m.light(x, y, 1180, 320, CYAN)
    for x in range(-900, 1000, 450):
        for y in range(-900, 1700, 450):
            m.light(x, y, -200, 220, "0.3 0.55 1.0")


def entities(m):
    # the five starts on the rim, facing north, and the safety net under the pit
    m.ent("info_player_start", {"origin": "0 -960 %d" % (RIM_Z + 24), "angle": "90"})
    for x, y in ((-80, -1000), (80, -1000), (-80, -920), (80, -920)):
        m.ent("info_player_coop", {"origin": "%d %d %d" % (x, y, RIM_Z + 24), "angle": "90"})
    m.ent("info_teleport_destination", {"targetname": "rim_return", "origin": "0 -900 %d" % (RIM_Z + 24), "angle": "90"})
    m.ent("trigger_teleport", {"target": "rim_return"}, [box(-1400, -1270, -318, 1400, 1780, -250, "trigger")])


def build():
    m = Map()
    W = Walls(m.rng)
    shell(m)
    cliffs(m, W)
    icicles(m)
    rim(m, W)
    lift(m)
    deck(m)
    stair(m)
    mech_dock(m)
    bays(m)
    titan_bay(m)
    chasm_and_gate(m)
    ledges(m, W)
    lights(m)
    entities(m)
    head = ('{\n"classname" "worldspawn"\n"message" "Workshop Hub"\n"worldtype" "0"\n"wad" "hub.wad;lobby.wad"\n'
            '"_minlight" "14"\n"_dirt" "1"\n"_dirtdepth" "256"\n"_dirtgain" "1"\n')
    text = head + "\n".join(m.B) + "\n}\n" + "\n".join(m.E + m.L) + "\n"
    return text, m


def run(cmd, log):
    t = time.time()
    with open(log, "w") as f:
        subprocess.run(cmd, check=True, stdout=f, stderr=subprocess.STDOUT)
    return time.time() - t


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(REPO / "tests/maps/workhub.map"))
    ap.add_argument("--compile", action="store_true")
    ap.add_argument("--bsp-out", default=str(REPO / "Misc/vq_pak/maps"))
    ap.add_argument("--work", default="/tmp/utw-art/hub")
    ap.add_argument("--full-vis", action="store_true",
                    help="full vis (about an hour here: the cavern is one big open volume where nearly every leaf sees every other, so -fast loses nothing)")
    a = ap.parse_args()
    text, m = build()
    Path(a.out).write_text(HEADER + text)
    print("wrote %s: %d world brushes, %d entities, %d lights, lift lip %d" % (a.out, len(m.B), len(m.E), len(m.L), m.lift_lip))
    if not a.compile:
        return
    work = Path(a.work)
    work.mkdir(parents=True, exist_ok=True)
    pak = REPO / "run/id1/pak0.pak"
    subprocess.run([sys.executable, str(REPO / "tests/maps/pak-textures-to-wad.py"), str(pak), str(work / "hub.wad")], check=True)
    subprocess.run([sys.executable, str(THIS / "lobby_textures.py"), str(pak), str(work / "lobby.wad")], check=True)
    tools = os.environ.get("ERICW")
    q = lambda n: str(Path(tools) / n) if tools else n
    stem = work / Path(a.out).name
    if Path(a.out).resolve() != stem.resolve():
        stem.write_text(Path(a.out).read_text())
    bsp = stem.with_suffix(".bsp")
    times = {}
    times["qbsp"] = run([q("qbsp"), "-bsp2", "-threads", "4", "-wadpath", str(work), str(stem)], work / "qbsp.log")
    qlog = (work / "qbsp.log").read_text()
    if re.search(r"leak", qlog, re.I) and "Leak" in qlog or (work / (stem.stem + ".pts")).exists():
        sys.exit("LEAK in qbsp: see %s and %s.pts" % (work / "qbsp.log", stem.stem))
    times["vis"] = run([q("vis"), "-threads", "4"] + ([] if a.full_vis else ["-fast"]) + [str(bsp)], work / "vis.log")
    times["light"] = run([q("light"), "-threads", "4", "-bounce", "1", "-extra", str(bsp)], work / "light.log")
    Path(a.bsp_out).mkdir(parents=True, exist_ok=True)
    dest = Path(a.bsp_out) / "workhub.bsp"
    dest.write_bytes(bsp.read_bytes())
    lit = bsp.with_suffix(".lit")
    if lit.exists():
        (Path(a.bsp_out) / "workhub.lit").write_bytes(lit.read_bytes())
    print("bsp -> %s (%d bytes); qbsp %.0fs vis %.0fs light %.0fs" % (dest, dest.stat().st_size, times["qbsp"], times["vis"], times["light"]))


if __name__ == "__main__":
    main()
