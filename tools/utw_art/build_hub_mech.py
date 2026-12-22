#!/usr/bin/env python3
"""Bakes the docked Santa mech of the workshop hub: Misc/vq_pak/progs/hub/santa_mech.mdl (+ _0.png, _0_glow.png).

    uv run --with pillow --with numpy --with scipy python tools/utw_art/build_hub_mech.py [--out dir]

The rig (Forge/Frame, the riveted boiler suit with saw arm, helm and beard) is adapted from the colossus
branch's tools/giant/{foundry,rigid_titan,duel_models}.py, reduced to one heroic standing pose (the idle pose
of foundry.build()). The mech is scaled so its boots stand on z = 0 and the hat crest reaches z = 2400, centred
in XY on 0,0 and facing local +X, so angles[1] turns it. The atlas is 12 materials in a 4 x 3 grid of 64 px
cells (see the material names below); the glow atlas holds the lamps and the visor.
"""
import argparse
import struct
import sys
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "Misc/workshop_assets"))
import mdltool  # noqa: E402

HEIGHT = 2400.0
RED, GOLD, IRON, WHITE, LAMP, STRIPE, VENT, WINE, EYE, FROST, STEEL, CHAIN = range(12)


def rotation(axis, angle):
    c, s = np.cos(np.radians(angle)), np.sin(np.radians(angle))
    a, b = (axis + 1) % 3, (axis + 2) % 3
    r = np.eye(3)
    r[a, a] = r[b, b] = c
    r[a, b], r[b, a] = -s, s
    return r


@dataclass
class Frame:
    origin: np.ndarray
    axes: np.ndarray

    def __call__(self, p):
        return np.array(p) @ self.axes.T + self.origin

    def move(self, x=0, y=0, z=0, *, yaw=0, pitch=0, roll=0):
        return Frame(self([x, y, z]), self.axes @ rotation(2, yaw) @ rotation(1, pitch) @ rotation(0, roll))


class Forge:
    def __init__(self):
        self.points, self.uv, self.faces, self.parts = [], [], [], {}

    def group(self, name):
        self.parts[name] = len(self.points)

    def panel(self, v, mat):
        start = len(self.points)
        self.points.extend(v)
        self.faces.append((start, start + 1, start + 2))
        if len(v) == 4:
            self.faces.append((start, start + 2, start + 3))
        for u, w in [(2, 61), (61, 61), (61, 2), (2, 2)][: len(v)]:
            self.uv.append((mat % 4 * 64 + u, mat // 4 * 64 + w))

    def lathe(self, frame, profile, n=10, aspect=1, offset=0):
        # Each profile row is (height, radius, finish to the next ring).
        angles = (np.arange(n) + 0.5) * np.pi * 2 / n
        rings = [frame(np.column_stack([np.cos(angles) * r + offset * z, np.sin(angles) * r * aspect, np.full(n, z)])) for z, r, _ in profile]
        for i, (_, _, m) in enumerate(profile[:-1]):
            for j in range(n):
                self.panel([rings[i][j - 1], rings[i][j], rings[i + 1][j], rings[i + 1][j - 1]], m)
        for idx, sign in [(0, -1), (-1, 1)]:
            ring = rings[idx][::sign]
            for j in range(1, n - 1):
                self.panel([ring[0], ring[j], ring[j + 1]], profile[idx][2])
                if profile[idx][2] == FROST:
                    for k, a in enumerate(angles[::sign][[0, j, j + 1]]):
                        self.uv[-3 + k] = (96 + 30 * np.cos(a), 160 + 30 * np.sin(a))

    def bearing(self, f, r, depth, mat=GOLD):
        self.lathe(f, [(-depth, r * 0.84, IRON), (0, r, mat), (depth * 0.55, r * 0.85, IRON), (depth * 0.68, r * 0.65, STEEL),
                       (depth * 0.85, r * 0.47, mat), (depth, r * 0.35, IRON)], 10)

    def build(self, key):
        lean, twist, arm, fore, sweep, blade, guard, nod = key
        base = Frame(np.zeros(3), np.eye(3))
        lathe = self.lathe
        for side in (-1, 1):
            self.group("boot" + str(side))
            boot = base.move(3 * side, side * 11, yaw=side * 12)
            lathe(boot.move(2), [(0, 12, IRON), (2, 12, STEEL), (3, 11.7, STRIPE), (5, 11.2, IRON), (7, 9, RED), (9, 6, IRON)], 10, 0.67, -0.30)
            leg = boot.move(z=7, pitch=9)
            lathe(leg, [(0, 6, IRON), (3, 7, GOLD), (4, 7, RED), (11, 6.1, WINE), (12, 6.6, STEEL), (14, 6, IRON)], 10, 1.13)
            self.bearing(leg.move(y=side * 6, z=11, roll=-90 * side), 4, 2)
            lathe(leg.move(x=5.3, z=10, pitch=83), [(-2, 5, IRON), (1, 5, RED), (2, 4, VENT)], 8, 1.25)
            lathe(leg.move(z=12, pitch=-24, roll=side * 17), [(0, 4.6, IRON), (3, 5, STEEL), (4, 5.8, WINE), (11, 6, IRON), (14, 5, IRON)], 8)
        self.group("waist")
        lathe(base, [(24, 9, IRON), (26, 12, WINE), (29, 13, GOLD), (30.5, 13, IRON), (34, 11, IRON), (36, 9, STEEL)], 12, 1.28)
        self.bearing(base.move(12, 0, 30, pitch=90), 4, 1.8)
        chest = base.move(z=32, pitch=lean, yaw=twist)
        self.group("boiler")
        lathe(chest, [(-2, 10, IRON), (1, 12.4, GOLD), (2, 12.8, WINE), (4, 14, RED), (12, 14.8, RED), (17, 13.3, GOLD), (18, 12.8, WHITE),
                      (20, 10, IRON), (21, 8, IRON)], 14, 1.13)
        for side in (-1, 1):
            stack = chest.move(-11, side * 9, 5, pitch=-12)
            lathe(stack, [(0, 4, IRON), (9, 4, VENT), (14, 3.6, GOLD), (16, 3.8, IRON), (20, 3, STEEL), (21, 3.6, IRON), (22, 3.6, LAMP)], 8)
            for i in range(3):
                lathe(chest.move(6, side * 12, 6 + i * 3, roll=-side * 68), [(0, 1, IRON), (2, 1, GOLD), (3, 0.65, LAMP)], 6)
        hatch = chest.move(13, 0, 10, pitch=90)
        lathe(hatch, [(-3, 8, IRON), (1, 8.3, GOLD), (2, 7, IRON), (2.6, 6, LAMP)], 12)
        for j in range(-2, 3):
            lathe(hatch.move(0, j * 2.1, 3.3, pitch=90), [(-5.8, 0.52, IRON), (5.8, 0.52, STEEL)], 6)
        self.group("helm")
        head = chest.move(5, 0, 22, pitch=nod - lean * 0.6, yaw=-twist * 0.7)
        lathe(head, [(-5, 6, IRON), (-2, 7, STEEL), (1, 8, IRON), (6, 8.5, WINE), (9, 7, IRON)], 12)
        for side in (-1, 1):
            self.bearing(head.move(0, side * 7.3, 2, roll=-90 * side), 3.7, 1.5)
            eye = head.move(7.6, side * 3, 3, pitch=91, yaw=side * 19)
            lathe(eye, [(-1, 1.4, IRON), (0.8, 1.25, EYE)], 8, 2.15)
            lathe(head.move(7.5, side * 3, 5, roll=side * 108), [(-3.4, 1.5, WHITE), (3, 1, WHITE)], 6)
        for j in range(-3, 4):
            beard = head.move(8 - abs(j) * 0.86, 2.05 * j, 0.4, pitch=-19, roll=j * 2)
            lathe(beard, [(-12 + abs(j) * 2, 0.42, WHITE), (-6 + abs(j), 1.54, WHITE), (0, 1.85, WHITE)], 6)
        lathe(head.move(8.5, 0, 1, pitch=93), [(-1, 2, GOLD), (2.3, 1.4, GOLD)], 8)
        lathe(head.move(z=6), [(0, 9.3, WHITE), (3, 9.3, RED), (7, 7, RED), (10, 4, WINE), (11, 2, WINE)], 12, 1, -0.45)
        lathe(head.move(-5, 0, 16, pitch=-110), [(-1, 3.4, RED), (6, 1.5, WHITE)], 8)
        lathe(head.move(-11, 0, 14), [(-3, 1, WHITE), (-1, 3, WHITE), (1, 3, WHITE), (3, 1, WHITE)], 8)
        for side in (-1, 1):
            self.group("pauldron" + str(side))
            shoulder = chest.move(0, side * 17, 12)
            lathe(shoulder.move(roll=-side * 17), [(-6, 8, IRON), (-4, 10, GOLD), (-2, 10.5, RED), (4, 10, RED), (8, 7.5, WINE), (9, 5.2, GOLD), (10, 4, VENT)], 12, 1.02)
            badge = shoulder.move(0, side * 9, 2, roll=-side * 74)
            lathe(badge, [(-2, 6, IRON), (1.4, 6, GOLD), (2.2, 5.2, FROST)], 12)
            upper = shoulder.move(yaw=sweep * 0.65 if side < 0 else -18, pitch=-arm if side < 0 else -guard, roll=side * 15)
            self.group("bicep" + str(side))
            lathe(upper, [(-14, 4.3, IRON), (-11, 5, GOLD), (-10, 5, STEEL), (-5, 5, WINE), (0, 4, IRON)], 8)
            self.group("elbow" + str(side))
            elbow = Frame(upper([0, 0, -14]), chest.axes)
            self.bearing(elbow.move(y=side * 3, roll=-side * 90), 4.6, 2.6)
            wrist = elbow.move(yaw=sweep if side < 0 else -27, pitch=-fore if side < 0 else -(guard + 60))
            self.group("gauntlet" + str(side))
            lathe(wrist, [(-15, 5, IRON), (-13, 6, GOLD), (-12, 6.5, WHITE), (-10, 6.8, RED), (-4, 7.3, WINE), (-2, 6.8, IRON), (0, 4, IRON)], 10)
            lathe(wrist.move(z=-17), [(-4, 4, IRON), (-2, 5, STEEL), (3, 5, IRON), (5, 4, IRON)], 8)
            for j in range(4):
                lathe(wrist.move(3, (j - 1.5) * 2.5, -18, pitch=-18), [(-3, 1.65, IRON), (1, 1.65, STEEL), (3, 1.25, IRON)], 6)
            if side > 0:
                continue
            self.group("saw")
            saw = Frame(wrist([0, 0, -18]), chest.axes).move(yaw=sweep, pitch=-blade)
            lathe(saw, [(-5, 5, IRON), (-3, 7, STRIPE), (0, 7, RED), (6, 6, IRON), (8, 5, IRON)], 10, 0.85)
            for s in (-1, 1):
                self.bearing(saw.move(1, s * 5, 0, roll=-90 * s), 4, 1.7)
            lathe(saw.move(pitch=90), [(6, 3.6, STEEL), (32, 3.6, IRON), (35, 2.5, STEEL), (36, 1, IRON)], 8, 0.32)
            for s in (-1, 1):
                for i in range(8):
                    x0 = 6.5 + i * 3.1
                    self.panel(saw([[x0, s * 1.4, -2.6], [x0 + 3.1, s * 1.4, -2.6], [x0 + 4.7, s * 1.4, 2.6], [x0 + 1.6, s * 1.4, 2.6]])[::-s], RED if i % 2 else WHITE)
                for i in range(9):
                    lathe(saw.move(8 + i * 3, 0, s * 3, pitch=18 if s > 0 else 162), [(-0.5, 1.1, IRON), (1.8, 0.7, STEEL)], 5)
        return self


# pitch forward, turn, upper arm, lower arm, sweep, blade lift, guard, chin: the heroic docked stance
STANCE = (4, 0, 13, 53, -12, -14, 18, 0)

MAT_TEX = {
    RED: "u_m_red",
    WINE: "u_m_wine",
    GOLD: "u_m_gold",
    IRON: "u_m_iron",
    STEEL: "u_m_steel",
    WHITE: "u_m_white",
    STRIPE: "u_m_stripe",
    VENT: "u_m_vent",
    FROST: "u_m_frost",
    LAMP: "u_m_lamp",
    EYE: "u_m_eye",
    CHAIN: "u_m_iron",
}


class _HullForge(Forge):
    """Captures Astra's exact STANCE rig as convex frustum/panel hulls for baked static BSP geometry."""

    def __init__(self):
        super().__init__()
        self._in_lathe = False
        self.hulls = []

    def lathe(self, frame, profile, n=10, aspect=1, offset=0):
        n_bsp = min(n, 10)
        angles = (np.arange(n_bsp) + 0.5) * np.pi * 2 / n_bsp
        rings = [
            frame(np.column_stack([
                np.cos(angles) * max(r, 0.3) + offset * z,
                np.sin(angles) * max(r, 0.3) * aspect,
                np.full(n_bsp, z),
            ]))
            for z, r, _ in profile
        ]
        for i, (_, _, m) in enumerate(profile[:-1]):
            pts = np.vstack([rings[i], rings[i + 1]])
            cap = None
            if i == len(profile) - 2 and profile[-1][2] in (FROST, LAMP, EYE):
                z_top, r_top, end_mat = profile[-1]
                r_top = max(r_top, 0.3)
                center = frame([offset * z_top, 0.0, z_top])
                right = frame.axes[:, 0]
                up = frame.axes[:, 1]
                normal = frame.axes[:, 2]
                cap = (MAT_TEX[end_mat], center, right, up, r_top, normal)
            self.hulls.append({"points": pts, "tex": MAT_TEX[m], "cap": cap})
        self._in_lathe = True
        try:
            super().lathe(frame, profile, n, aspect, offset)
        finally:
            self._in_lathe = False

    def panel(self, v, mat):
        super().panel(v, mat)
        if self._in_lathe:
            return
        arr = np.array(v, dtype=float)
        nrm = np.cross(arr[1] - arr[0], arr[2] - arr[0])
        norm = float(np.linalg.norm(nrm))
        if norm < 1e-6:
            return
        nrm /= norm
        # Saw blade stripes sit at y = ±1.4 outside blade core (~1.15); extrude outward slightly for crisp non-zfighting relief
        pts = np.vstack([arr - nrm * 0.16, arr + nrm * 0.30])
        tex = "u_m_saw_r" if mat == RED else MAT_TEX[mat]
        self.hulls.append({"points": pts, "tex": tex, "cap": None})


def mech_bsp_hulls(origin, yaw_deg=0.0, height=HEIGHT):
    """Return (hulls, anchors) for the docked Santa Mech transformed to world space.

    Matches main()'s exact boot-centered, height-normalized, yaw-rotated transform so boots rest at z = origin[2].
    Each hull dict has: points (N,3 world array), tex (WAD2 texture name), cap (None or snowflake badge projection tuple).
    """
    forge = _HullForge().build(STANCE)
    pts = np.array(forge.points, dtype=float)
    zmin = float(pts[:, 2].min())
    zmax = float(pts[:, 2].max())
    scale = height / (zmax - zmin)
    norm_pts = pts.copy()
    norm_pts[:, 2] -= zmin
    norm_pts *= scale
    feet = norm_pts[norm_pts[:, 2] < height * 0.05]
    off_xy = (feet[:, :2].min(axis=0) + feet[:, :2].max(axis=0)) / 2.0

    ang = np.radians(yaw_deg)
    c, s = np.cos(ang), np.sin(ang)
    rot = np.array([[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]])
    org = np.array(origin, dtype=float)

    def xform(arr):
        p = np.array(arr, dtype=float)
        p[..., 2] -= zmin
        p *= scale
        p[..., :2] -= off_xy
        return p @ rot.T + org

    out = []
    for h in forge.hulls:
        cap = None
        if h["cap"] is not None:
            tex, ctr, right, up, rad, nrm = h["cap"]
            cap = (
                tex,
                xform(ctr),
                rot @ np.array(right, dtype=float),
                rot @ np.array(up, dtype=float),
                rad * scale,
                rot @ np.array(nrm, dtype=float),
            )
        out.append({"points": xform(h["points"]), "tex": h["tex"], "cap": cap})

    # Compute world-space landmark centroids from Forge.parts ranges for dramatic spotlight aiming
    part_names = list(forge.parts.keys())
    part_starts = list(forge.parts.values()) + [len(pts)]
    anchors = {}
    for name, i0, i1 in zip(part_names, part_starts[:-1], part_starts[1:]):
        if i1 > i0:
            anchors[name] = xform(pts[i0:i1]).mean(axis=0)
    return out, anchors


def atlas():
    """The 256 x 256 enamel/brass/iron/ermine/snowflake atlas (RGB), its glow twin and the palette-index fallback skin."""
    skin = np.zeros((256, 256), dtype="u1")
    y, x = np.indices((64, 64))
    edge = np.minimum.reduce([x, 63 - x, y, 63 - y])
    rivets = (np.minimum(x, 63 - x) - 7) ** 2 + (np.minimum(y, 63 - y) - 7) ** 2 < 10
    for i, index in enumerate([72, 105, 4, 12, 235, 5, 8, 76, 246, 73, 8, 2]):
        a = index + ((x * 7 + y * 11 + x * y) % 17 < 4) + (edge == 3) * 2 - (edge < 3) * 3
        if i == 5:
            a = np.where(((x + y) // 14) % 2, 108, 2)
        if i < 4 or i == 6:
            a = np.where(rivets, 9, a)
        skin[(i // 4) * 64:(i // 4 + 1) * 64, (i % 4) * 64:(i % 4 + 1) * 64] = a
    rgb = np.zeros((256, 256, 3), dtype=np.uint8)
    glow = rgb.copy()
    rng = np.random.default_rng(123)
    colors = [(171, 29, 22), (205, 131, 46), (52, 55, 61), (205, 202, 183), (255, 146, 33), (45, 43, 38), (102, 114, 117), (83, 20, 18),
              (255, 225, 136), (167, 18, 12), (109, 113, 122), (29, 27, 25)]
    for i, color in enumerate(colors):
        target = np.s_[i // 4 * 64:i // 4 * 64 + 64, i % 4 * 64:i % 4 * 64 + 64]
        c = np.broadcast_to(color, (64, 64, 3)).astype(float)
        noise = rng.normal(size=edge.shape)
        if i == 5:
            c[((x + y) // 13) % 2 == 0] = [232, 158, 40]
        if i == 6:
            c[(y % 8 < 4) & (x > 10) & (x < 54)] *= 0.23
        c *= (0.98 + 0.067 * noise + 0.09 * np.cos(y / 16) + 0.019 * np.sin(x * 1.7))[:, :, None]
        c[edge < 4] *= 0.47
        c[(edge == 4) | (edge == 9)] *= 1.35
        c[(edge < 6) & (noise > 1.16)] = [145, 141, 126]
        c[rivets] = [126, 121, 110]
        c[rivets & (y % 49 <= 7)] = [211, 199, 171]
        if i == 9:  # the snowflake badge
            c[:] = [144, 23, 17]
            for angle in np.arange(6) * np.pi / 3:
                u = (x - 32) * np.cos(angle) + (y - 32) * np.sin(angle)
                v = (x - 32) * np.sin(angle) - (y - 32) * np.cos(angle)
                c[(u > 0) & (u < 25) & ((abs(v) < 2.3) | ((abs(abs(v) - u + 12) < 2) & (u < 20)))] = [233, 232, 213]
        if i in (4, 8):  # lamps and the visor glow
            c[edge > 5] = color
            glow[target] = np.clip(c * 0.78, 0, 255)
        rgb[target] = np.clip(c, 0, 255)
    return rgb, glow, skin


def write_mdl(path, points, uv, faces, skin):
    a = points[None]
    lo, hi = a.min(axis=(0, 1)), a.max(axis=(0, 1))
    step = np.maximum((hi - lo) / 255, 0.0001)
    quant = np.rint((a[0] - lo) / step).astype("u1")
    w, h = skin.shape[::-1]
    data = bytearray(struct.pack("<4si10f8if", b"IDPO", 6, *step, *lo, float(np.linalg.norm(points, axis=1).max()), 0, 0, 0,
                                 1, w, h, len(points), len(faces), 1, 0, 0, 1))
    data += bytes(4) + skin.tobytes()
    data += np.column_stack((np.zeros(len(uv)), uv)).astype("<i4").tobytes()
    data += np.column_stack((np.ones(len(faces)), faces[:, [0, 2, 1]])).astype("<i4").tobytes()
    normals = np.array(mdltool.anorms()).T
    v = points[faces]
    n = np.cross(v[:, 1] - v[:, 0], v[:, 2] - v[:, 0])
    acc = np.zeros_like(points)
    for i in range(3):
        np.add.at(acc, faces[:, i], n)
    data += struct.pack("<i4B4B16s", 0, *quant.min(axis=0), 0, *quant.max(axis=0), 0, b"stand")
    data += np.column_stack((quant, (acc @ normals).argmax(axis=1))).astype("u1").tobytes()
    path.write_bytes(data)
    return len(points), len(faces)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(REPO / "Misc/vq_pak/progs/hub"))
    out = Path(ap.parse_args().out)
    out.mkdir(parents=True, exist_ok=True)
    mesh = Forge().build(STANCE)
    pts = np.array(mesh.points, dtype=float)
    pts[:, 2] -= pts[:, 2].min()
    pts *= HEIGHT / pts[:, 2].max()
    # centre on the boots, not on the saw arm that reaches forward: the middle of the lowest 5 % of the model
    feet = pts[pts[:, 2] < HEIGHT * 0.05]
    pts[:, :2] -= (feet[:, :2].min(axis=0) + feet[:, :2].max(axis=0)) / 2
    rgb, glow, skin = atlas()
    n, t = write_mdl(out / "santa_mech.mdl", pts, np.array(mesh.uv), np.array(mesh.faces), skin)
    Image.fromarray(rgb).save(out / "santa_mech.mdl_0.png")
    Image.fromarray(glow).save(out / "santa_mech.mdl_0_glow.png")
    print("santa_mech.mdl: %d verts, %d tris, bounds %s .. %s -> %s" % (n, t, pts.min(0).round(1), pts.max(0).round(1), out))


if __name__ == "__main__":
    main()
