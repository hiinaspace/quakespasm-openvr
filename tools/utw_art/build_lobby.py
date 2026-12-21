#!/usr/bin/env python3
"""Writes and compiles Workshop Hub v3 ("Grand Quarry, Baked Mech & Tiered Drills"):
tests/maps/workhub.map (-> Misc/vq_pak/maps/workhub.bsp + .lit).

    uv run --with pillow --with numpy --with scipy python tools/utw_art/build_lobby.py [--out tests/maps/workhub.map] [--compile]

Layout (exact engine contract with Quake/sv_hub.c):
  - Open sky shell: X in [-4200, 4200], Y in [-3000, 5200], Z in [-1200, 3800], sky "hub_aurora" (sky1 above rim Z=1800).
  - Act 1 — Classic cozy Santa's Workshop log cabin on the South Rim: X in [-540, 540], Y in [-2520, -1620], floor Z=+960.
  - Diagonal Akira Workshop Lift: func_wall "akira_lift" at X in [-200, 200], Y in [-1920, -1680], top flush Z=+960.
      info_notnull "akira_lift_top" at (0, -1800, 960), "akira_lift_bot" at (0, -360, 0) (delta = 0, +1440, -960).
      Onboard glowing console inside akira_lift + info_notnull "akira_lift_onboard" at (166, -1800, 996).
      Two recall func_buttons targeting "akira_lift" at cabin (204..236, -1968..-1936, 960..1012) and deck (212..244, -232..-200, 0..52).
  - Backup east cliffside stair descending from cabin east exit (X=540, Z=960) to SE staging deck apron (Z=0).
  - Colossal baked static Santa mech (func_detail, _phong=1, _phong_angle=65, _dirt=1) at (-2500, 1300, -180) yaw -28, HEIGHT=2400,
      lit by 6 dramatic upward tungsten spotlights from the dry-dock rim + 2 restrained cool cyan shoulder rim lights.
  - Tiered Classic-Quake Drill Progression (no overhead drill signs!):
      drill_easy (Z=0 main staging deck, Y=200) -> wide industrial stair (X=100..280, Y=740..1124, Z=0 -> -192)
      -> drill_medium (Z=-192 lower terrace, Y=1160) -> broken-platform jump path (Z=-288/-320/-352/-384, 104 u gaps)
      -> drill_hard (Z=-384 hidden lower basalt-and-ice fissure alcove, X=1268..2600, Y=2340).
  - North excavated dark basalt cliff face (Y~3600..3940): unlabeled dormant Agartha stone archway with trigger_changelevel "titan"
      at X in [-200, 200], Y in [3420, 3660], Z in [0, 180]. Switchable func_wall "titan_gate_glow" + style-32 reveal lights.

GENERATED: do not hand-edit workhub.map.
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
TEX_SIZE = {
    "u_window": (64, 64), "u_frostwin": (64, 64), "u_wreath": (64, 64), "u_lamp": (64, 64),
    "u_flood": (64, 64), "u_redlamp": (64, 64), "u_fire": (64, 64), "u_rug": (128, 128),
    "u_banner": (64, 128), "u_aglow": (64, 64), "u_star": (64, 64), "u_garland": (128, 64),
    "u_rune": (64, 64), "u_arune_on": (64, 64), "u_gift_r": (64, 64), "u_gift_g": (64, 64),
    "u_gift_b": (64, 64), "u_ammo": (64, 64), "u_drum": (64, 64), "u_acryst": (64, 64),
}
TEX_SIZE.update({"u_pad_" + n: (64, 64) for n in ("easy", "med", "hard", "titan")})
TEX_SIZE["u_s_lift"] = (256, 64)


def fmt(p):
    return "( %.3f %.3f %.3f )" % tuple(float(v) for v in p)


def face(a, b, c, tex, sx=1.0, sy=1.0, ox=0, oy=0):
    return "%s %s %s %s %g %g 0 %g %g" % (fmt(a), fmt(b), fmt(c), tex, ox, oy, sx, sy)


def box(x0, y0, z0, x1, y1, z1, tex, faces=None, scale=1.0):
    """Axis-aligned brush. faces: {'xn','xp','yn','yp','zn','zp': (tex, sx, sy[, ox, oy])} overrides one side."""
    assert x1 > x0 and y1 > y0 and z1 > z0, (x0, y0, z0, x1, y1, z1, tex)
    f = faces or {}

    def t(k):
        v = f.get(k)
        name = v[0] if v else tex
        if k[0] in "xy" and name == "u_bulbs":
            return (name, 1, 1, 0, z1)
        if v is None:
            return (tex, scale, scale, 0, 0)
        if len(v) > 1 and v[1] == "fit" and k == "zp":
            tw, th = TEX_SIZE[name]
            sx, sy = (x1 - x0) / tw, (y1 - y0) / th
            return (name, sx, sy, -x0 / sx, y1 / sy)
        if len(v) > 1 and v[1] == "fit":
            tw, th = TEX_SIZE[name]
            wd = (x1 - x0) if k[0] == "y" else (y1 - y0)
            ht = z1 - z0
            sx, sy = wd / tw, ht / th
            lo = x0 if k[0] == "y" else y0
            hi = x1 if k[0] == "y" else y1
            if k in ("yn", "xp"):
                return (name, sx, sy, -lo / sx, z1 / sy)
            return (name, -sx, sy, hi / sx, z1 / sy)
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


def hull_pts(points, tex, top=None, scale=1.0, cap=None):
    pts = np.array(points, dtype=float)
    h = ConvexHull(pts)
    seen = {}
    for simplex, eq in zip(h.simplices, h.equations):
        key = tuple(np.round(eq, 3))
        if key in seen:
            continue
        a, b, c = pts[simplex]
        n = np.cross(a - b, c - b)
        if np.linalg.norm(n) < 1e-4:
            continue
        if np.dot(n, eq[:3]) < 0:
            b, c = c, b
        seen[key] = (a, b, c, eq[:3])
    if len(seen) < 4:
        return None, None, None
    lines = []
    for a, b, c, n in seen.values():
        if cap is not None and np.dot(n, cap[5]) > 0.75:
            ctex, ctr, _, _, rad, _ = cap
            an = np.abs(n)
            if an[1] >= an[0] and an[1] >= an[2]:
                sx = (2.0 * rad * max(float(an[1]), 0.5)) / 64.0
                sy = (2.0 * rad) / 64.0
                ox = 32.0 - ctr[0] / sx
                oy = 32.0 + ctr[2] / sy
            elif an[0] >= an[2]:
                sx = (2.0 * rad * max(float(an[0]), 0.5)) / 64.0
                sy = (2.0 * rad) / 64.0
                ox = 32.0 - ctr[1] / sx
                oy = 32.0 + ctr[2] / sy
            else:
                sx = (2.0 * rad) / 64.0
                sy = (2.0 * rad) / 64.0
                ox = 32.0 - ctr[0] / sx
                oy = 32.0 + ctr[1] / sy
            lines.append(face(a, b, c, ctex, sx, sy, ox, oy))
        else:
            tx = top if (top and n[2] > 0.65) else tex
            lines.append(face(a, b, c, tx, scale, scale))
    aabb = (float(pts[:, 0].min()), float(pts[:, 1].min()), float(pts[:, 2].min()),
            float(pts[:, 0].max()), float(pts[:, 1].max()), float(pts[:, 2].max()))
    return "{\n" + "\n".join(lines) + "\n}", aabb, h.equations


class Frame:
    """Orthonormal frame: u along axis (heading phi about z, pitch theta), v across, w up."""

    def __init__(self, origin, phi_deg, theta_deg=0.0):
        p, t = math.radians(phi_deg), math.radians(theta_deg)
        self.o = np.array(origin, dtype=float)
        self.u = np.array([math.cos(p) * math.cos(t), math.sin(p) * math.cos(t), math.sin(t)])
        self.v = np.array([-math.sin(p), math.cos(p), 0.0])
        self.w = np.cross(self.u, self.v)
        if self.w[2] < 0:
            self.w = -self.w

    def pt(self, a, b, c):
        return self.o + self.u * a + self.v * b + self.w * c

    def obox_pts(self, a0, a1, b0, b1, c0, c1):
        return [self.pt(a, b, c) for a in (a0, a1) for b in (b0, b1) for c in (c0, c1)]


def cyl_pts(center, axis_phi, axis_theta, radius, length, sides, spin=0.0):
    fr = Frame(center, axis_phi, axis_theta)
    pts = []
    for s in (-length / 2, length / 2):
        for k in range(sides):
            a = spin + 2 * math.pi * k / sides
            pts.append(fr.pt(s, math.cos(a) * radius, math.sin(a) * radius))
    return pts


def seg_pts(p0, p1, th):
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
    return [p + side * sx * th / 2 + nrm * sz * th / 2 for p in (p0, p1) for sx in (-1, 1) for sz in (-1, 1)]


HEADER = """// Workshop Hub v3 ("Grand Quarry, Baked Mech & Tiered Drills"): open aurora sky, cozy start cabin, diagonal Akira lift
// with onboard console, baked static Santa mech with dramatic uplighting, tiered Easy/Med/Hard drills, and dormant Agartha gate.
// GENERATED by tools/utw_art/build_lobby.py. Do not hand-edit: change the script.
// Build: ERICW=<ericw-tools 2.0 bin> uv run --with pillow --with numpy --with scipy python tools/utw_art/build_lobby.py --compile
"""


# ---------------------------------------------------------------- world constants
WARM = "1.0 0.72 0.38"
FIRE_COL = "1.0 0.54 0.20"
EMBER_COL = "1.0 0.36 0.14"
TUNGSTEN = "1.0 0.84 0.58"
CYAN = "0.38 0.70 1.0"
DEEP_BLUE = "0.24 0.46 0.88"
MOON = "0.45 0.65 0.96"
VIOLET = "0.58 0.38 1.0"
RED = "1.0 0.22 0.16"
AMBER = "1.0 0.74 0.28"

# World shell: open starry Arctic night above cliff rim Z=1800
SX0, SX1, SY0, SY1, SZ0, SZ1 = -4200, 4200, -3000, 5200, -1200, 3800
SKY_Z = 1800

# South Rim & Cozy Cabin
RIM_Z = 960
CAB_X0, CAB_X1, CAB_Y0, CAB_Y1 = -540, 540, -2520, -1620
CAB_EAVE_Z, CAB_PEAK_Z = 1210, 1380

# Akira Diagonal Lift (EXACT engine contract with Quake/sv_hub.c)
LIFT_X0, LIFT_X1, LIFT_Y0, LIFT_Y1 = -200, 200, -1920, -1680
LIFT_TOP = (0, -1800, 960)
LIFT_BOT = (0, -360, 0)
LIFT_DY = LIFT_BOT[1] - LIFT_TOP[1]   # +1440
LIFT_DZ = LIFT_BOT[2] - LIFT_TOP[2]   # -960
LIFT_LEN = math.hypot(LIFT_DY, LIFT_DZ)
LIFT_PITCH_DEG = math.degrees(math.atan2(LIFT_DZ, LIFT_DY))  # -33.6901 deg

# Playable Staging Deck tiers:
#   Easy   Z=0    (main staging deck, Y=200)
#   Medium Z=-192 (stepped lower industrial terrace, Y=1160)
#   Hard   Z=-384 (hidden lower basalt-and-ice fissure alcove, X=1268..2600, Y=2340)
DECK_X0, DECK_X1, DECK_Y0, DECK_Y1 = -1300, 1700, -240, 2500
MED_Z = -192
HARD_Z = -384
BAYS = [
    ("easy", "drill_easy", 200, 0, 0, "0.45 1.0 0.72"),
    ("med", "drill_medium", 1160, 0, MED_Z, "1.0 0.76 0.30"),
    ("hard", "drill_hard", 2340, 900, HARD_Z, "1.0 0.24 0.18"),
]

# East/West cliff grids
Z_EDGES = [-1200, -450, 0, 600, 1200, 1800]
Y_EDGES_W = [-3000, -2400, -1620, -900, -200, 500, 1200, 1900, 2600, 3200, 3900, 4600, 5200]
X_BASE_W = [3560, 3620, 3680, 3760, 3880, 4020]
X_JIT_W = [60, 70, 80, 90, 100, 70]

Y_EDGES_E = [-3000, -2200, -1500, -500, 10, 390, 970, 1350, 1960, 2740, 3300, 4100, 5200]
X_BASE_E = [1780, 1830, 1920, 2120, 2380, 2720]
X_JIT_E = [25, 30, 45, 75, 95, 110]
ALCOVE_X = 2180
ALCOVE_X_HARD = 3040
ALCOVES_E = [(10, 390), (970, 1350)]
ALCOVE_HARD_E = (1960, 2740)

# North cliff grid (raw dark basalt central excavation)
X_EDGES_N = [-4200, -3200, -2200, -1400, -820, -480, 480, 820, 1400, 2200, 3200, 4200]
Y_BASE_N = [3720, 3760, 3810, 3900, 4060, 4300]
Y_JIT_N = [35, 45, 55, 75, 90, 85]


class Map:
    def __init__(self):
        self.B, self.L, self.E = [], [], []
        self.aabbs = []  # (tag, x0, y0, z0, x1, y1, z1) for lift-corridor clearance checks
        self.light_pts = []  # (x, y, z) for verifying lights aren't buried inside solid mech hulls
        self.mech_eqs = []   # (aabb, equations) for Santa Mech hulls
        self.spot_idx = 0
        self.rng = np.random.default_rng(2112)

    def box(self, x0, y0, z0, x1, y1, z1, tex, faces=None, scale=1.0, check=True):
        self.B.append(box(x0, y0, z0, x1, y1, z1, tex, faces=faces, scale=scale))
        if check and tex not in ("sky1",):
            eqs = np.array([[-1, 0, 0, x0], [1, 0, 0, -x1], [0, -1, 0, y0], [0, 1, 0, -y1], [0, 0, -1, z0], [0, 0, 1, -z1]], float)
            self.aabbs.append(("box:" + tex, (x0, y0, z0, x1, y1, z1), eqs))

    def hull(self, pts, tex, top=None, scale=1.0, check=True):
        s, aabb, eqs = hull_pts(pts, tex, top=top, scale=scale)
        self.B.append(s)
        if check:
            self.aabbs.append(("hull:" + tex, aabb, eqs))

    def cyl(self, center, axis_phi, axis_theta, radius, length, sides, tex, scale=1.0, spin=0.0, check=True):
        self.hull(cyl_pts(center, axis_phi, axis_theta, radius, length, sides, spin), tex, scale=scale, check=check)

    def seg(self, a, b, th, tex, scale=1.0, check=True):
        self.hull(seg_pts(a, b, th), tex, scale=scale, check=check)

    def obox(self, fr, a0, a1, b0, b1, c0, c1, tex, top=None, scale=1.0, check=True):
        self.hull(fr.obox_pts(a0, a1, b0, b1, c0, c1), tex, top=top, scale=scale, check=check)

    def light(self, x, y, z, val, color=None, style=None):
        assert SX0 < x < SX1 and SY0 < y < SY1 and SZ0 < z < SZ1, (x, y, z)
        self.light_pts.append((float(x), float(y), float(z)))
        s = '{\n"classname" "light"\n"origin" "%d %d %d"\n"light" "%d"\n' % (round(x), round(y), round(z), val)
        if color:
            s += '"_color" "%s"\n' % color
        if style is not None:
            s += '"style" "%d"\n' % style
        self.L.append(s + "}")

    def light_spot(self, x, y, z, tx, ty, tz, val, color=WARM, angle=70, softangle=28, wait=0.55):
        assert SX0 < x < SX1 and SY0 < y < SY1 and SZ0 < z < SZ1, (x, y, z)
        self.light_pts.append((float(x), float(y), float(z)))
        self.spot_idx += 1
        tname = "hub_spot_%d" % self.spot_idx
        self.E.append('{\n"classname" "info_null"\n"targetname" "%s"\n"origin" "%d %d %d"\n}' % (tname, round(tx), round(ty), round(tz)))
        s = (
            '{\n"classname" "light"\n'
            '"origin" "%d %d %d"\n'
            '"target" "%s"\n'
            '"light" "%d"\n'
            '"_color" "%s"\n'
            '"angle" "%d"\n'
            '"_softangle" "%d"\n'
            '"wait" "%.2f"\n'
            "}"
        ) % (round(x), round(y), round(z), tname, val, color, angle, softangle, wait)
        self.L.append(s)

    def ent(self, cls, keys, brushes=()):
        kv = "".join('"%s" "%s"\n' % kv for kv in [("classname", cls)] + list(keys.items()))
        self.E.append("{\n" + kv + "\n".join(brushes) + ("\n" if brushes else "") + "}")


def make_wall_grid(edges, base, jit, rng):
    return [[base[k] + int(rng.integers(-jit[k], jit[k] + 1)) for k in range(len(Z_EDGES))] for _ in edges]


class Cliffs:
    def __init__(self, rng):
        self.w = make_wall_grid(Y_EDGES_W, X_BASE_W, X_JIT_W, rng)
        self.e = make_wall_grid(Y_EDGES_E, X_BASE_E, X_JIT_E, rng)
        self.n = make_wall_grid(X_EDGES_N, Y_BASE_N, Y_JIT_N, rng)
        self.w_top = [SKY_Z + int(rng.integers(-120, 140)) for _ in Y_EDGES_W]
        self.e_top = [SKY_Z + int(rng.integers(-120, 140)) for _ in Y_EDGES_E]
        self.n_top = [SKY_Z + int(rng.integers(-90, 150)) for _ in X_EDGES_N]


def shell(m):
    T = 64
    # Abyss floor (below SZ0)
    m.box(SX0 - T, SY0 - T, SZ0 - 64 - T, SX1 + T, SY1 + T, SZ0 - 64, "u_icefloor", scale=2, check=False)
    m.box(SX0, SY0, SZ0 - 64, SX1, SY1, SZ0, "u_icefloor", scale=2, check=False)
    # Entire ceiling open to starry aurora sky
    m.box(SX0 - T, SY0 - T, SZ1, SX1 + T, SY1 + T, SZ1 + T, "sky1", scale=1, check=False)
    # Perimeter walls: solid ice/basalt below SKY_Z, open sky1 from SKY_Z to SZ1
    m.box(SX0 - T, SY0 - T, SZ0 - 64, SX0, SY1 + T, SKY_Z, "u_icecliff", scale=4, check=False)
    m.box(SX1, SY0 - T, SZ0 - 64, SX1 + T, SY1 + T, SKY_Z, "u_icecliff", scale=4, check=False)
    m.box(SX0, SY0 - T, SZ0 - 64, SX1, SY0, SKY_Z, "u_icecliff", scale=4, check=False)
    m.box(SX0, SY1, SZ0 - 64, SX1, SY1 + T, SKY_Z, "u_basalt", scale=4, check=False)
    # Upper sky perimeter walls (above cliff rim)
    m.box(SX0 - T, SY0 - T, SKY_Z, SX0, SY1 + T, SZ1, "sky1", scale=1, check=False)
    m.box(SX1, SY0 - T, SKY_Z, SX1 + T, SY1 + T, SZ1, "sky1", scale=1, check=False)
    m.box(SX0, SY0 - T, SKY_Z, SX1, SY0, SZ1, "sky1", scale=1, check=False)
    m.box(SX0, SY1, SKY_Z, SX1, SY1 + T, SZ1, "sky1", scale=1, check=False)


def build_cliffs(m, C):
    # West faceted blue-ice cliffs (pushed back well behind the colossal Santa Mech)
    for iy in range(len(Y_EDGES_W) - 1):
        ya, yb = Y_EDGES_W[iy], Y_EDGES_W[iy + 1]
        for iz in range(len(Z_EDGES) - 1):
            z0, z1 = Z_EDGES[iz], Z_EDGES[iz + 1]
            pts = []
            for y, jy in ((ya, iy), (yb, iy + 1)):
                for z, jz in ((z0, iz), (z1, iz + 1)):
                    zz = C.w_top[jy] if iz == len(Z_EDGES) - 2 and jz == iz + 1 else z
                    pts += [(-4216, y, zz), (-C.w[jy][jz], y, zz)]
            m.hull(pts, "u_icecliff", top=("u_snow" if iz == len(Z_EDGES) - 2 else None), scale=2.5, check=False)

    # East faceted blue-ice cliffs with deep bore alcoves (deeper basalt cavern for hidden Hard Drill!)
    for iy in range(len(Y_EDGES_E) - 1):
        ya, yb = Y_EDGES_E[iy], Y_EDGES_E[iy + 1]
        for iz in range(len(Z_EDGES) - 1):
            z0, z1 = Z_EDGES[iz], Z_EDGES[iz + 1]
            is_hard = (ya, yb) == ALCOVE_HARD_E
            alcove = iz <= 2 and (ya, yb) in ALCOVES_E
            hard_alcove = iz <= 2 and is_hard
            pts = []
            for y, jy in ((ya, iy), (yb, iy + 1)):
                for z, jz in ((z0, iz), (z1, iz + 1)):
                    zz = C.e_top[jy] if iz == len(Z_EDGES) - 2 and jz == iz + 1 else z
                    xi = ALCOVE_X_HARD if hard_alcove else (ALCOVE_X if alcove else C.e[jy][jz])
                    pts += [(4216, y, zz), (xi, y, zz)]
            tex = "u_basalt" if (is_hard and iz <= 2) else "u_icecliff"
            m.hull(pts, tex, top=("u_snow" if iz == len(Z_EDGES) - 2 else None), scale=2.5, check=False)

    # North cliff: raw dark basalt excavation around the Agartha gate transitioning to blue-ice flanks
    for ix in range(len(X_EDGES_N) - 1):
        xa, xb = X_EDGES_N[ix], X_EDGES_N[ix + 1]
        basalt_zone = (-1400 <= xa and xb <= 1400)
        niche = (xa == -480 and xb == 480)
        for iz in range(len(Z_EDGES) - 1):
            z0, z1 = Z_EDGES[iz], Z_EDGES[iz + 1]
            pts = []
            for x, jx in ((xa, ix), (xb, ix + 1)):
                for z, jz in ((z0, iz), (z1, iz + 1)):
                    zz = C.n_top[jx] if iz == len(Z_EDGES) - 2 and jz == iz + 1 else z
                    if niche and iz <= 3:
                        yi = 3940
                    elif basalt_zone and iz <= 3 and xa in (-820, 480):
                        yi = C.n[jx][jz] - 80  # basalt shoulders jutting slightly around the monolith
                    else:
                        yi = C.n[jx][jz]
                    pts += [(x, 5216, zz), (x, yi, zz)]
            tex = "u_basalt" if basalt_zone else "u_icecliff"
            m.hull(pts, tex, top=("u_snow" if iz == len(Z_EDGES) - 2 else None), scale=2.5, check=False)

    # South cliff shoulder supporting the cozy cabin at Z=960 (carved completely open for the elevator chute!)
    # West half: X in [-4216, -264], Y in [-3016, -1620]
    m.box(-4216, -3016, SZ0, -264, -1620, RIM_Z - 8, "u_icecliff", scale=3)
    m.box(-4216, -3016, RIM_Z - 8, -564, -1620, RIM_Z, "u_snow", scale=2)
    # East half behind the east stair cliff drop: X in [264, 4216], Y in [-3016, -2180]
    m.box(264, -3016, SZ0, 4216, -2180, RIM_Z - 8, "u_icecliff", scale=3)
    m.box(564, -3016, RIM_Z - 8, 4216, -2180, RIM_Z, "u_snow", scale=2)
    # Directly under the cabin east floor wing (X in [264, 564], Y in [-2180, -1620])
    m.box(264, -2180, SZ0, 564, -1620, RIM_Z - 8, "u_icecliff", scale=3)
    # Directly under the cabin west floor wing (-564..-264 already covered above!)
    # Under south cabin floor behind the elevator shaft cutout (X in [-264, 264], Y in [-3016, -1936])
    m.box(-264, -3016, SZ0, 264, -1936, RIM_Z - 8, "u_icecliff", scale=3)
    # Snow ground strip south of the cabin
    m.box(-564, -3016, RIM_Z - 8, 564, -2544, RIM_Z, "u_snow", scale=2)

    # Faceted snow/ice ridge wall rising along the far south rim behind the cabin (Y = -3016..-2760)
    r = m.rng
    xs_s = list(range(-4200, 4201, 700))
    for i in range(len(xs_s) - 1):
        xa, xb = xs_s[i], xs_s[i + 1]
        y_in = -2780 + int(r.integers(-80, 120))
        z_pk = SKY_Z + int(r.integers(-140, 120))
        m.hull([(xa, -3016, RIM_Z - 8), (xb, -3016, RIM_Z - 8),
                (xa, y_in, RIM_Z - 8), (xb, y_in, RIM_Z - 8),
                (xa, -3016, z_pk), (xb, -3016, z_pk),
                (xa, -2900, z_pk - 160), (xb, -2900, z_pk - 160)],
               "u_icecliff", top="u_snow", scale=2.5, check=False)

    # Exterior snowy spruce pines visible through the cozy frosted cabin windows (west, south, SE)
    pine_spots = [
        (-740, -2420, 1.1), (-860, -2200, 0.9), (-720, -1960, 1.2), (-940, -1820, 1.0),
        (-360, -2700, 1.0), (0, -2760, 1.25), (360, -2690, 0.95),
        (760, -2420, 1.1), (960, -2340, 1.0), (740, -2640, 1.2),
    ]
    for px, py, sc in pine_spots:
        m.cyl((px, py, RIM_Z + 32 * sc), 0, 90, 12 * sc, 64 * sc, 6, "u_timber")
        for t in range(3):
            z0 = RIM_Z + (42 + t * 54) * sc
            z1 = z0 + 78 * sc
            ra = (72 - t * 18) * sc
            pts = [(px + ra * math.cos(k * math.pi / 3), py + ra * math.sin(k * math.pi / 3), z0) for k in range(6)]
            pts.append((px, py, z1))
            m.hull(pts, "u_pine", top="u_snow", scale=1)

    # Ice buttresses below the cabin south rim face (flanking the elevator chute)
    for x in (-1250, -900, -560, 560, 900, 1250):
        w = float(r.uniform(90, 140))
        d = float(r.uniform(70, 150))
        yf = -1620 if x < 0 else -2180
        m.hull([(x - w, yf, SZ0), (x + w, yf, SZ0),
                (x - w * 0.6, yf + d, -200), (x + w * 0.6, yf + d, -200),
                (x - w * 0.5, yf, RIM_Z - 16), (x + w * 0.5, yf, RIM_Z - 16)],
               "u_icecliff", scale=2)


def lantern_post(m, x, y, z0, h=86, val=260, color=WARM):
    m.box(x - 5, y - 5, z0, x + 5, y + 5, z0 + h, "u_iron")
    m.box(x - 10, y - 10, z0 + h, x + 10, y + 10, z0 + h + 20, "u_lamp", scale=1)
    m.box(x - 13, y - 13, z0 + h + 20, x + 13, y + 13, z0 + h + 26, "u_brass")
    if val:
        m.light(x, y, z0 + h + 38, val, color)


def hanging_lantern(m, x, y, z_top, drop=46, val=280, color=WARM):
    m.box(x - 3, y - 3, z_top - drop, x + 3, y + 3, z_top, "u_iron")
    m.box(x - 12, y - 12, z_top - drop - 6, x + 12, y + 12, z_top - drop, "u_brass")
    m.box(x - 10, y - 10, z_top - drop - 26, x + 10, y + 10, z_top - drop - 6, "u_lamp", scale=1)
    m.box(x - 12, y - 12, z_top - drop - 32, x + 12, y + 12, z_top - drop - 26, "u_brass")
    if val:
        m.light(x, y, z_top - drop - 52, val, color)


def rail(m, x0, y0, x1, y1, z0, h=42, tex="u_garland"):
    m.box(x0, y0, z0 + h - 8, x1, y1, z0 + h, "u_timber")
    m.box(x0, y0, z0 + 8, x1, y1, z0 + h - 8, tex, scale=1)


def gift_box(m, cx, cy, z0, sx, sy, sz, tex, yaw_deg=0.0):
    fr = Frame((cx, cy, z0), yaw_deg, 0.0)
    pts = fr.obox_pts(-sx / 2, sx / 2, -sy / 2, sy / 2, 0, sz)
    if abs(yaw_deg) < 1e-3:
        m.box(cx - sx / 2, cy - sy / 2, z0, cx + sx / 2, cy + sy / 2, z0 + sz, tex,
              faces={k: (tex, "fit") for k in ("xn", "xp", "yn", "yp")})
    else:
        m.hull(pts, tex, scale=max(sx, sy) / 64.0)


def cabin(m):
    """Act 1 — Classic Cozy Santa's Workshop Log Cabin on the South Rim (Z=960)."""
    x0, x1, y0, y1, z0 = CAB_X0, CAB_X1, CAB_Y0, CAB_Y1, RIM_Z
    wt = 24
    # Warm dark-timber plank floor with EXACT cutout for flush lift (X in [-202, 202], Y in [-1922, -1596])
    # South main slab
    m.box(x0 - wt, y0 - wt, z0 - 24, x1 + wt, LIFT_Y0 - 2, z0, "u_plank", scale=1)
    # West flank alongside lift cutout
    m.box(x0 - wt, LIFT_Y0 - 2, z0 - 24, LIFT_X0 - 2, y1 + wt, z0, "u_plank", scale=1)
    # East flank alongside lift cutout (supports cabin launch button at X=204..236!)
    m.box(LIFT_X1 + 2, LIFT_Y0 - 2, z0 - 24, x1 + wt, y1 + wt, z0, "u_plank", scale=1)

    # Outer cabin corner timber posts
    for cx in (x0 - wt, x1):
        for cy in (y0 - wt, y1):
            m.box(cx, cy, z0, cx + wt, cy + wt, CAB_EAVE_Z + 12, "u_timber")

    # Log walls (24 thick)
    # South wall (solid, two frosted windows looking into snowy pines)
    m.box(x0, y0 - wt, z0, x1, y0, CAB_EAVE_Z, "u_logwall", scale=1)
    # West wall (solid, fireplace centered at Y=-2120, two frosted windows)
    m.box(x0 - wt, y0, z0, x0, y1, CAB_EAVE_Z, "u_logwall", scale=1)
    # East wall (doorway cutout Y in [-2140, -1980], Z in [960, 1110] to backup cliffside stair!)
    m.box(x1, y0, z0, x1 + wt, -2140, CAB_EAVE_Z, "u_logwall", scale=1)
    m.box(x1, -1980, z0, x1 + wt, y1, CAB_EAVE_Z, "u_logwall", scale=1)
    m.box(x1, -2140, 1110, x1 + wt, -1980, CAB_EAVE_Z, "u_logwall", scale=1)
    # Doorframe trim & wreath
    m.box(x1 - 4, -2148, z0, x1 + wt + 4, -2140, 1118, "u_timber")
    m.box(x1 - 4, -1980, z0, x1 + wt + 4, -1972, 1118, "u_timber")
    m.box(x1 - 4, -2148, 1110, x1 + wt + 4, -1972, 1122, "u_timber")
    m.box(x1 - 6, -2088, 1128, x1, -2032, 1184, "u_wreath", faces={"xn": ("u_wreath", "fit")})

    # North wall: SOLID timber framing the central elevator launch tunnel (X in [-232, +232] open!)
    m.box(x0, y1, z0, -232, y1 + wt, CAB_EAVE_Z, "u_logwall", scale=1)
    m.box(232, y1, z0, x1, y1 + wt, CAB_EAVE_Z, "u_logwall", scale=1)
    # Solid gable triangles on South & North walls (North gable closes tightly above Z=1210!)
    m.hull([(x0 - wt, y0 - wt, CAB_EAVE_Z), (x1 + wt, y0 - wt, CAB_EAVE_Z), (0, y0 - wt, CAB_PEAK_Z),
            (x0 - wt, y0, CAB_EAVE_Z), (x1 + wt, y0, CAB_EAVE_Z), (0, y0, CAB_PEAK_Z)], "u_logwall", scale=1)
    m.hull([(x0 - wt, y1, CAB_EAVE_Z), (x1 + wt, y1, CAB_EAVE_Z), (0, y1, CAB_PEAK_Z),
            (x0 - wt, y1 + wt, CAB_EAVE_Z), (x1 + wt, y1 + wt, CAB_EAVE_Z), (0, y1 + wt, CAB_PEAK_Z)], "u_logwall", scale=1)

    # Gabled timber & snow-shingle roof (west slope and east slope, eaves overhang ±48 u)
    m.hull([(x0 - 52, y0 - 48, CAB_EAVE_Z - 16), (0, y0 - 48, CAB_PEAK_Z),
            (x0 - 52, y1 + 48, CAB_EAVE_Z - 16), (0, y1 + 48, CAB_PEAK_Z),
            (x0 - 52, y0 - 48, CAB_EAVE_Z + 12), (0, y0 - 48, CAB_PEAK_Z + 28),
            (x0 - 52, y1 + 48, CAB_EAVE_Z + 12), (0, y1 + 48, CAB_PEAK_Z + 28)],
           "u_timber", top="u_shingle", scale=1.5)
    m.hull([(0, y0 - 48, CAB_PEAK_Z), (x1 + 52, y0 - 48, CAB_EAVE_Z - 16),
            (0, y1 + 48, CAB_PEAK_Z), (x1 + 52, y1 + 48, CAB_EAVE_Z - 16),
            (0, y0 - 48, CAB_PEAK_Z + 28), (x1 + 52, y0 - 48, CAB_EAVE_Z + 12),
            (0, y1 + 48, CAB_PEAK_Z + 28), (x1 + 52, y1 + 48, CAB_EAVE_Z + 12)],
           "u_timber", top="u_shingle", scale=1.5)
    # Ridge beam & exposed interior roof rafters (collar ties at Z=1252, well clear of lift headroom 1180!)
    m.box(-14, y0, CAB_PEAK_Z - 26, 14, y1, CAB_PEAK_Z, "u_timber")
    for ry in (-2400, -2220, -2040, -1860, -1680):
        m.seg((x0 + 8, ry, CAB_EAVE_Z - 10), (0, ry, CAB_PEAK_Z - 18), 16, "u_timber")
        m.seg((x1 - 8, ry, CAB_EAVE_Z - 10), (0, ry, CAB_PEAK_Z - 18), 16, "u_timber")
        m.box(-350, ry - 7, 1244, 350, ry + 7, 1260, "u_timber")
        # Festive garland & bulb strings along the collar ties
        m.box(-300, ry - 3, 1230, 300, ry + 3, 1244, "u_bulbs")
    # Decorative garland along the eaves inside west & east walls
    m.box(x0, y0, CAB_EAVE_Z - 26, x0 + 6, y1, CAB_EAVE_Z - 2, "u_garland")
    m.box(x1 - 6, y0, CAB_EAVE_Z - 26, x1, y1, CAB_EAVE_Z - 2, "u_garland")
    # Festive bulb strips & garland across the north wall framing the tunnel mouth
    m.box(x0, y1 - 6, CAB_EAVE_Z - 26, -236, y1, CAB_EAVE_Z - 2, "u_garland")
    m.box(236, y1 - 6, CAB_EAVE_Z - 26, x1, y1, CAB_EAVE_Z - 2, "u_garland")
    m.box(x0, y0, CAB_EAVE_Z - 26, x1, y0 + 6, CAB_EAVE_Z - 2, "u_garland")

    # Cozy frosted windows (NO north wall windows — keep the pit a genuine reveal!)
    for wx in (-380, 380):
        m.box(wx - 44, y0, 1044, wx + 44, y0 + 6, 1126, "u_frostwin", faces={"yp": ("u_frostwin", "fit")})
        m.box(wx - 50, y0, 1036, wx + 50, y0 + 14, 1044, "u_timber")
    for wy in (-2380, -1800):
        m.box(x0, wy - 44, 1044, x0 + 6, wy + 44, 1126, "u_frostwin", faces={"xp": ("u_frostwin", "fit")})
        m.box(x0, wy - 50, 1036, x0 + 14, wy + 50, 1044, "u_timber")
    m.box(x1 - 6, -1840, 1044, x1, -1752, 1126, "u_frostwin", faces={"xn": ("u_frostwin", "fit")})
    m.box(x1 - 14, -1846, 1036, x1, -1746, 1044, "u_timber")

    # Snowflake banners flanking the tunnel mouth & side walls
    for bx in (-390, 390):
        m.box(bx - 34, y1 - 6, 1020, bx + 34, y1, 1156, "u_banner", faces={"yn": ("u_banner", "fit")})
    for by in (-2320, -1720):
        m.box(x1 - 6, by - 28, 1020, x1, by + 28, 1132, "u_banner", faces={"xn": ("u_banner", "fit")})

    # Inclined Launch Tunnel Mouth projecting diagonally north from cabin wall (Y=-1680..-1440)
    # Side walls strictly outside X=±232 so the lift corridor X in [-230, 230] is 100% clear!
    fr_t = Frame((0, LIFT_Y1, RIM_Z), 90.0, LIFT_PITCH_DEG)
    t_len = 290.0  # covers Y=-1680 -> -1440
    # Heavy tunnel side walls (timber/iron)
    m.obox(fr_t, -10, t_len, 232, 268, -60, 252, "u_timber", scale=1)
    m.obox(fr_t, -10, t_len, -268, -232, -60, 252, "u_timber", scale=1)
    # Sloped ceiling above +240 headroom (lift headroom +220 is completely clear!)
    m.obox(fr_t, -10, t_len, -268, 268, 240, 276, "u_iron", scale=1)
    # Iron blast arch collar framing the cabin-side mouth and the outer cliff mouth
    for s in (4, t_len - 18):
        m.obox(fr_t, s, s + 20, 232, 280, -40, 286, "u_iron")
        m.obox(fr_t, s, s + 20, -280, -232, -40, 286, "u_iron")
        m.obox(fr_t, s, s + 20, -280, 280, 236, 290, "u_iron")
    # Sign above tunnel mouth facing south toward spawn (Z=1220..1290 -> well above 1180!)
    m.box(-140, y1 - 12, 1218, 140, y1, 1288, "u_iron", faces={"yn": ("u_s_lift", "fit")})
    # Subtle warm tunnel interior lamp inside top edge of chute (above headroom)
    m.light(0, -1560, 1080, 240, WARM)

    # Low safety rail / clip wing beside the north wall outside the lift (X<-232 and X>+232 already walled!)
    # Add short iron bollards framing the cabin approach at Y=-1920
    for sx in (-1, 1):
        m.box(sx * 212 - 8, LIFT_Y0 - 16, z0, sx * 212 + 8, LIFT_Y0, z0 + 52, "u_candy")
        m.box(sx * 212 - 11, LIFT_Y0 - 19, z0 + 52, sx * 212 + 11, LIFT_Y0 + 3, z0 + 60, "u_brass")

    # ---- Roaring Stone/Brick Fireplace (West Wall, centered at Y=-2120)
    fy = -2120
    m.box(x0, fy - 140, z0, x0 + 116, fy + 140, z0 + 12, "u_brick", scale=1)           # stepped hearth
    m.box(x0, fy - 120, z0 + 12, x0 + 84, fy - 60, z0 + 124, "u_brick", scale=1)       # south pier
    m.box(x0, fy + 60, z0 + 12, x0 + 84, fy + 120, z0 + 124, "u_brick", scale=1)       # north pier
    m.box(x0, fy - 60, z0 + 12, x0 + 24, fy + 60, z0 + 124, "u_brick", scale=1)        # dark firebox back
    m.box(x0, fy - 136, z0 + 124, x0 + 104, fy + 136, z0 + 146, "u_timber", scale=1)   # mantle beam
    m.box(x0, fy - 96, z0 + 146, x0 + 68, fy + 96, 1480, "u_brick", scale=1.5)         # chimney up through roof!
    m.box(x0 - 8, fy - 104, 1464, x0 + 76, fy + 104, 1486, "u_snow", scale=1)          # snow chimney cap
    # Wreath above mantle + little mantle gifts
    m.box(x0 + 68, fy - 32, z0 + 158, x0 + 74, fy + 32, z0 + 222, "u_wreath", faces={"xp": ("u_wreath", "fit")})
    gift_box(m, x0 + 68, fy - 90, z0 + 146, 22, 22, 24, "u_gift_r", 10)
    gift_box(m, x0 + 68, fy + 88, z0 + 146, 20, 20, 18, "u_gift_g", -15)
    # Crossed charred logs & glowing roaring fire wedges!
    m.cyl((x0 + 52, fy, z0 + 22), 75, 10, 8, 84, 6, "u_tie")
    m.cyl((x0 + 52, fy, z0 + 30), 105, -10, 8, 84, 6, "u_tie")
    m.box(x0 + 34, fy - 48, z0 + 22, x0 + 66, fy + 48, z0 + 96, "u_fire",
          faces={"xp": ("u_fire", "fit"), "yn": ("u_fire", "fit"), "yp": ("u_fire", "fit")})
    # Hearth lights: rich warm orange firelight!
    m.light(x0 + 140, fy, z0 + 72, 540, FIRE_COL)
    m.light(x0 + 96, fy, z0 + 42, 260, EMBER_COL)
    # Woven festive hearth rug
    m.box(x0 + 128, fy - 130, z0, x0 + 328, fy + 130, z0 + 2, "u_rug", faces={"zp": ("u_rug", "fit")})

    # ---- Decorated Christmas Tree (SE Corner at X=+380, Y=-2260)
    tx, ty = 380, -2260
    m.cyl((tx, ty, z0 + 24), 0, 90, 20, 48, 8, "u_timber")
    for t in range(5):
        tz0 = z0 + 38 + t * 46
        tz1 = tz0 + 68
        ra = 108 - t * 20
        rb = max(8, ra * 0.25)
        pts = [(tx + ra * math.cos(k * math.pi / 4 + t * 0.2), ty + ra * math.sin(k * math.pi / 4 + t * 0.2), tz0) for k in range(8)]
        pts += [(tx + rb * math.cos(k * math.pi / 4 + t * 0.2), ty + rb * math.sin(k * math.pi / 4 + t * 0.2), tz1) for k in range(8)]
        m.hull(pts, "u_pine", scale=1)
    # Golden star topper
    m.hull([(tx + dx, ty + dy, z0 + 276 + dz) for dx, dy, dz in
            ((0, 0, 20), (0, 0, -20), (16, 0, 0), (-16, 0, 0), (0, 16, 0), (0, -16, 0))], "u_star", scale=1)
    m.light(tx - 40, ty + 40, z0 + 276, 260, "1.0 0.86 0.42")
    # Ring of stacked wrapped presents around the tree!
    presents = [
        (tx - 92, ty + 20, z0, 34, 34, 28, "u_gift_r", 15),
        (tx - 84, ty + 58, z0, 28, 24, 22, "u_gift_g", -20),
        (tx - 48, ty + 88, z0, 38, 30, 32, "u_gift_b", 8),
        (tx + 8, ty + 96, z0, 32, 32, 24, "u_gift_r", -12),
        (tx - 90, ty - 28, z0, 30, 36, 30, "u_gift_b", 28),
        (tx - 44, ty - 76, z0, 34, 28, 26, "u_gift_g", -5),
        (tx - 84, ty + 22, z0 + 28, 22, 22, 18, "u_gift_g", 32),
        (tx - 48, ty + 88, z0 + 32, 20, 20, 18, "u_gift_r", -18),
    ]
    for p in presents:
        gift_box(m, *p)

    # ---- Toymaker's Workbenches & Shelving
    # South wall long workbench (X in [-300, 220], Y in [-2518, -2446])
    m.box(-300, y0, z0 + 32, 220, y0 + 72, z0 + 42, "u_timber")
    for lx in (-286, -40, 206):
        m.box(lx, y0 + 8, z0, lx + 14, y0 + 62, z0 + 32, "u_timber")
    # Shelves above bench
    for sz in (z0 + 96, z0 + 150):
        m.box(-280, y0, sz, 200, y0 + 34, sz + 8, "u_timber")
    for p in [
        (-220, y0 + 36, z0 + 42, 26, 26, 22, "u_gift_r", 6),
        (-180, y0 + 40, z0 + 42, 22, 28, 18, "u_gift_g", -12),
        (-90, y0 + 34, z0 + 42, 30, 24, 26, "u_gift_b", 18),
        (60, y0 + 38, z0 + 42, 26, 26, 20, "u_gift_r", -8),
        (130, y0 + 36, z0 + 42, 24, 22, 28, "u_gift_g", 4),
        (-140, y0 + 18, z0 + 104, 20, 20, 18, "u_gift_b", 0),
        (40, y0 + 18, z0 + 104, 22, 20, 20, "u_gift_r", 10),
        (-60, y0 + 18, z0 + 158, 24, 20, 18, "u_gift_g", -6),
    ]:
        gift_box(m, *p)
    lantern_post(m, 0, y0 + 44, z0 + 42, h=22, val=220)

    # West-south corner toy shelves (X in [-538, -468], Y in [-2490, -2300])
    m.box(x0, -2490, z0, x0 + 68, -2478, z0 + 156, "u_timber")
    m.box(x0, -2312, z0, x0 + 68, -2300, z0 + 156, "u_timber")
    for sz in (z0 + 44, z0 + 96, z0 + 148):
        m.box(x0, -2490, sz, x0 + 68, -2300, sz + 8, "u_timber")
    gift_box(m, x0 + 36, -2430, z0 + 52, 28, 30, 24, "u_gift_g", 4)
    gift_box(m, x0 + 36, -2366, z0 + 52, 26, 28, 28, "u_gift_r", -8)
    gift_box(m, x0 + 36, -2400, z0 + 104, 30, 34, 22, "u_gift_b", 12)

    # East-north supply table (X in [456, 538], Y in [-1910, -1680], well east of cabin button X=204..236!)
    m.box(456, -1910, z0 + 32, x1, -1680, z0 + 42, "u_timber")
    for ly in (-1896, -1696):
        m.box(464, ly, z0, 478, ly + 14, z0 + 32, "u_timber")
    gift_box(m, 496, -1840, z0 + 42, 32, 32, 26, "u_gift_r", 10)
    gift_box(m, 496, -1748, z0 + 42, 30, 36, 22, "u_gift_b", -14)

    # Hanging warm brass lanterns inside the cabin (cozy golden sanctuary!)
    hanging_lantern(m, -230, -2220, 1244, drop=42, val=320)
    hanging_lantern(m, 230, -2220, 1244, drop=42, val=290)
    hanging_lantern(m, -250, -1860, 1244, drop=42, val=260)
    hanging_lantern(m, 250, -1860, 1244, drop=42, val=260)
    hanging_lantern(m, 0, -2380, 1244, drop=36, val=280)


def lift_and_track(m):
    """Diagonal Akira Elevator (exact engine contract!) + rails, crossties, candy pipes, trestles."""
    x0, x1, y0, y1 = LIFT_X0, LIFT_X1, LIFT_Y0, LIFT_Y1
    # Lift brush entity: func_wall "akira_lift" at TOP rest pose (flush at Z=+960)
    br = [
        box(x0, y0, 922, x1, y1, 960, "u_deck", faces={"zp": ("u_deck", 1, 1), "zn": ("u_iron", 1, 1)}, scale=1),
        box(x0, y0, 912, x0 + 8, y1, 922, "u_candy", scale=1),
        box(x1 - 8, y0, 912, x1, y1, 922, "u_candy", scale=1),
        box(x0, y0, 906, x1, y1, 912, "u_brass"),
    ]
    # Corner bollards + garland side rails strictly on left & right (north/south completely OPEN!)
    for sx, (a, b) in ((-1, (x0, x0 + 12)), (1, (x1 - 12, x1))):
        for yy in (y0 + 6, y1 - 18):
            br.append(box(a, yy, 960, b, yy + 12, 1020, "u_candy", scale=1))
            br.append(box(a - 1 if sx < 0 else a, yy - 1, 1020, b + 1 if sx > 0 else b, yy + 13, 1028, "u_brass"))
        br.append(box(a, y0 + 18, 1004, b, y1 - 18, 1014, "u_timber"))
        br.append(box(a, y0 + 18, 968, b, y1 - 18, 976, "u_timber"))
        br.append(box(a, y0 + 18, 976, b, y1 - 18, 1004, "u_garland", scale=1))
        fc = "xp" if sx > 0 else "xn"
        br.append(box(a, -1828, 962, b, -1772, 1014, "u_timber", faces={fc: ("u_wreath", "fit")}))
    # Onboard glowing control console mounted neatly on the inner east side rail (immediate launch with zero delay!)
    br.append(box(166, -1824, 960, 188, -1776, 1012, "u_iron"))
    br.append(box(166, -1824, 1012, 188, -1776, 1018, "u_brass"))
    br.append(box(164, -1816, 984, 168, -1784, 1016, "u_lamp",
                  faces={"xn": ("u_lamp", "fit"), "zp": ("u_lamp", "fit"), "yn": ("u_lamp", "fit"), "yp": ("u_lamp", "fit")}))
    m.ent("func_wall", {"targetname": "akira_lift"}, br)

    # Exact engine anchor markers (delta = 0, +1440, -960) + onboard console touch anchor
    m.ent("info_notnull", {"targetname": "akira_lift_top", "origin": "%d %d %d" % LIFT_TOP})
    m.ent("info_notnull", {"targetname": "akira_lift_bot", "origin": "%d %d %d" % LIFT_BOT})
    m.ent("info_notnull", {"targetname": "akira_lift_onboard", "origin": "166 -1800 996"})

    # Exact func_buttons (placed cleanly outside the lift side rails so players walk straight into them!)
    for name, (bx0, by0, bz0, bx1, by1, bz1), ang in (
        ("cabin", (204, -1968, 960, 236, -1936, 1012), "90"),
        ("deck", (212, -232, 0, 244, -200, 52), "270"),
    ):
        b = box(bx0, by0, bz0, bx1, by1, bz1, "u_iron", faces={
            "xn": ("u_lamp", "fit"),
            "zp": ("u_lamp", "fit"),
            ("yn" if name == "cabin" else "yp"): ("u_lamp", "fit"),
        })
        m.ent("func_button", {"target": "akira_lift", "wait": "2", "health": "0", "angle": ang}, [b])
    m.light(220, -1952, 1046, 200, WARM)
    m.light(228, -216, 88, 220, WARM)

    # ---- Iconic Akira Diagonal Trackway (strictly clear of X in [-230, 230] + 220 headroom!)
    fr = Frame(LIFT_TOP, 90.0, LIFT_PITCH_DEG)
    s_start, s_end = -120.0, LIFT_LEN + 120.0
    # Twin heavy sloped iron I-beam rails at X = ±250 (inner face ±236!)
    for sx in (-1, 1):
        m.obox(fr, s_start, s_end, sx * 238, sx * 268, -76, -36, "u_rail", scale=1) if sx > 0 else \
            m.obox(fr, s_start, s_end, sx * 268, sx * 238, -76, -36, "u_rail", scale=1)
        # Flanged bottom web
        lo, hi = sorted((sx * 234, sx * 276))
        m.obox(fr, s_start, s_end, lo, hi, -92, -76, "u_iron", scale=1)
        # Massive red & green candy-striped industrial supply pipes descending alongside!
        p1_tex = "u_pipe_r" if sx < 0 else "u_pipe_g"
        p2_tex = "u_pipe_g" if sx < 0 else "u_pipe_r"
        p1c = fr.pt(LIFT_LEN * 0.5, sx * 320, -40)
        p2c = fr.pt(LIFT_LEN * 0.5, sx * 372, -62)
        m.cyl(p1c, 90.0, LIFT_PITCH_DEG, 26, LIFT_LEN + 260, 8, p1_tex, spin=0.2)
        m.cyl(p2c, 90.0, LIFT_PITCH_DEG, 16, LIFT_LEN + 260, 8, p2_tex, spin=0.2)
        for sf in np.linspace(40.0, LIFT_LEN - 40.0, 8):
            m.cyl(fr.pt(sf, sx * 320, -40), 90.0, LIFT_PITCH_DEG, 32, 18, 8, "u_brass", spin=0.2)

    # Diagonal wooden crossties strictly below the swept lift bottom (z_bot = z_top - 54, tie top at -66!)
    # Check at midpoint: tie at c in [-94, -66] along slope sits strictly BELOW the lift bottom line!
    for sf in np.arange(0.0, LIFT_LEN + 1.0, 120.0):
        # At offset sf along fr, the track line is at z = 960 + sin(pitch)*sf; lift bottom at that y is
        # even lower! Let's compute exact safe c offset using the lift length 240:
        # At lift position t where y_min reaches y, z_bot = z_top_at_y - 54 - 160 = z_top - 214!
        # That's why ties stay at X in [±236, ±276] OR drop below -214:
        # WAIT: putting full-width crossties strictly below the swept lift (c in [-232, -210]) guarantees
        # ZERO clipping with the moving lift platform!
        m.obox(fr, sf - 14, sf + 14, -276, 276, -242, -214, "u_tie", scale=1)

    # Side guide rail bracket arms + warm amber trackside guide lamps every 240 u along the slope
    for sf in np.arange(260.0, LIFT_LEN - 60.0, 240.0):
        for sx in (-1, 1):
            lp = fr.pt(sf, sx * 270, 26)
            m.box(lp[0] - 6, lp[1] - 6, lp[2] - 78, lp[0] + 6, lp[1] + 6, lp[2], "u_iron")
            m.box(lp[0] - 10, lp[1] - 10, lp[2], lp[0] + 10, lp[1] + 10, lp[2] + 22, "u_lamp", scale=1)
            m.box(lp[0] - 13, lp[1] - 13, lp[2] + 22, lp[0] + 13, lp[1] + 13, lp[2] + 28, "u_brass")
            if sx == -1:  # one warm light per pair keeps light count lean & atmospheric
                m.light(0, lp[1], lp[2] + 54, 280, WARM)

    # Heavy trestle support piers plunging straight down to the abyss floor (Z=-1200)
    for sf in (420.0, 840.0, 1260.0, 1620.0):
        for sx in (-1, 1):
            pt = fr.pt(sf, sx * 252, -92)
            m.box(pt[0] - 16, pt[1] - 16, SZ0, pt[0] + 16, pt[1] + 16, pt[2], "u_iron")
        pl = fr.pt(sf, -252, -240)
        pr = fr.pt(sf, 252, -240)
        if pl[2] > SZ0 + 180:
            m.seg((pl[0], pl[1], pl[2]), (pr[0], pr[1], pl[2] - 180), 16, "u_iron")
            m.seg((pr[0], pr[1], pr[2]), (pl[0], pl[1], pr[2] - 180), 16, "u_iron")


def backup_stair(m):
    """Scenic stepped cliffside timber/iron walkway descending from cabin east exit (X=540, Z=960) to deck (Z=0)."""
    # Cabin east porch at Z=960 (X in [564, 740], Y in [-2160, -1960])
    m.box(564, -2160, RIM_Z - 24, 740, -1960, RIM_Z, "u_plank", scale=1)
    # Bridge trim & porch arch
    rail(m, 564, -1966, 740, -1960, RIM_Z, h=42)
    rail(m, 564, -2160, 740, -2154, RIM_Z, h=42)
    lantern_post(m, 728, -1972, RIM_Z, h=72, val=240)
    m.box(564, -2160, SZ0, 588, -2136, RIM_Z - 24, "u_iron")
    m.box(716, -2160, SZ0, 740, -2136, RIM_Z - 24, "u_iron")

    # Flight 1: going EAST from X=740 -> 1380, Y in [-2132, -1988], 20 treads (Z 960 -> 640)
    for i in range(20):
        tx0 = 740 + i * 32
        top = RIM_Z - 16 * (i + 1)
        m.box(tx0, -2132, top - 12, tx0 + 32, -1988, top, "u_timber", faces={"zp": ("u_deck", 1, 1)})
    for yy in (-2140, -1988):
        m.hull([(740, yy, RIM_Z - 10), (740, yy + 8, RIM_Z - 10), (1380, yy, 630), (1380, yy + 8, 630),
                (740, yy, RIM_Z - 42), (740, yy + 8, RIM_Z - 42), (1380, yy, 598), (1380, yy + 8, 598)], "u_iron")
    # Landing 1 at Z=640: X in [1380, 1548], Y in [-2132, -1964]
    m.box(1380, -2132, 616, 1548, -1964, 640, "u_deck", scale=1)
    rail(m, 1380, -2132, 1548, -2124, 640, h=42)
    rail(m, 1540, -2132, 1548, -1964, 640, h=42)
    lantern_post(m, 1532, -2116, 640, h=72, val=240)
    m.box(1528, -2128, SZ0, 1548, -2108, 616, "u_iron")
    m.box(1384, -2128, SZ0, 1404, -2108, 616, "u_iron")

    # Flight 2: going NORTH from Y=-1964 -> -1324, X in [1380, 1524], 20 treads (Z 640 -> 320)
    for i in range(20):
        ty0 = -1964 + i * 32
        top = 640 - 16 * (i + 1)
        m.box(1380, ty0, top - 12, 1524, ty0 + 32, top, "u_timber", faces={"zp": ("u_deck", 1, 1)})
    for xx in (1372, 1524):
        m.hull([(xx, -1964, 630), (xx + 8, -1964, 630), (xx, -1324, 310), (xx + 8, -1324, 310),
                (xx, -1964, 598), (xx + 8, -1964, 598), (xx, -1324, 278), (xx + 8, -1324, 278)], "u_iron")
    # Landing 2 at Z=320: X in [1380, 1548], Y in [-1324, -1156]
    m.box(1380, -1324, 296, 1548, -1156, 320, "u_deck", scale=1)
    rail(m, 1540, -1324, 1548, -1156, 320, h=42)
    lantern_post(m, 1532, -1240, 320, h=72, val=240)
    m.box(1528, -1320, SZ0, 1548, -1300, 296, "u_iron")
    m.box(1384, -1320, SZ0, 1404, -1300, 296, "u_iron")

    # Flight 3: going NORTH from Y=-1156 -> -516, X in [1380, 1524], 20 treads (Z 320 -> 0)
    for i in range(20):
        ty0 = -1156 + i * 32
        top = 320 - 16 * (i + 1)
        m.box(1380, ty0, top - 12, 1524, ty0 + 32, top, "u_timber", faces={"zp": ("u_deck", 1, 1)})
    for xx in (1372, 1524):
        m.hull([(xx, -1156, 310), (xx + 8, -1156, 310), (xx, -516, -10), (xx + 8, -516, -10),
                (xx, -1156, 278), (xx + 8, -1156, 278), (xx, -516, -42), (xx + 8, -516, -42)], "u_iron")
    m.light(1450, -820, 240, 220, WARM)


def _hazard_rail(m, x0, y0, x1, y1, z0, posts=True, tex="u_hazard"):
    """Low curb + iron handrail + clip wall along an exposed deck edge."""
    m.box(x0, y0, z0, x1, y1, z0 + 28, tex)
    m.box(x0, y0, z0 + 44, x1, y1, z0 + 52, "u_iron")
    cx0, cy0, cx1, cy1 = x0, y0, x1, y1
    if x1 - x0 <= 20:
        cx0 -= 4
        cx1 += 4
    else:
        cy0 -= 4
        cy1 += 4
    m.box(cx0, cy0, z0, cx1, cy1, z0 + 220, "clip")
    if posts:
        if x1 - x0 > y1 - y0:
            n = max(2, int((x1 - x0) // 240) + 1)
            for xp in np.linspace(x0 + 12, x1 - 12, n):
                m.box(xp - 7, y0 - 2, z0 + 24, xp + 7, y1 + 2, z0 + 58, "u_iron")
        else:
            n = max(2, int((y1 - y0) // 240) + 1)
            for yp in np.linspace(y0 + 12, y1 - 12, n):
                m.box(x0 - 2, yp - 7, z0 + 24, x1 + 2, yp + 7, z0 + 58, "u_iron")


def staging_deck(m):
    """Tiered 3-level classic-Quake staging deck: Easy (Z=0) -> stair -> Medium (Z=-192) -> broken-platform jump -> Hard (Z=-384)."""
    # ---- Tier 1: Main Staging Deck (Z=0)
    # South full-width apron (hosts drill_easy at Y=200)
    m.box(DECK_X0, DECK_Y0, -72, DECK_X1, 740, 0, "u_iron", faces={"zp": ("u_deck", 1, 1)}, scale=1)
    # West/Center spine walkway all the way north to the Agartha bridge (X=-1300..100, Y=740..2500)
    m.box(DECK_X0, 740, -72, 100, DECK_Y1, 0, "u_iron", faces={"zp": ("u_deck", 1, 1)}, scale=1)
    # North-east cap connecting spine cleanly across Y=1660..2500 (leaves stair & Medium landing open to sky!)
    m.box(100, 1660, -72, 280, DECK_Y1, 0, "u_iron", faces={"zp": ("u_deck", 1, 1)}, scale=1)
    # Lift bottom apron (Y in [-480, -240]) with EXACT flush cutout X in [-202, +202]
    m.box(-380, -480, -72, LIFT_X0 - 2, -240, 0, "u_iron", faces={"zp": ("u_deck", 1, 1)})
    m.box(LIFT_X1 + 2, -480, -72, 380, -240, 0, "u_iron", faces={"zp": ("u_deck", 1, 1)})
    # SE stair landing apron connecting Flight 3 (Y=-516, X=1380..1524) seamlessly onto deck
    m.box(1180, -516, -72, DECK_X1, -240, 0, "u_iron", faces={"zp": ("u_deck", 1, 1)})

    # ---- Wide Industrial Staircase descending from Z=0 (Y=740) -> Medium Terrace Z=-192 (Y=1124)
    # 12 clean steps of 16 u rise x 32 u tread = 384 u run, 180 u wide (X=100..280)
    for i in range(12):
        ty0 = 740 + i * 32
        top = -16 * (i + 1)
        m.box(100, ty0, -264, 280, ty0 + 32, top, "u_timber", faces={"zp": ("u_deck", 1, 1)})
    # East stair stringer & hazard handrail (ends at Y=1124 so players turn right into Medium bay!)
    m.hull([(280, 740, 48), (292, 740, 48), (280, 1124, MED_Z + 48), (292, 1124, MED_Z + 48),
            (280, 740, -264), (292, 740, -264), (280, 1124, -264), (292, 1124, -264)], "u_iron")
    m.hull([(280, 740, 56), (294, 740, 56), (280, 1124, MED_Z + 56), (294, 1124, MED_Z + 56),
            (280, 740, 44), (294, 740, 44), (280, 1124, MED_Z + 44), (294, 1124, MED_Z + 44)], "u_hazard")
    # Welcoming amber work lanterns flanking top & bottom of the Medium staircase
    lantern_post(m, 88, 728, 0, h=86, val=280, color=AMBER)
    lantern_post(m, 296, 728, 0, h=86, val=280, color=AMBER)
    lantern_post(m, 116, 1138, MED_Z, h=86, val=260, color=AMBER)
    lantern_post(m, 296, 1138, MED_Z, h=86, val=260, color=AMBER)
    m.light(190, 932, 40, 260, AMBER)

    # ---- Tier 2: Stepped Industrial Medium Terrace (Z=-192)
    m.box(280, 740, -264, DECK_X1, 1660, MED_Z, "u_iron", faces={"zp": ("u_deck", 1, 1)}, scale=1)
    m.box(100, 1124, -264, 280, 1660, MED_Z, "u_iron", faces={"zp": ("u_deck", 1, 1)}, scale=1)
    # Solid retaining walls beneath Z=0 deck slabs facing into the sunken Medium bay
    m.box(280, 716, MED_Z, DECK_X1, 740, -72, "u_iron", scale=1)
    m.box(76, 1124, MED_Z, 100, 1660, -72, "u_iron", scale=1)
    m.box(100, 1660, MED_Z, 280, 1684, -72, "u_iron", scale=1)
    # Subtle floor caution stripe marking the Medium-to-Hard broken catwalk exit (X=556..820, Y=1660)
    m.box(556, 1636, MED_Z - 2, 820, 1660, MED_Z + 1, "u_caution", scale=1)
    _hazard_rail(m, 280, 1646, 556, 1660, MED_Z, tex="u_caution")
    _hazard_rail(m, 820, 1646, DECK_X1, 1660, MED_Z, tex="u_caution")
    # Beckoning amber/red work posts framing the fissure passage lip
    for lx in (546, 830):
        m.box(lx - 6, 1644, MED_Z, lx + 6, 1656, MED_Z + 78, "u_iron")
        m.box(lx - 10, 1640, MED_Z + 78, lx + 10, 1660, MED_Z + 98, "u_redlamp" if lx > 700 else "u_lamp", scale=1)
        m.light(lx, 1650, MED_Z + 118, 220, RED if lx > 700 else AMBER)

    # ---- Broken-Platform Jump Path from Medium (Z=-192) down into the Hidden Hard Fissure (Z=-384)
    # Side steel/rubble return steps hugging west edge (+32 u each: -288 -> -256 -> -224 -> -192, bidirectional!)
    m.box(556, 1660, -336, 620, 1740, -224, "u_iron", faces={"zp": ("u_deck", 1, 1)})
    m.box(556, 1660, -234, 620, 1668, -224, "u_caution")
    m.box(556, 1740, -336, 620, 1820, -256, "u_iron", faces={"zp": ("u_deck", 1, 1)})
    m.box(556, 1812, -266, 620, 1820, -256, "u_caution")
    # Drop-ledge walkway (Z=-288)
    m.box(620, 1660, -336, 820, 1820, -288, "u_iron", faces={"zp": ("u_deck", 1, 1)})
    m.box(620, 1808, -300, 820, 1820, -288, "u_hazard")
    m.box(710, 1730, SZ0, 742, 1762, -336, "u_basalt", scale=2)

    # 3 generous broken steel-and-concrete stepping slabs (180x180 u, 104 u gaps, -32 u gentle drop each!)
    slabs = [
        (640, 1924, 820, 2104, -320, "u_lamp", AMBER, 160),
        (700, 2208, 880, 2388, -352, "u_lamp", AMBER, 170),
        (984, 2228, 1164, 2408, -384, "u_redlamp", RED, 180),
    ]
    for sx0, sy0, sx1, sy1, sz, ltex, lcol, lval in slabs:
        m.box(sx0, sy0, sz - 36, sx1, sy1, sz, "u_basalt", faces={"zp": ("u_deck", 1, 1)}, scale=1.5)
        # Crisp hazard/caution edge band on sides (keeps top flat & snag-free for jumping and VR teleport!)
        m.box(sx0 - 4, sy0 - 4, sz - 12, sx1 + 4, sy0, sz, "u_hazard")
        m.box(sx0 - 4, sy1, sz - 12, sx1 + 4, sy1 + 4, sz, "u_hazard")
        m.box(sx0 - 4, sy0, sz - 12, sx0, sy1, sz, "u_hazard")
        m.box(sx1, sy0, sz - 12, sx1 + 4, sy1, sz, "u_hazard")
        # Jagged basalt pedestal / rebar fragment underneath each floating slab
        cx_, cy_ = (sx0 + sx1) / 2, (sy0 + sy1) / 2
        pts = [(cx_ + 58 * math.cos(a), cy_ + 58 * math.sin(a), sz - 36) for a in np.arange(5) * 2 * math.pi / 5]
        pts += [(cx_ + 22 * math.cos(a + 0.5), cy_ + 22 * math.sin(a + 0.5), sz - 150) for a in np.arange(5) * 2 * math.pi / 5]
        m.hull(pts, "u_basalt", scale=1.5)
        # Low glowing corner beacon so every landing stone reads crisply over the abyss
        m.box(sx1 - 16, sy1 - 16, sz, sx1 - 4, sy1 - 4, sz + 26, "u_iron")
        m.box(sx1 - 18, sy1 - 18, sz + 26, sx1 - 2, sy1 - 2, sz + 40, ltex, scale=1)
        m.light(sx1 - 10, sy1 - 10, sz + 64, lval, lcol)
    # Hint of red/violet chasm glow rising beneath the hidden fissure route
    m.light(760, 2120, -450, 260, VIOLET)
    m.light(1080, 2320, -280, 240, RED)

    # ---- Tier 3: Hidden Lower Hard Drill Fissure Shelf (Z=-384, tucked east of basalt rock spur!)
    m.box(1268, 1960, -456, 2600, 2740, HARD_Z, "u_basalt", faces={"zp": ("u_deck", 1, 1)}, scale=1.5)
    # Safety curbs/clips around outer abyss edges (leaving west jump entrance Y=2228..2408 wide open!)
    _hazard_rail(m, 1268, 2726, 2600, 2740, HARD_Z, tex="u_caution")
    _hazard_rail(m, 1268, 1960, 1280, 2228, HARD_Z, tex="u_caution")
    _hazard_rail(m, 1268, 2408, 1280, 2740, HARD_Z, tex="u_caution")
    m.box(1268, 2228, HARD_Z - 12, 1276, 2408, HARD_Z + 1, "u_hazard")
    for ly in (2216, 2420):
        m.box(1266, ly - 6, HARD_Z, 1278, ly + 6, HARD_Z + 56, "u_iron")
        m.box(1262, ly - 10, HARD_Z + 56, 1282, ly + 10, HARD_Z + 74, "u_redlamp", scale=1)
        m.light(1272, ly, HARD_Z + 96, 200, RED)

    # ---- Screening Jagged Basalt & Ice Outcrop Walls hiding drill_hard from Lift, Easy & Main Deck!
    # 1. Massive spur between Medium/Easy/Lift and Hard shelf (X=900..1860, Y=1660..1960, SZ0..680)
    spur_segs = [
        (900, 1660, 1240, 1960, SZ0, 660, "u_basalt"),
        (1240, 1660, 1620, 1960, SZ0, 580, "u_basalt"),
        (1620, 1660, 2040, 1960, SZ0, 500, "u_icecliff"),
    ]
    for x0, y0, x1, y1, z0, z1, tex in spur_segs:
        m.hull([(x0, y0, z0), (x1, y0, z0), (x0, y1, z0), (x1, y1, z0),
                (x0 + 30, y0 + 24, z1), (x1 - 24, y0 + 18, z1 - 50),
                (x0 + 18, y1 - 28, z1 - 30), (x1 - 32, y1 - 22, z1 + 30)],
               tex, top="u_snow", scale=2.5)
    # 2. Rugged overhanging basalt arch bridging over the jump entry (X=480..920, Y=1660..1940, Z=-40..560)
    # Clears Medium lip (-192) by 152 u and drop-ledge (-288) by 248 u!
    m.hull([(480, 1660, -40), (920, 1660, -40), (480, 1940, -40), (920, 1940, -40),
            (510, 1680, 540), (900, 1690, 580), (500, 1920, 480), (890, 1910, 520)],
           "u_basalt", top="u_snow", scale=2.5)
    # 3. West screening basalt fin wall separating north main deck spine/bridge (X<=280) from Hard fissure (X>=556)
    fin_segs = [
        (280, 1660, 480, 2020, SZ0, 560),
        (280, 2020, 480, 2380, SZ0, 460),
        (280, 2380, 480, 2760, SZ0, 380),
    ]
    for x0, y0, x1, y1, z0, z1 in fin_segs:
        m.hull([(x0, y0, z0), (x1, y0, z0), (x0, y1, z0), (x1, y1, z0),
                (x0 + 20, y0 + 20, z1), (x1 - 20, y0 + 16, z1 - 60),
                (x0 + 16, y1 - 24, z1 - 40), (x1 - 24, y1 - 20, z1 + 20)],
               "u_basalt", top="u_snow", scale=2.5)

    # Trestle piers plunging down into the icy abyss (exact tops per deck tier so NONE poke through!)
    for x, y in [
        (-1240, -200), (-1240, 680), (-1240, 1560), (-1240, 2460),
        (-640, -200), (-640, 680), (-640, 1560), (-640, 2460),
        (-80, -200), (-80, 680), (-80, 1560), (-80, 2460),
        (520, -200), (520, 680), (1120, -200), (1120, 680), (1640, -200), (1640, 680),
    ]:
        m.box(x - 18, y - 18, SZ0, x + 18, y + 18, -72, "u_iron")
    for x, y in [(520, 1560), (1120, 1560), (1640, 1560)]:
        m.box(x - 18, y - 18, SZ0, x + 18, y + 18, -264, "u_iron")
    for x, y in [(1380, 2060), (1380, 2640), (1960, 2060), (1960, 2640)]:
        m.box(x - 18, y - 18, SZ0, x + 18, y + 18, -456, "u_iron")
    for x in (-1240, -640, 520, 1120):
        m.seg((x, -220, -72), (x + 220, -220, -560), 20, "u_timber")
    for x in (-1240, -640):
        m.seg((x, 2480, -72), (x + 220, 2480, -560), 20, "u_timber")

    # Hazard curb + west observation parapet & clip wall (admire the Mech across the chasm, cannot walk to his boots!)
    m.box(DECK_X0, DECK_Y0, 0, DECK_X0 + 14, DECK_Y1, 20, "u_hazard")
    m.box(DECK_X0, DECK_Y0, 44, DECK_X0 + 14, DECK_Y1, 52, "u_iron")
    m.box(DECK_X0 - 8, DECK_Y0, 0, DECK_X0 + 14, DECK_Y1, 220, "clip")
    for y in range(-200, 2501, 270):
        m.box(DECK_X0 - 2, y - 8, 20, DECK_X0 + 16, y + 8, 56, "u_iron")
        m.box(DECK_X0 - 4, y - 10, 56, DECK_X0 + 18, y + 10, 64, "u_brass")
    # Occasional warm deck lanterns & crimson masts along the observation rail (spaced wide to keep Mech unobstructed)
    for y in (-160, 620, 1480, 2380):
        lantern_post(m, DECK_X0 + 28, y, 0, h=96, val=260)
    for y in (260, 1980):
        m.box(DECK_X0 + 2, y - 6, 0, DECK_X0 + 14, y + 6, 250, "u_iron")
        m.box(DECK_X0 + 14, y - 38, 130, DECK_X0 + 22, y + 38, 240, "u_banner", faces={"xp": ("u_banner", "fit")})

    # South & North hazard edges + balcony rails overlooking the Medium pit!
    for x0, x1 in ((DECK_X0, -380), (380, 1180)):
        m.box(x0, DECK_Y0, 0, x1, DECK_Y0 + 14, 30, "u_hazard")
        m.box(x0, DECK_Y0 - 6, 0, x1, DECK_Y0 + 14, 220, "clip")
    for x0, x1 in ((DECK_X0, -160), (160, 280)):
        m.box(x0, DECK_Y1 - 14, 0, x1, DECK_Y1, 30, "u_hazard")
        m.box(x0, DECK_Y1 - 14, 0, x1, DECK_Y1 + 6, 220, "clip")
    _hazard_rail(m, 280, 726, DECK_X1, 740, 0)
    _hazard_rail(m, 86, 740, 100, 1660, 0)
    _hazard_rail(m, 100, 1660, 280, 1674, 0)
    _hazard_rail(m, 266, 1660, 280, DECK_Y1, 0)
    # Lift apron outer edge clips
    m.box(-380, -480, 0, -202, -468, 30, "u_hazard")
    m.box(-380, -480, 0, -368, -240, 30, "u_hazard")
    m.box(202, -480, 0, 380, -468, 30, "u_hazard")
    m.box(368, -480, 0, 380, -240, 30, "u_hazard")
    m.box(-380, -486, 0, -202, -468, 220, "clip")
    m.box(202, -486, 0, 380, -468, 220, "clip")
    m.box(-386, -480, 0, -368, -240, 220, "clip")
    m.box(368, -480, 0, 386, -240, 220, "clip")
    # SE stair apron rails
    m.box(1180, -516, 0, 1372, -504, 30, "u_hazard")
    m.box(1180, -516, 0, 1192, -240, 30, "u_hazard")
    m.box(1532, -516, 0, DECK_X1, -504, 30, "u_hazard")
    m.box(DECK_X1 - 12, -516, 0, DECK_X1, -240, 30, "u_hazard")
    m.box(1180, -522, 0, 1372, -504, 220, "clip")
    m.box(1174, -516, 0, 1192, -240, 220, "clip")
    m.box(1532, -522, 0, DECK_X1, -504, 220, "clip")

    # Moody localized warm walkway pools (NO uniform floodlight blanket!)
    for lx, ly, lz, lv in ((0, -80, 210, 340), (-420, 200, 210, 280), (-420, 1050, 210, 260), (-420, 1900, 210, 240),
                           (180, 620, 210, 220), (190, 1400, 30, 220), (1450, -360, 210, 240)):
        m.light(lx, ly, lz, lv, WARM)


def santa_mech_drydock(m):
    """Colossal baked lightmapped Santa Mech (HEIGHT=2400 -> Z=-180..+2220) in west quarry dry-dock basin."""
    sys.path.insert(0, str(THIS))
    from build_hub_mech import mech_bsp_hulls  # noqa: E402

    # Build Astra's exact STANCE rig as ONE func_detail entity with Phong smooth shading & AO dirt!
    hulls, anchors = mech_bsp_hulls((-2500, 1300, -180), yaw_deg=-28.0, height=2400.0)
    mech_br = []
    for h in hulls:
        br, aabb, eqs = hull_pts(h["points"], h["tex"], scale=1.0, cap=h["cap"])
        if br is None:
            continue
        mech_br.append(br)
        m.mech_eqs.append((aabb, eqs))
    m.ent("func_detail", {"_phong": "1", "_phong_angle": "65", "_dirt": "1"}, mech_br)
    print("santa_mech func_detail: %d convex hulls" % len(mech_br))

    # Monumental steel-clad dry-dock basin pedestal rising from the abyss (600 u chasm separates it from deck!)
    m.box(-3180, 640, SZ0, -1800, 1940, -180, "u_iron", faces={"zp": ("u_deck", 2, 2)}, scale=2)
    m.box(-3180, 640, -180, -1800, 668, -148, "u_hazard")
    m.box(-3180, 1912, -180, -1800, 1940, -148, "u_hazard")
    m.box(-1828, 640, -180, -1800, 1940, -148, "u_hazard")
    # Heavy dock clamps on basin edge (well clear of boots at X=-3110..-1845)
    for cy in (820, 1740):
        m.box(-1900, cy - 32, -180, -1800, cy + 32, -70, "u_iron")
        m.box(-1900, cy - 36, -70, -1800, cy + 36, -54, "u_brass")

    # Towering Skeletal Dark-Iron Maintenance Gantry Towers (FRONT/EAST side 100% OPEN!)
    def tower(x0, y0, x1, y1, ztop):
        for cx in (x0, x1 - 32):
            for cy in (y0, y1 - 32):
                m.box(cx, cy, SZ0, cx + 32, cy + 32, ztop, "u_iron", scale=1)
        for z in range(-180, ztop, 300):
            zh = min(z + 280, ztop - 24)
            m.box(x0, y0, z, x1, y0 + 24, z + 24, "u_iron")
            m.box(x0, y1 - 24, z, x1, y1, z + 24, "u_iron")
            m.box(x0, y0, z, x0 + 24, y1, z + 24, "u_iron")
            m.box(x1 - 24, y0, z, x1, y1, z + 24, "u_iron")
            if zh > z + 60:
                m.seg((x1 - 12, y0 + 12, z + 24), (x1 - 12, y1 - 12, zh), 14, "u_iron")
                m.seg((x1 - 12, y1 - 12, z + 24), (x1 - 12, y0 + 12, zh), 14, "u_iron")
        # Red aviation beacon on top of tower
        mx, my = (x0 + x1) / 2, (y0 + y1) / 2
        m.box(mx - 18, my - 18, ztop, mx + 18, my + 18, ztop + 36, "u_redlamp", scale=1)
        m.light(mx, my, ztop + 72, 340, RED)

    # Positioned cleanly outside upper body world slice bounds (X -3201..-1564, Y -350..2216)
    tower(-3460, 220, -3280, 400, 2140)      # South-West spine tower
    tower(-3460, 2260, -3280, 2440, 2140)    # North-West spine tower
    tower(-2040, 2340, -1860, 2520, 2080)    # North-East flanking tower (leaves east front wide open!)

    # Back skeletal spine bridge trusses behind his back (with monumental crimson banners)
    for z in (480, 1020, 1560, 2040):
        m.box(-3440, 400, z, -3300, 2260, z + 36, "u_iron", scale=1)
        m.box(-3440, 400, z + 72, -3300, 2260, z + 96, "u_iron", scale=1)
    for by in (780, 1300, 1820):
        m.box(-3296, by - 90, 1080, -3286, by + 90, 1480, "u_banner", faces={"xp": ("u_banner", "fit")})

    # Towering crane jib arms extending above/beside his head with steel hoist cables
    for cy, x_reach in ((310, -2100), (2350, -1960)):
        m.box(-3380, cy - 28, 2120, x_reach, cy + 28, 2168, "u_iron", scale=1)
        m.box(-3380, cy - 32, 2108, x_reach, cy + 32, 2120, "u_hazard")
        m.seg((-3360, cy, 2260), (x_reach - 80, cy, 2168), 12, "u_cable")
        m.box(x_reach - 18, cy - 18, 1740, x_reach + 18, cy + 18, 2108, "u_cable", scale=2)

    # 6 dramatic industrial upward floodlight banks at dry-dock rim & low flanking pedestals (Z=-120..+120!)
    # Aimed UP at boiler chest, beard/jaw, pauldrons, waist/boots, candy saw blade, and right snowflake badge!
    floods = [
        # (housing x, y, z_top, light x, y, z, target, val, angle, softangle, wait)
        (-1800, 1080, -148, -1720, 1080, -56, anchors["boiler"], 2600, 72, 28, 0.55),
        (-1800, 720, -148, -1720, 720, -56, anchors["helm"] + np.array([0, 0, -80]), 2400, 66, 24, 0.55),
        (-1800, 1520, -148, -1720, 1520, -56, anchors["pauldron1"], 2200, 72, 26, 0.55),
        (-1800, 1280, -148, -1710, 1280, -56, anchors["waist"], 1900, 82, 34, 0.65),
        (-1680, 260, -140, -1660, 260, -52, anchors["saw"] + np.array([0, 0, 80]), 1900, 78, 30, 0.65),
        (-2920, 420, -140, -2920, 420, -48, anchors["pauldron-1"], 2000, 72, 25, 0.60),
    ]
    for hx, hy, hz, lx, ly, lz, tgt, val, ang, soft, wt in floods:
        # Grounded pedestal plunging down whenever housing overhangs or sits outside the basin rim
        if hx + 34 > -1800 or hy - 46 < 640:
            m.box(hx - 40, hy - 40, SZ0, hx + 40, hy + 40, hz, "u_iron")
        m.box(hx - 34, hy - 46, hz, hx + 34, hy + 46, hz + 52, "u_iron")
        m.box(hx - 28, hy - 38, hz + 52, hx + 28, hy + 38, hz + 64, "u_flood", faces={"zp": ("u_flood", "fit")})
        m.light_spot(lx, ly, lz, tgt[0], tgt[1], tgt[2], val, "1.0 0.72 0.36", angle=ang, softangle=soft, wait=wt)

    # 2 restrained cool Arctic cyan rim lights high behind his shoulders (deep dramatic shadows above brow & back!)
    m.light(-3480, 750, 1900, 450, CYAN)
    m.light(-3480, 1850, 1900, 450, CYAN)


def sleigh_bays(m):
    """3 distinct, tiered Sleigh Drills (Easy Z=0, Med Z=-192, Hard Z=-384 hidden fissure) with NO overhead signs."""
    for name, mp, cy, dx, dz, col in BAYS:
        k = ("easy", "med", "hard").index(name)
        hull_tex = ("u_sleigh", "u_mil_armor", "u_scorched")[k]
        trim_tex = ("u_candy", "u_hazard", "u_hazard")[k]
        win_tex = ("u_window", "u_window", "u_iron")[k]
        R = (96, 114, 130)[k]
        tiers = (3, 4, 5)[k]

        # Boarding pad & trigger_changelevel (exact 1:1 aligned footprint: 160 x 180 u)
        px0, px1, py0, py1 = 440 + dx, 600 + dx, cy - 90, cy + 90
        m.box(px0, py0, dz, px1, py1, dz + 8, "u_deck", faces={"zp": ("u_pad_" + name, "fit")})
        m.ent("trigger_changelevel", {"map": mp}, [box(px0, py0, dz + 8, px1, py1, dz + 140, "trigger")])

        # Skids (bulkier on Med/Hard)
        sk_h = (28, 34, 40)[k]
        sk_w = (12, 16, 18)[k]
        for sy in (-1, 1):
            yy = cy + sy * (112 + k * 8)
            m.hull([(630 + dx, yy - sk_w, dz), (1020 + dx, yy - sk_w, dz), (630 + dx, yy + sk_w, dz), (1020 + dx, yy + sk_w, dz),
                    (650 + dx, yy - sk_w, dz + sk_h), (1020 + dx, yy - sk_w, dz + sk_h), (650 + dx, yy + sk_w, dz + sk_h), (1020 + dx, yy + sk_w, dz + sk_h),
                    (596 + dx, yy - sk_w, dz + sk_h + 18), (596 + dx, yy + sk_w, dz + sk_h + 18)], "u_iron")

        # Main sleigh hull & cabin
        hw = 118 + k * 10
        z_deck = dz + sk_h
        z_hull = dz + 104 + k * 12
        z_cab = dz + 188 + k * 18
        m.box(646 + dx, cy - hw, z_deck, 1020 + dx, cy + hw, z_hull, hull_tex, scale=1)
        for yy in (cy - hw - 3, cy + hw - 1):
            m.box(646 + dx, yy, z_hull - 28, 1020 + dx, yy + 4, z_hull - 14, "u_brass")
        m.box(676 + dx, cy - (hw - 26), z_hull, 880 + dx, cy + (hw - 26), z_cab, hull_tex, scale=1)
        m.box(668 + dx, cy - (hw - 18), z_cab - 6, 888 + dx, cy + (hw - 18), z_cab + 14, trim_tex, scale=1)

        # Cab windows (bright & warm on Easy/Med, cracked/dim on Hard!)
        if name == "hard":
            m.box(672 + dx, cy - 62, z_hull + 18, 678 + dx, cy + 62, z_cab - 18, "u_scorched")
            m.box(676 + dx, cy - (hw - 20), z_hull + 20, 760 + dx, cy - (hw - 26), z_cab - 20, "u_window", faces={"yn": ("u_window", "fit")})
            m.box(780 + dx, cy - (hw - 20), z_hull + 20, 870 + dx, cy - (hw - 26), z_cab - 20, "u_iron")
        else:
            m.box(668 + dx, cy - 66, z_hull + 18, 676 + dx, cy + 66, z_cab - 18, win_tex, faces={"xn": (win_tex, "fit")})
            m.box(676 + dx, cy - (hw - 20), z_hull + 20, 880 + dx, cy - (hw - 26), z_cab - 20, win_tex, faces={"yn": (win_tex, "fit")})
            m.box(676 + dx, cy + (hw - 26), z_hull + 20, 880 + dx, cy + (hw - 20), z_cab - 20, win_tex, faces={"yp": (win_tex, "fit")})

        # Side conduits & bay-specific armor/festive identity
        m.cyl((836 + dx, cy - hw - 10, z_deck + 48), 0, 0, 11 + k * 2, 340, 8,
              "u_pipe_r" if name == "easy" else "u_iron", spin=0.2)
        m.cyl((836 + dx, cy + hw + 10, z_deck + 48), 0, 0, 11 + k * 2, 340, 8,
              "u_pipe_g" if name == "easy" else "u_iron", spin=0.2)

        if name == "easy":
            m.box(640 + dx, cy - 32, z_deck + 12, 646 + dx, cy + 32, z_deck + 76, "u_sleigh", faces={"xn": ("u_wreath", "fit")})
            for p in [
                (560 + dx, cy - 160, dz, 38, 38, 32, "u_gift_r", 10),
                (610 + dx, cy - 178, dz, 32, 32, 26, "u_gift_g", -18),
                (576 + dx, cy - 166, dz + 32, 24, 24, 20, "u_gift_b", 22),
                (564 + dx, cy + 162, dz, 36, 36, 28, "u_gift_b", -10),
                (616 + dx, cy + 174, dz, 30, 30, 24, "u_gift_r", 14),
            ]:
                gift_box(m, *p)
            lantern_post(m, 412 + dx, cy - 148, dz, h=86, val=260)
            lantern_post(m, 412 + dx, cy + 148, dz, h=86, val=260)

        elif name == "med":
            m.hull([(614 + dx, cy - hw - 12, dz + 12), (648 + dx, cy - hw - 12, dz + 12), (648 + dx, cy - hw - 12, dz + 92),
                    (614 + dx, cy + hw + 12, dz + 12), (648 + dx, cy + hw + 12, dz + 12), (648 + dx, cy + hw + 12, dz + 92)], "u_iron", scale=1)
            m.box(608 + dx, cy - hw - 16, dz + 46, 622 + dx, cy + hw + 16, dz + 64, "u_hazard")
            for sx in (-1, 1):
                m.box(656 + dx, cy + sx * (hw - 4) - 8, z_hull, 672 + dx, cy + sx * (hw - 4) + 8, z_cab + 38, "u_iron")
                m.box(880 + dx, cy + sx * (hw - 4) - 8, z_hull, 896 + dx, cy + sx * (hw - 4) + 8, z_cab + 38, "u_iron")
                m.box(656 + dx, cy + sx * (hw - 4) - 8, z_cab + 26, 896 + dx, cy + sx * (hw - 4) + 8, z_cab + 42, "u_iron")
            m.box(656 + dx, cy - hw, z_cab + 26, 672 + dx, cy + hw, z_cab + 42, "u_iron")
            m.box(880 + dx, cy - hw, z_cab + 26, 896 + dx, cy + hw, z_cab + 42, "u_iron")
            for p in [
                (556 + dx, cy - 178, dz, 48, 34, 30, "u_ammo", 8),
                (612 + dx, cy - 190, dz, 44, 32, 28, "u_ammo", -12),
                (564 + dx, cy - 180, dz + 30, 36, 28, 24, "u_ammo", 22),
                (570 + dx, cy + 178, dz, 48, 34, 30, "u_ammo", -6),
            ]:
                gift_box(m, *p)
            for cx_, dy_ in ((650, cy + 186), (696, cy + 204), (960, cy - 196)):
                m.cyl((cx_ + dx, dy_, dz + 28), 0, 90, 18, 56, 8, "u_drum")
            for ly in (cy - 166, cy + 166):
                lantern_post(m, 412 + dx, ly, dz, h=104, val=280, color=AMBER)

        else:  # hard — heavily battered siege rig + battle wreckage + creeping Agartha incursion!
            m.hull([(596 + dx, cy - hw - 16, dz + 8), (648 + dx, cy - hw - 16, dz + 8), (648 + dx, cy - hw - 16, dz + 114),
                    (596 + dx, cy + hw + 16, dz + 8), (648 + dx, cy + hw + 16, dz + 8), (648 + dx, cy + hw + 16, dz + 114)], "u_scorched", scale=1)
            m.seg((654 + dx, cy - hw - 4, z_deck + 10), (960 + dx, cy + hw + 4, z_cab), 16, "u_hazard")
            m.seg((654 + dx, cy + hw + 4, z_deck + 10), (960 + dx, cy - hw - 4, z_cab), 16, "u_hazard")
            m.box(920 + dx, cy - hw - 4, z_hull, 1020 + dx, cy + hw + 4, z_hull + 20, "u_hazard")
            fr_bent = Frame((412 + dx, cy + 156, dz), 32.0, 68.0)
            m.obox(fr_bent, 0, 260, -12, 12, -12, 12, "u_iron")
            m.cyl((720 + dx, cy - 220, dz + 18), 35.0, 0.0, 18, 56, 8, "u_drum")
            m.seg((540 + dx, cy - 188, dz + 6), (628 + dx, cy - 216, dz + 14), 10, "u_timber")
            m.seg((572 + dx, cy - 222, dz + 6), (618 + dx, cy - 168, dz + 12), 10, "u_iron")
            gift_box(m, 536 + dx, cy + 196, dz, 42, 32, 26, "u_ammo", 38)
            spikes = [
                (1480 + dx, cy - 196, dz, 180, 48, -18, 22),
                (1560 + dx, cy - 238, dz, 240, 60, -24, 15),
                (1510 + dx, cy + 190, dz, 210, 52, 20, -18),
                (1630 + dx, cy + 230, dz, 290, 68, 16, -26),
                (1660 + dx, cy - 170, dz, 260, 58, -12, -14),
            ]
            for sx_, sy_, sz_, h_, rad_, lean_x, lean_y in spikes:
                pts = [(sx_ + rad_ * math.cos(a), sy_ + rad_ * math.sin(a), sz_ - 10) for a in np.arange(5) * 2 * math.pi / 5]
                pts.append((sx_ + lean_x, sy_ + lean_y, sz_ + h_))
                m.hull(pts, "u_agartha", scale=1.5)
            for cx_, cy_, ch_, cr_, tx_, ty_ in (
                (1460 + dx, cy - 160, 120, 18, -18, -10),
                (1540 + dx, cy - 180, 165, 22, -22, 14),
                (1520 + dx, cy + 162, 140, 20, -14, 18),
                (1610 + dx, cy + 194, 195, 24, -24, -12),
                (1640 + dx, cy - 150, 95, 16, -12, 8),
            ):
                pts = [(cx_ + cr_ * math.cos(a), cy_ + cr_ * math.sin(a), dz) for a in np.arange(5) * 2 * math.pi / 5]
                pts.append((cx_ + tx_, cy_ + ty_, dz + ch_))
                m.hull(pts, "u_acryst", scale=1)
            fr_rune = Frame((1636 + dx, cy - 164, dz + 48), 22.0, -18.0)
            m.obox(fr_rune, -14, 14, -44, 44, -56, 78, "u_rune", scale=1)
            for by in (cy - 148, cy + 148):
                m.box(406 + dx, by - 6, dz, 418 + dx, by + 6, dz + 118, "u_iron")
                m.box(400 + dx, by - 12, dz + 118, 424 + dx, by + 12, dz + 144, "u_redlamp", scale=1)
                m.light(412 + dx, by, dz + 168, 320, RED)
            m.light(1580 + dx, cy, dz + 130, 320, VIOLET)

        # Drive collar & tiered Christmas-tree drill bit pointing into the glacier bore!
        zc = dz + 138 + k * 8
        m.cyl((1064 + dx, cy, zc), 0, 0, 46 + k * 6, 110, 8, "u_iron")
        m.cyl((1034 + dx, cy, zc), 0, 0, 58 + k * 6, 26, 8, "u_brass")
        x = 1096 + dx
        for t in range(tiers):
            ra = R * (1.0 - (0.17 if name == "hard" else 0.19) * t)
            if name == "hard" and t % 2 == 1:
                ra *= 1.12
            rb = ra * 0.48
            L = 96
            pts = []
            for ang in np.arange(8) * math.pi / 4 + t * 0.25:
                pts.append((x, cy + ra * math.cos(ang), zc + ra * math.sin(ang)))
                pts.append((x + L, cy + rb * math.cos(ang), zc + rb * math.sin(ang)))
            m.hull(pts, "u_pine", scale=1)
            if name == "med":
                m.cyl((x + 12, cy, zc), 0, 0, ra * 0.72, 14, 8, "u_brass")
            x += 78
        tip = x + 30
        m.hull([(tip + ddx, cy + ddy, zc + ddz) for ddx, ddy, ddz in
                ((0, 0, 0), (36, 0, 0), (18, 18, 0), (18, -18, 0), (18, 0, 18), (18, 0, -18))],
               "u_star" if name != "hard" else "u_redlamp", scale=1)
        m.light(tip + 48, cy, zc + 68, 260, "1.0 0.88 0.46" if name != "hard" else RED)

        # Bore mouth iron arch into the east cliff (X=1668+dx .. 1700+dx)
        for sy in (-1, 1):
            m.box(1668 + dx, cy + sy * 176 - 16, dz, 1700 + dx, cy + sy * 176 + 16, dz + 390, "u_iron")
        m.box(1668 + dx, cy - 192, dz + 362, 1700 + dx, cy + 192, dz + 394, "u_iron")
        m.box(1672 + dx, cy - 176, dz + 352, 1696 + dx, cy + 176, dz + 362, "u_hazard")
        m.light(1780 + dx, cy, dz + 260, 340 if name != "hard" else 280, WARM if name != "hard" else "0.75 0.32 0.72")

        # Distinct localized bay lighting (NO overhead drill signs or gantries!)
        m.light((px0 + px1) / 2, cy, dz + 96, 380, col)
        m.light(520 + dx, cy, dz + 230, 380 if name == "easy" else 310, WARM if name == "easy" else col)
        m.light(780 + dx, cy, z_cab + 68, 300 if name != "hard" else 200, WARM if name != "hard" else RED)


def north_agartha_gate(m):
    """Dark, unlabeled, half-unearthed Agartha monolith portal in the north basalt cliff (Y=3120..4100)."""
    # Rugged dimly lit excavation bridge crossing the north chasm (Y=2500..3120)
    m.box(-160, 2500, -32, 160, 3120, 0, "u_iron", faces={"zp": ("u_deck", 1, 1)})
    for sx in (-1, 1):
        lo, hi = sorted((sx * 144, sx * 160))
        m.box(lo, 2500, 0, hi, 3120, 30, "u_caution")
        for y in range(2540, 3121, 145):
            m.box(lo - 2, y - 8, 0, hi + 2, y + 8, 62, "u_iron")
    for y in (2680, 2940):
        m.box(-64, y - 24, SZ0, 64, y + 24, -32, "u_basalt", scale=2)
    # Faint tripod work lamp at south abutment (bridge fades ominous and dark toward the cliff!)
    lantern_post(m, -142, 2560, 0, h=64, val=180, color=AMBER)

    # Raw rocky excavation terrace carved into the north basalt cliff (Y=3120..4020)
    m.box(-1050, 3120, SZ0, 1050, 4020, 0, "u_basalt", faces={"zp": ("u_basalt", 2, 2)}, scale=2)
    m.box(-1050, 3106, -18, 1050, 3122, 16, "u_caution")
    # Rim caution barricades flanking bridge
    for x0, x1 in ((-980, -170), (170, 980)):
        m.box(x0, 3120, 0, x1, 3132, 220, "clip")
        m.box(x0, 3120, 28, x1, 3130, 44, "u_caution")
        for xp in np.linspace(x0 + 20, x1 - 20, 4):
            m.box(xp - 6, 3118, 0, xp + 6, 3134, 52, "u_iron")

    # Abandoned Workshop excavation gear (crates + tilted tripod lamp!)
    gift_box(m, -480, 3240, 0, 48, 36, 32, "u_ammo", 18)
    gift_box(m, -424, 3256, 0, 42, 34, 28, "u_timber", -12)
    gift_box(m, 510, 3280, 0, 46, 36, 34, "u_ammo", -22)
    m.cyl((460, 3220, 28), 0, 90, 18, 56, 8, "u_drum")
    # Abandoned tripod lamp aimed away at the rock (dim)
    m.box(340, 3240, 0, 352, 3252, 74, "u_iron")
    m.box(336, 3236, 74, 356, 3256, 94, "u_lamp", scale=1)
    m.light(346, 3246, 114, 150, AMBER)

    # Brooding, half-unearthed Cyclopean Agartha Stone Archway (NO GLACIER TITAN SIGN ANYWHERE!)
    m.box(-480, 3560, 0, -210, 3900, 820, "u_agartha", scale=2)
    m.box(210, 3560, 0, 480, 3900, 820, "u_agartha", scale=2)
    # Dormant carved rune inserts on piers (unlit dark basalt glyphs!)
    m.box(-372, 3552, 180, -308, 3560, 560, "u_rune", faces={"yn": ("u_rune", 1, 2)})
    m.box(308, 3552, 180, 372, 3560, 560, "u_rune", faces={"yn": ("u_rune", 1, 2)})
    # Stepped monolithic lintel & crown
    m.box(-520, 3540, 760, 520, 3920, 940, "u_agartha", scale=2)
    m.box(-580, 3520, 920, 580, 3940, 1080, "u_agartha", scale=2)
    m.box(-260, 3500, 1060, 260, 3940, 1190, "u_agartha", scale=2)
    # Dark back wall closing the recessed archway (Y=3840..3940)
    m.box(-220, 3840, 0, 220, 3940, 780, "u_agartha", scale=2)
    # Eroded flanking guardian reliefs emerging from basalt cliff rockfall
    for sx in (-1, 1):
        for k, (w0, w1, z0, z1) in enumerate(((480, 820, 0, 220), (520, 780, 220, 420), (560, 730, 420, 620), (600, 690, 620, 760))):
            a, b = sorted((sx * w0, sx * w1))
            m.box(a, 3600 - k * 14, z0, b, 3920, z1, "u_agartha", scale=2)
    # Rough excavated basalt boulders pressing in around the monolith base & sides
    boulders = [
        (-860, 3520, 220, 190), (-740, 3440, 130, 140), (-560, 3500, 95, 110),
        (880, 3540, 240, 200), (760, 3460, 150, 150), (580, 3510, 100, 120),
        (-340, 3920, 1100, 220), (380, 3900, 1140, 210),
    ]
    for bx, by, bh, br_ in boulders:
        if bh < 400:
            pts = [(bx + br_ * math.cos(a), by + br_ * 0.8 * math.sin(a), -10) for a in np.arange(6) * math.pi / 3]
            pts += [(bx + br_ * 0.45 * math.cos(a + 0.3), by + br_ * 0.4 * math.sin(a + 0.3), bh) for a in np.arange(6) * math.pi / 3]
        else:
            pts = [(bx + br_ * math.cos(a), by + br_ * 0.7 * math.sin(a), bh - 260) for a in np.arange(6) * math.pi / 3]
            pts += [(bx + br_ * 0.5 * math.cos(a + 0.4), by + br_ * 0.5 * math.sin(a + 0.4), bh + 160) for a in np.arange(6) * math.pi / 3]
        m.hull(pts, "u_basalt", scale=2)

    # Dark carved stone threshold slab (NO bright glowing pad while locked!)
    m.box(-200, 3420, 0, 200, 3660, 8, "u_agartha", faces={"zp": ("u_rune", 2, 2)})
    # EXACT trigger_changelevel contract ("titan": X in [-200, 200], Y in [3420, 3660], Z in [0, 180])
    m.ent("trigger_changelevel", {"map": "titan"}, [box(-200, 3420, 0, 200, 3660, 180, "trigger")])

    # ---- Switchable Awakened State (hidden by sv_hub.c while locked, revealed on unlock!)
    glow_br = [
        # Portal veil inside the archway opening
        box(-198, 3740, 16, 198, 3760, 744, "u_aglow", faces={"yn": ("u_aglow", "fit")}),
        # Illuminated keystone sigil
        box(-110, 3530, 780, 110, 3542, 920, "u_aglow", faces={"yn": ("u_aglow", "fit")}),
        # Pier illuminated runes (front + inner faces)
        box(-372, 3546, 180, -308, 3552, 560, "u_arune_on", faces={"yn": ("u_arune_on", 1, 2)}),
        box(308, 3546, 180, 372, 3552, 560, "u_arune_on", faces={"yn": ("u_arune_on", 1, 2)}),
        box(-210, 3620, 220, -204, 3710, 560, "u_arune_on", faces={"xp": ("u_arune_on", 1, 2)}),
        box(204, 3620, 220, 210, 3710, 560, "u_arune_on", faces={"xn": ("u_arune_on", 1, 2)}),
        # Flanking guardian eye sigils
        box(-672, 3578, 360, -612, 3586, 440, "u_aglow", faces={"yn": ("u_aglow", "fit")}),
        box(612, 3578, 360, 672, 3586, 440, "u_aglow", faces={"yn": ("u_aglow", "fit")}),
        # Glowing threshold pad border (only revealed when awakened!)
        box(-200, 3420, 8, 200, 3660, 10, "u_agartha", faces={"zp": ("u_pad_titan", "fit")}),
    ]
    m.ent("func_wall", {"targetname": "titan_gate_glow"}, glow_br)

    # 8 switchable reveal lights with EXPLICIT "style" "32" (NO targetname! OFF when locked, blazing when awakened!)
    for lx, ly, lz, lv, lc in (
        (0, 3680, 360, 1200, VIOLET),
        (0, 3520, 560, 1000, "0.45 0.78 1.0"),
        (0, 3420, 140, 900, VIOLET),
        (-380, 3480, 340, 800, VIOLET),
        (380, 3480, 340, 800, VIOLET),
        (0, 3260, 420, 750, "0.45 0.65 1.0"),
        (-640, 3480, 440, 700, VIOLET),
        (640, 3480, 440, 700, VIOLET),
    ):
        m.light(lx, ly, lz, lv, lc, style=32)

    # Static ambient around dormant gate: ONLY faint cold moonlight rim so dark carved silhouette looms ominously!
    m.light(0, 3360, 1080, 260, MOON)
    m.light(-540, 3180, 620, 180, MOON)
    m.light(540, 3180, 620, 180, MOON)


def atmosphere(m):
    """Sparse, moody cold glacier rim & abyssal depth lighting + subtle distant overlook scale shacks."""
    # High cold moon/aurora bounce accents widely spaced along the giant blue-ice cliffs
    for y in (-1200, 400, 2000, 3600):
        m.light(-3200, y, 1520, 440, CYAN)
        m.light(2100, y, 1520, 380, CYAN)
    # Deep icy abyss glow far beneath the deck & Mech chasm for dramatic vertical depth
    for x, y in ((-1580, -400), (-1580, 1200), (-1580, 2800),
                 (-600, -400), (-600, 1200), (-600, 2800),
                 (800, -400), (800, 1200), (800, 2800)):
        m.light(x, y, -980, 360, DEEP_BLUE)

    # Two small distant warm-windowed quarry watch huts high on the east cliff (epic sense of scale!)
    for yc, zt in ((640, 1060), (1680, 1260)):
        m.box(1960, yc - 90, zt - 16, 2240, yc + 90, zt, "u_timber")
        m.seg((1980, yc - 70, zt - 16), (2220, yc - 70, zt - 220), 16, "u_timber")
        m.seg((1980, yc + 70, zt - 16), (2220, yc + 70, zt - 220), 16, "u_timber")
        m.box(2040, yc - 68, zt, 2220, yc + 68, zt + 96, "u_logwall")
        m.box(2034, yc - 36, zt + 36, 2040, yc + 36, zt + 76, "u_window", faces={"xn": ("u_window", "fit")})
        m.hull([(2020, yc - 78, zt + 96), (2240, yc - 78, zt + 96), (2130, yc - 78, zt + 150),
                (2020, yc + 78, zt + 96), (2240, yc + 78, zt + 96), (2130, yc + 78, zt + 150)], "u_timber", top="u_snow")
        m.light(2000, yc, zt + 62, 200, WARM)


def spawns_and_safety(m):
    # Starts INSIDE the cozy classic Santa's Workshop cabin facing straight north toward the reveal tunnel!
    m.ent("info_player_start", {"origin": "0 -2240 984", "angle": "90"})
    for x, y in ((-100, -2280), (100, -2280), (-100, -2140), (100, -2140)):
        m.ent("info_player_coop", {"origin": "%d %d 984" % (x, y), "angle": "90"})
    # Abyss safety net returns players cleanly inside the cabin
    m.ent("info_teleport_destination", {"targetname": "rim_return", "origin": "0 -2160 984", "angle": "90"})
    m.ent("trigger_teleport", {"target": "rim_return"}, [box(-4180, -2980, -1190, 4180, 5180, -1080, "trigger")])


def verify_lift_corridor(m):
    """Programmatically assert NO static brush penetrates the swept akira_lift body or +220 u headroom corridor."""
    hits = []
    # Quick exact check: sample 3x3x3 interior points inside each swept volume against brush half-spaces (eq[:,:3]·p + eq[:,3] < 0)
    for t in np.linspace(0.0, 1.0, 41):
        y0_t = LIFT_Y0 + LIFT_DY * t + 3.0
        y1_t = LIFT_Y1 + LIFT_DY * t - 3.0
        z_top = 960.0 + LIFT_DZ * t
        vols = [
            ("body", -200.0, y0_t, z_top - 52.0, 200.0, y1_t, z_top + 1.0),
            ("head", -200.0, y0_t, z_top + 2.0, 200.0, y1_t, z_top + 216.0),
        ]
        if 0.22 <= t <= 0.82:
            vols.append(("corridor", -228.0, y0_t, z_top + 48.0, 228.0, y1_t, z_top + 216.0))
        for kind, cx0, cy0, cz0, cx1, cy1, cz1 in vols:
            xs = np.linspace(cx0, cx1, 5)
            ys = np.linspace(cy0, cy1, 5)
            zs = np.linspace(cz0, cz1, 4)
            pts = np.array([(x, y, z) for x in xs for y in ys for z in zs])
            for tag, (x0, y0, z0, x1, y1, z1), eqs in m.aabbs:
                if x1 <= cx0 or x0 >= cx1 or y1 <= cy0 or y0 >= cy1 or z1 <= cz0 or z0 >= cz1:
                    continue
                if np.any(np.all(pts @ eqs[:, :3].T + eqs[:, 3] < -1e-3, axis=1)):
                    hits.append((kind, round(float(t), 2), tag, (x0, y0, z0, x1, y1, z1)))
    if hits:
        for h in hits[:15]:
            print("LIFT CORRIDOR COLLISION:", h, file=sys.stderr)
        sys.exit("FATAL: %d static brush collisions in swept akira_lift corridor" % len(hits))


def verify_lights_clear_of_mech(m):
    """Assert NO light entity sits inside any Santa Mech convex hull."""
    bad = []
    for lp in m.light_pts:
        p = np.array(lp, dtype=float)
        for (x0, y0, z0, x1, y1, z1), eqs in m.mech_eqs:
            if not (x0 - 2 <= p[0] <= x1 + 2 and y0 - 2 <= p[1] <= y1 + 2 and z0 - 2 <= p[2] <= z1 + 2):
                continue
            if np.all(eqs[:, :3] @ p + eqs[:, 3] < 2.0):
                bad.append((lp, (x0, y0, z0, x1, y1, z1)))
    if bad:
        for item in bad[:10]:
            print("LIGHT INSIDE MECH:", item, file=sys.stderr)
        sys.exit("FATAL: %d lights inside Santa Mech hulls" % len(bad))


def build():
    m = Map()
    C = Cliffs(m.rng)
    shell(m)
    build_cliffs(m, C)
    cabin(m)
    lift_and_track(m)
    backup_stair(m)
    staging_deck(m)
    santa_mech_drydock(m)
    sleigh_bays(m)
    north_agartha_gate(m)
    atmosphere(m)
    spawns_and_safety(m)
    verify_lift_corridor(m)
    verify_lights_clear_of_mech(m)
    head = (
        '{\n"classname" "worldspawn"\n'
        '"message" "Workshop Hub"\n'
        '"worldtype" "0"\n'
        '"wad" "hub.wad;lobby.wad"\n'
        '"sky" "hub_aurora"\n'
        '"_minlight" "6"\n'
        '"_dirt" "1"\n'
        '"_dirtdepth" "384"\n'
        '"_dirtgain" "0.9"\n'
        '"_sunlight" "34"\n'
        '"_sunlight_color" "0.48 0.68 1.0"\n'
        '"_sun_mangle" "-35 -42 0"\n'
        '"_sunlight2" "14"\n'
        '"_sunlight2_color" "0.35 0.58 0.90"\n'
    )
    text = head + "\n".join(m.B) + "\n}\n" + "\n".join(m.E + m.L) + "\n"
    for forbidden in ("u_s_titan", "GLACIER TITAN", "u_s_easy", "u_s_med", "u_s_hard", "hub_santa_mech"):
        assert forbidden not in text, "Forbidden token found: %s" % forbidden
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
    ap.add_argument("--full-vis", action="store_true")
    a = ap.parse_args()
    text, m = build()
    Path(a.out).write_text(HEADER + text)
    print("wrote %s: %d world brushes, %d entities, %d lights" % (a.out, len(m.B), len(m.E), len(m.L)))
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
    pts = work / (stem.stem + ".pts")
    if pts.exists():
        pts.unlink()
    times = {}
    times["qbsp"] = run([q("qbsp"), "-bsp2", "-threads", "4", "-wadpath", str(work), str(stem)], work / "qbsp.log")
    qlog = (work / "qbsp.log").read_text()
    if re.search(r"\bleak(ed)?\b", qlog, re.I) or pts.exists():
        sys.exit("LEAK in qbsp: see %s and %s" % (work / "qbsp.log", pts))
    times["vis"] = run([q("vis"), "-threads", "4"] + ([] if a.full_vis else ["-fast"]) + [str(bsp)], work / "vis.log")
    times["light"] = run([q("light"), "-threads", "4", "-bounce", "1", "-extra", str(bsp)], work / "light.log")
    Path(a.bsp_out).mkdir(parents=True, exist_ok=True)
    dest = Path(a.bsp_out) / "workhub.bsp"
    dest.write_bytes(bsp.read_bytes())
    lit = bsp.with_suffix(".lit")
    if lit.exists():
        (Path(a.bsp_out) / "workhub.lit").write_bytes(lit.read_bytes())
    print("bsp -> %s (%d bytes); qbsp %.1fs vis %.1fs light %.1fs" % (dest, dest.stat().st_size, times["qbsp"], times["vis"], times["light"]))


if __name__ == "__main__":
    main()
