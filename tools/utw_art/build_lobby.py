#!/usr/bin/env python3
"""Writes and compiles the workshop lift lobby: tests/maps/workhub.map (and run/id1/maps/workhub.bsp).

    uv run --with pillow --with numpy --with scipy python tools/utw_art/build_lobby.py \
        --variant A|B [--out tests/maps/workhub.map] [--compile] [--bsp-out dir]

The six trigger_changelevel volumes, the co-op starts and the original lights are read verbatim from the
existing map (everything after worldspawn) and written back unchanged; only worldspawn is generated. The
lobby is a level loading deck (the 1024 x 1024 floor, z 0) on a colossal diagonal mine-lift incline, all
static: a sloped bed with rails, red and green pipes, ties, tunnel arches and cold lights, a dark Titan
gate with two lamps at the north edge, a timber operator cabin and a winch on the landing beside it.
Variant A rises straight away from the deck (north); variant B crosses the view diagonally, left to right.

--compile builds a texture wad (lobby_textures.py) next to the stock-texture wad (tests/maps/pak-textures-to-wad.py),
then runs ericw-tools qbsp, vis and light (2.0 alpha with Embree, tools/giant/ericw-tools.nix; set ERICW to its bin dir).
"""
import argparse
import math
import os
import re
import subprocess
import sys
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
    SIZE = {"u_window": (64, 64), "u_wreath": (64, 64), "u_lamp": (64, 64), "u_s_titan": (256, 64)}
    SIZE.update({n: (256, 64) for n in ("u_s_karst", "u_s_flight", "u_s_vault", "u_s_holdout", "u_s_worm")})

    def t(k):
        v = f.get(k)
        name = v[0] if v else tex
        if k[0] in "xy" and name == "u_bulbs":  # bulbs keep their size, aligned to the strip's top
            return (name, 1, 1, 0, z1)
        if v is None:
            return (tex, scale, scale, 0, 0)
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


# ---------------------------------------------------------------- the map
DEG = math.pi / 180


HEADER = """// The coop hub ("Workshop hub"): a lobby with portals. Stock entities only; the portals are
// trigger_changelevel volumes whose "map" is a name the engine reserves (Quake/sv_hub.c):
//   karst_new, vaults_new, holdout_new, worm_new, flight_first, titan (see docs/coop.md)
// GENERATED by tools/utw_art/build_lobby.py (worldspawn, decor and extra lights); the triggers, co-op
// starts and the original lights are copied unchanged from the b6c75d98 map. Do not hand-edit the
// worldspawn: change the script and regenerate.
// Build: ERICW=<ericw-tools 2.0 bin> uv run --with pillow --with numpy --with scipy python \\
//          tools/utw_art/build_lobby.py --variant A --compile      (qbsp + vis + light; textures from the stock
//          pak plus tools/utw_art/lobby_textures.py). Plain nixpkgs ericw-tools 0.18.1 qbsp also compiles it, unlit.
"""


def parse_entities(text):
    """Top-level { } blocks as strings, brace depth aware, comments dropped."""
    text = re.sub(r"//[^\n]*", "", text)
    out, depth, start = [], 0, None
    for i, ch in enumerate(text):
        if ch == "{":
            if depth == 0:
                start = i
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                out.append(text[start:i + 1])
    return out


def build(variant, src_text):
    ents = parse_entities(src_text)
    keep = ents[1:]  # worldspawn is regenerated; the triggers, starts and original lights are verbatim
    A = variant == "A"
    B = []  # world brushes
    lights = []

    def light(x, y, z, val, color=None, extra=""):
        s = '{\n"classname" "light"\n"origin" "%d %d %d"\n"light" "%d"\n' % (round(x), round(y), round(z), val)
        if color:
            s += '"_color" "%s"\n' % color
        s += extra + "}"
        lights.append(s)

    COLD, WARM, RED, GREEN = "0.55 0.72 1.0", "1.0 0.72 0.35", "1.0 0.25 0.2", "0.4 1.0 0.5"

    # --- hall shell (sealed). interior box, walls 64 thick
    if A:
        X0, X1, Y0, Y1 = -1100, 1100, -640, 2600
    else:
        X0, X1, Y0, Y1 = -1500, 1500, -640, 3000
    Z0, Z1 = -160, 1900
    T = 64
    wall = ("u_shaft", 2.0)
    B += [
        box(X0 - T, Y0 - T, Z0 - T, X1 + T, Y1 + T, Z0, "u_slope", scale=2),  # floor
        box(X0 - T, Y0 - T, Z1, X1 + T, Y1 + T, Z1 + T, "u_shaft", scale=2),  # ceiling
        box(X0 - T, Y0 - T, Z0, X0, Y1 + T, Z1, wall[0], scale=wall[1]),
        box(X1, Y0 - T, Z0, X1 + T, Y1 + T, Z1, wall[0], scale=wall[1]),
        box(X0, Y0 - T, Z0, X1, Y0, Z1, wall[0], scale=wall[1]),
        box(X0, Y1, Z0, X1, Y1 + T, Z1, wall[0], scale=wall[1]),
    ]

    # --- the deck: plinth from the hall floor, the 1024 plate (z 0 is the walking surface), hazard rim
    B.append(box(-528, -528, Z0, 528, 528, -16, "u_slope", scale=2))
    B.append(box(-528, -528, -16, 528, 528, 0, "u_deck", scale=1))
    # low parapet (visible) and a tall clip wall above it so nobody climbs over; the north edge too
    HZ = 36
    for (a, b, c, d) in ((-528, -528, 528, -512), (-528, 512, 528, 528), (-528, -512, -512, 512), (512, -512, 528, 512)):
        B.append(box(a, b, 0, c, d, HZ, "u_hazard", scale=1))
        B.append(box(a, b, HZ, c, d, 220, "clip"))
    # corner posts, candy striped, with a brass cap and a bulb lamp
    posts = [(-512, -512), (512, -512), (-512, 512), (512, 512)]
    for x, y in posts:
        B.append(box(x - 14, y - 14, 0, x + 14, y + 14, 150, "u_candy", scale=1))
        B.append(box(x - 20, y - 20, 150, x + 20, y + 20, 166, "u_brass"))
        light(x, y - (24 if y > 0 else -24) * 0, 190, 200, WARM)
    # strings of bulbs: low along the south, east and west parapets (inner face), swags between post tops
    for x0, y0, x1, y1 in ((-500, -508, 500, -504), (-500, 504, 500, 508)):
        B.append(box(x0, y0, 14, x1, y1, 30, "u_bulbs", scale=1))
    for x0, y0, x1, y1 in ((-508, -500, -504, 500), (504, -500, 508, 500)):
        B.append(box(x0, y0, 14, x1, y1, 30, "u_bulbs", scale=1))
    sag = 28
    for (p, q) in ((posts[0], posts[1]), (posts[2], posts[3]), (posts[0], posts[2]), (posts[1], posts[3])):
        pts = [(p[0] + (q[0] - p[0]) * k / 4, p[1] + (q[1] - p[1]) * k / 4, 170 - sag * math.sin(math.pi * k / 4)) for k in range(5)]
        for a, b in zip(pts, pts[1:]):
            B.append(seg(a, b, 6, "u_bulbs"))
    for k in range(-3, 4):
        light(k * 150, -500, 60, 110, WARM)
        light(-500, k * 150, 60, 110, WARM)
        light(500, k * 150, 60, 110, WARM)

    # --- portal gate signs (on top of the original lintels at z 160-176): face, box footprint, texture
    signs = [
        ("u_s_karst", (-368, 336, -144, 352), "yn"),
        ("u_s_flight", (144, 336, 368, 352), "yn"),
        ("u_s_vault", (-496, -176, -480, 48), "xp"),
        ("u_s_holdout", (480, -176, 496, 48), "xn"),
        ("u_s_worm", (480, -496, 496, -272), "xn"),
    ]
    for tex, (x0, y0, x1, y1), side in signs:
        w = max(x1 - x0, y1 - y0)
        faces = {side: (tex, "fit")}
        B.append(box(x0, y0, 176, x1, y1, 232, "u_gate", faces=faces))

    # --- the north edge: Titan gate on the landing, between the two rails of the incline
    LY = 540  # gate plane
    B.append(box(X0, 528, Z0, X1, 900, 0, "u_deck", scale=2))  # landing (z 0)
    B.append(box(-304, LY, 0, -256, LY + 48, 330, "u_gate", scale=2))
    B.append(box(256, LY, 0, 304, LY + 48, 330, "u_gate", scale=2))
    B.append(box(-304, LY, 250, 304, LY + 48, 330, "u_gate", scale=2))
    B.append(box(-256, LY + 24, 0, 256, LY + 48, 250, "u_gate", scale=2))  # the dark door itself, recessed
    B.append(box(-304, LY - 12, 0, 304, LY, 14, "u_hazard"))  # sill
    B.append(box(-150, LY - 8, 254, 150, LY, 329, "u_gate", faces={"yn": ("u_s_titan", "fit")}))
    for sx in (-1, 1):  # the two completion lamps, unlit state: dull red lens, small glow
        B.append(box(sx * 280 - 20, LY - 14, 150, sx * 280 + 20, LY, 190, "u_gate", faces={"yn": ("u_lamp", "fit")}))
        light(sx * 280, LY - 40, 170, 90, RED)
    light(0, LY - 60, 200, 170, "0.5 0.6 1.0")

    # --- operator cabin (west of the gate on the landing) and winch (east)
    cx0, cx1, cy0, cy1, ch = -1000, -720, 580, (800 if A else 700), 176
    cm = (cx0 + cx1) / 2
    B.append(box(cx0, cy0, 0, cx1, cy1, ch, "u_timber", scale=1))
    # glowing windows, door, wreath, candy fascia on the south face (y = cy0), pushed 4 units out
    for wx in (cx0 + 60, cx1 - 60):
        B.append(box(wx - 28, cy0 - 5, 80, wx + 28, cy0, 140, "u_window", faces={"yn": ("u_window", "fit")}))
    B.append(box(cm - 20, cy0 - 4, 0, cm + 20, cy0, 96, "u_tie"))
    B.append(box(cm - 28, cy0 - 5, 106, cm + 28, cy0, 162, "u_wreath", faces={"yn": ("u_wreath", "fit")}))
    B.append(box(cx0 - 24, cy0 - 20, ch - 14, cx1 + 24, cy0 - 4, ch + 8, "u_candy", scale=1))  # fascia
    roof = [(cx0 - 24, cy0 - 24, ch + 6), (cx1 + 24, cy0 - 24, ch + 6), (cx0 - 24, cy1 + 16, ch + 6), (cx1 + 24, cy1 + 16, ch + 6),
            (cx0 - 24, (cy0 + cy1) / 2, ch + 78), (cx1 + 24, (cy0 + cy1) / 2, ch + 78)]
    B.append(hull(roof, "u_tie", scale=1))
    B.append(box(cx0 - 30, cy0 - 26, ch - 14, cx0 - 24, cy0 + 40, ch + 8, "u_candy"))
    # bulb strip along the eave and down the cabin's corner
    B.append(box(cx0 - 20, cy0 - 24, ch - 22, cx1 + 20, cy0 - 20, ch - 14, "u_bulbs"))
    light(cx0 + 60, 556, 100, 260, WARM)
    light(cx1 - 60, 556, 100, 260, WARM)
    light(cm, 556, 210, 160, WARM)
    # a candy-striped lamp pole and a bulb string from the cabin eave to the gate pillar
    B.append(box(-676, 556, 0, -656, 576, 220, "u_candy"))
    B.append(box(-682, 550, 220, -650, 582, 232, "u_brass"))
    light(-666, 540, 240, 160, WARM)
    for k in range(5):
        a = np.array([cx1 + 24, cy0 - 22, ch - 16]) * (1 - k / 5) + np.array([-304, LY - 12, 320]) * (k / 5)
        b = np.array([cx1 + 24, cy0 - 22, ch - 16]) * (1 - (k + 1) / 5) + np.array([-304, LY - 12, 320]) * ((k + 1) / 5)
        a[2] -= 30 * math.sin(math.pi * k / 5)
        b[2] -= 30 * math.sin(math.pi * (k + 1) / 5)
        B.append(seg(a, b, 6, "u_bulbs"))
    # winch: frame, big drum wrapped in cable, brass flanges, a spoked wheel, A-frame legs
    wx, wy, wz = 860, 660, 118
    B.append(box(wx - 160, 580, 0, wx + 160, 760, 28, "u_tie"))
    for sx in (-1, 1):
        B.append(hull([(wx + sx * 118 - 14, 600, 28), (wx + sx * 118 + 14, 600, 28), (wx + sx * 118 - 14, 720, 28), (wx + sx * 118 + 14, 720, 28),
                       (wx + sx * 118 - 10, 660, 150), (wx + sx * 118 + 10, 660, 150)], "u_rail"))
    B.append(cyl((wx, wy, wz), 0, 0, 80, 210, 12, "u_cable"))
    for sx in (-1, 1):
        B.append(cyl((wx + sx * 112, wy, wz), 0, 0, 108, 18, 12, "u_brass"))
    B.append(cyl((wx + 140, wy, wz), 0, 0, 74, 14, 8, "u_brass"))
    for k in range(4):  # spokes of the drive wheel
        ang = k * math.pi / 4
        B.append(seg((wx + 148, wy - math.cos(ang) * 70, wz - math.sin(ang) * 70), (wx + 148, wy + math.cos(ang) * 70, wz + math.sin(ang) * 70), 12, "u_brass"))
    light(wx, wy - 70, 200, 220, WARM)

    # --- the incline (all static): a bed with rails, ties, pipes, collars, arches, cold lights, a head wheel
    if A:
        fr = Frame((0, 640, 0), 90, 38)
        Wd, L = 620, 2300
    else:
        fr = Frame((-929, 858, 0), 55, 38)
        Wd, L = 450, 2200
    # bed wedge: top plane through the frame, bottom at the hall floor
    top = [fr.pt(a, b, 0) for a in (0, L) for b in (-Wd, Wd)]
    B.append(hull(top + [(p[0], p[1], Z0) for p in top], "u_slope", scale=2))
    B.append(fr.obox(-40, L, -Wd - 30, -Wd, -200, 60, "u_slope", scale=2))  # curbs
    B.append(fr.obox(-40, L, Wd, Wd + 30, -200, 60, "u_slope", scale=2))
    for a in range(60, L, 128):  # ties
        B.append(fr.obox(a, a + 44, -Wd + 40, Wd - 40, 0, 20, "u_tie"))
    for sb in (-1, 1):  # the two rails, wide gauge
        B.append(fr.obox(0, L, sb * Wd * 0.58 - 16, sb * Wd * 0.58 + 16, 20, 56, "u_rail", top="u_rail"))
    # the cable between the rails with rollers
    B.append(fr.obox(0, L, -7, 7, 20, 34, "u_cable"))
    for a in range(200, L, 360):
        B.append(fr.obox(a, a + 28, -26, 26, 20, 40, "u_brass"))
    # pipes: red on the left, green on the right (as seen going uphill), big and a thin pair, with brass collars
    for sb, tex in ((-1, "u_pipe_r"), (1, "u_pipe_g")):
        for rad, off in ((54, 0.8), (26, 0.92)):
            c = fr.pt(L / 2, sb * Wd * off, rad + 10)
            B.append(cyl(c, math.degrees(math.atan2(fr.u[1], fr.u[0])), 38, rad, L, 10, tex, spin=0.2))
            for a in range(120 if rad > 40 else 300, L, 256):
                B.append(cyl(fr.pt(a, sb * Wd * off, rad + 10), math.degrees(math.atan2(fr.u[1], fr.u[0])), 38, rad + 9, 26, 10, "u_brass", spin=0.2))
    # tunnel arches every 480 with cold luminaires
    for a in range(300, L, 480):
        for sb in (-1, 1):
            B.append(fr.obox(a - 20, a + 20, sb * (Wd - 10) - 20, sb * (Wd - 10) + 20, 0, 560, "u_rail", scale=1))
        B.append(fr.obox(a - 24, a + 24, -Wd, Wd, 540, 590, "u_rail", scale=1))
        B.append(fr.obox(a - 60, a + 60, -90, 90, 520, 540, "u_panel"))
        p = fr.pt(a, 0, 480)
        light(p[0], p[1], p[2], 900, COLD)
        p = fr.pt(a, 0, 120)
        light(p[0], p[1], p[2], 420, COLD)
        for sb in (-1, 1):
            p = fr.pt(a, sb * Wd * 0.58, 160)
            light(p[0], p[1], p[2], 240, WARM)
    for a in range(120, L, 240):
        for sb in (-1, 1):
            p = fr.pt(a, sb * Wd * 0.3, 150)
            light(p[0], p[1], p[2], 380, COLD)
    for sb in (-1, 1):
        B.append(fr.obox(0, L, sb * (Wd - 8) - 4, sb * (Wd - 8) + 4, 40, 56, "u_bulbs"))
    # head wheel and house at the top
    hw = fr.pt(L - 90, 0, 220)
    B.append(cyl(hw, math.degrees(math.atan2(fr.v[1], fr.v[0])), 0, 200, 260, 14, "u_brass"))
    B.append(cyl(hw, math.degrees(math.atan2(fr.v[1], fr.v[0])), 0, 70, 320, 8, "u_rail"))
    p = fr.pt(L - 150, 0, 520)
    light(p[0], p[1], p[2], 1000, COLD)
    # a few lights over the deck and the gate foot: cold from above, as if from the shaft
    for x, y in ((-300, 0), (300, 0), (0, 250), (0, -250)):
        light(x, y, 420, 650, COLD)
        B.append(box(x - 40, y - 40, 410, x + 40, y + 40, 420, "u_panel"))
    light(0, 650, 360, 650, COLD)
    light(0, -560, 200, 300, COLD)
    # south wall: a banner band so the reverse view is not a blank wall
    B.append(box(-360, Y0 + 2, 40, 360, Y0 + 8, 90, "u_candy", scale=1))
    B.append(box(-360, Y0 + 8, 90, 360, Y0 + 12, 100, "u_bulbs"))
    light(0, Y0 + 80, 100, 220, WARM)
    for sx in (-1, 1):  # a candy-striped frame round the way down, so the return view has a landmark
        B.append(box(sx * 230 - 24, Y0 + 2, 0, sx * 230 + 24, Y0 + 50, 300, "u_candy"))
        B.append(box(sx * 230 - 30, Y0 + 2, 300, sx * 230 + 30, Y0 + 56, 316, "u_brass"))
        light(sx * 230, Y0 + 90, 220, 200, WARM)
    B.append(box(-254, Y0 + 2, 300, 254, Y0 + 50, 340, "u_candy"))
    B.append(box(-230, Y0 + 50, 296, 230, Y0 + 54, 306, "u_bulbs"))

    head = ('{\n"classname" "worldspawn"\n"message" "Workshop hub"\n"worldtype" "0"\n"wad" "hub.wad;lobby.wad"\n'
            '"_minlight" "28"\n"_dirt" "1"\n"_dirtdepth" "256"\n"_dirtgain" "1"\n')
    return head + "\n".join(B) + "\n}\n" + "\n".join(keep + lights) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--variant", choices="AB", default="A")
    ap.add_argument("--src-rev", default="b6c75d98", help="revision whose workhub.map supplies the verbatim triggers, starts and lights")
    ap.add_argument("--out", default=str(REPO / "tests/maps/workhub.map"))
    ap.add_argument("--compile", action="store_true")
    ap.add_argument("--bsp-out", default=str(REPO / "run/id1/maps"))
    ap.add_argument("--work", default="/tmp/utw-art/hub")
    ap.add_argument("--fast-vis", action="store_true", help="vis -fast, for blockout iterations; the final map gets the full vis")
    a = ap.parse_args()
    text = subprocess.run(["git", "-C", str(REPO), "show", a.src_rev + ":tests/maps/workhub.map"], check=True, capture_output=True, text=True).stdout
    m = build(a.variant, text)
    Path(a.out).write_text(HEADER + m)
    print("wrote", a.out, len(m))
    if a.compile:
        work = Path(a.work)
        work.mkdir(parents=True, exist_ok=True)
        pak = REPO / "run/id1/pak0.pak"
        subprocess.run([sys.executable, str(REPO / "tests/maps/pak-textures-to-wad.py"), str(pak), str(work / "hub.wad")], check=True)
        subprocess.run([sys.executable, str(THIS / "lobby_textures.py"), str(pak), str(work / "lobby.wad")], check=True)
        tools = Path(os.environ.get("ERICW", ""))
        q = lambda n: str(tools / n) if os.environ.get("ERICW") else n
        stem = work / Path(a.out).name
        if Path(a.out).resolve() != stem.resolve():
            stem.write_text(Path(a.out).read_text())
        bsp = stem.with_suffix(".bsp")
        for name, cmd in (("qbsp", [q("qbsp"), "-threads", "4", "-wadpath", str(work), str(stem)]),
                          ("vis", [q("vis"), "-threads", "4"] + (["-fast"] if a.fast_vis else []) + [str(bsp)]),
                          ("light", [q("light"), "-threads", "4", "-extra4", str(bsp)])):
            with open(work / (name + ".log"), "w") as log:
                subprocess.run(cmd, check=True, stdout=log, stderr=subprocess.STDOUT)
        Path(a.bsp_out).mkdir(parents=True, exist_ok=True)
        dest = Path(a.bsp_out) / "workhub.bsp"
        dest.write_bytes(bsp.read_bytes())
        lit = bsp.with_suffix(".lit")
        if lit.exists():  # coloured lights make light write a .lit that the engine loads beside the bsp
            (Path(a.bsp_out) / "workhub.lit").write_bytes(lit.read_bytes())
        print("bsp ->", dest)


if __name__ == "__main__":
    main()
