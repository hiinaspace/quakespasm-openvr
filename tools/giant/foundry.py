"""Offline hard-surface Santa rig. Local +X faces the opponent, Z is up."""

from dataclasses import dataclass
import numpy as np
from rigid_titan import rotation

RED, GOLD, IRON, WHITE, LAMP, STRIPE, VENT, WINE, EYE, FROST, STEEL, CHAIN = range(12)


@dataclass
class Frame:
    origin: np.ndarray
    axes: np.ndarray

    def __call__(self, p):
        return np.array(p) @ self.axes.T + self.origin

    def move(self, x=0, y=0, z=0, *, yaw=0, pitch=0, roll=0):
        return Frame(
            self([x, y, z]),
            self.axes @ rotation(2, yaw) @ rotation(1, pitch) @ rotation(0, roll),
        )


class Forge:
    def __init__(self):
        self.points = []
        self.uv = []
        self.faces = []
        self.parts = {}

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
        rings = [
            frame(
                np.column_stack(
                    [
                        np.cos(angles) * r + offset * z,
                        np.sin(angles) * r * aspect,
                        np.full(n, z),
                    ]
                )
            )
            for z, r, _ in profile
        ]
        for i, (_, _, m) in enumerate(profile[:-1]):
            for j in range(n):
                self.panel(
                    [
                        rings[i][j - 1],
                        rings[i][j],
                        rings[i + 1][j],
                        rings[i + 1][j - 1],
                    ],
                    m,
                )
        for idx, sign in [(0, -1), (-1, 1)]:
            ring = rings[idx][::sign]
            for j in range(1, n - 1):
                self.panel([ring[0], ring[j], ring[j + 1]], profile[idx][2])
                if profile[idx][2] == FROST:
                    for k, a in enumerate(angles[::sign][[0, j, j + 1]]):
                        self.uv[-3 + k] = (96 + 30 * np.cos(a), 160 + 30 * np.sin(a))

    def bearing(self, f, r, depth, mat=GOLD):
        self.lathe(
            f,
            [
                (-depth, r * 0.84, IRON),
                (0, r, mat),
                (depth * 0.55, r * 0.85, IRON),
                (depth * 0.68, r * 0.65, STEEL),
                (depth * 0.85, r * 0.47, mat),
                (depth, r * 0.35, IRON),
            ],
            10,
        )

    def build(self, key):
        # Key angles are absolute in the chest frame where noted.
        lean, twist, arm, fore, sweep, blade, guard, nod = key
        base = Frame(np.zeros(3), np.eye(3))
        lathe = self.lathe
        for side in (-1, 1):
            self.group("boot" + str(side))
            boot = base.move(3 * side, side * 11, yaw=side * 12)
            lathe(
                boot.move(2),
                [
                    (0, 12, IRON),
                    (2, 12, STEEL),
                    (3, 11.7, STRIPE),
                    (5, 11.2, IRON),
                    (7, 9, RED),
                    (9, 6, IRON),
                ],
                10,
                0.67,
                -0.30,
            )
            leg = boot.move(z=7, pitch=9)
            lathe(
                leg,
                [
                    (0, 6, IRON),
                    (3, 7, GOLD),
                    (4, 7, RED),
                    (11, 6.1, WINE),
                    (12, 6.6, STEEL),
                    (14, 6, IRON),
                ],
                10,
                1.13,
            )
            self.bearing(leg.move(y=side * 6, z=11, roll=-90 * side), 4, 2)
            lathe(
                leg.move(x=5.3, z=10, pitch=83),
                [(-2, 5, IRON), (1, 5, RED), (2, 4, VENT)],
                8,
                1.25,
            )
            lathe(
                leg.move(z=12, pitch=-24, roll=side * 17),
                [
                    (0, 4.6, IRON),
                    (3, 5, STEEL),
                    (4, 5.8, WINE),
                    (11, 6, IRON),
                    (14, 5, IRON),
                ],
                8,
            )
        self.group("waist")
        lathe(
            base,
            [
                (24, 9, IRON),
                (26, 12, WINE),
                (29, 13, GOLD),
                (30.5, 13, IRON),
                (34, 11, IRON),
                (36, 9, STEEL),
            ],
            12,
            1.28,
        )
        self.bearing(base.move(12, 0, 30, pitch=90), 4, 1.8)
        chest = base.move(z=32, pitch=lean, yaw=twist)
        self.group("boiler")
        lathe(
            chest,
            [
                (-2, 10, IRON),
                (1, 12.4, GOLD),
                (2, 12.8, WINE),
                (4, 14, RED),
                (12, 14.8, RED),
                (17, 13.3, GOLD),
                (18, 12.8, WHITE),
                (20, 10, IRON),
                (21, 8, IRON),
            ],
            14,
            1.13,
        )
        for side in (-1, 1):
            stack = chest.move(-11, side * 9, 5, pitch=-12)
            lathe(
                stack,
                [
                    (0, 4, IRON),
                    (9, 4, VENT),
                    (14, 3.6, GOLD),
                    (16, 3.8, IRON),
                    (20, 3, STEEL),
                    (21, 3.6, IRON),
                    (22, 3.6, LAMP),
                ],
                8,
            )
            for i in range(3):
                lathe(
                    chest.move(6, side * 12, 6 + i * 3, roll=-side * 68),
                    [(0, 1, IRON), (2, 1, GOLD), (3, 0.65, LAMP)],
                    6,
                )
        hatch = chest.move(13, 0, 10, pitch=90)
        lathe(hatch, [(-3, 8, IRON), (1, 8.3, GOLD), (2, 7, IRON), (2.6, 6, LAMP)], 12)
        for j in range(-2, 3):
            lathe(
                hatch.move(0, j * 2.1, 3.3, pitch=90),
                [(-5.8, 0.52, IRON), (5.8, 0.52, STEEL)],
                6,
            )
        self.group("helm")
        head = chest.move(5, 0, 22, pitch=nod - lean * 0.6, yaw=-twist * 0.7)
        lathe(
            head,
            [(-5, 6, IRON), (-2, 7, STEEL), (1, 8, IRON), (6, 8.5, WINE), (9, 7, IRON)],
            12,
        )
        for side in (-1, 1):
            self.bearing(head.move(0, side * 7.3, 2, roll=-90 * side), 3.7, 1.5)
            eye = head.move(7.6, side * 3, 3, pitch=91, yaw=side * 19)
            lathe(eye, [(-1, 1.4, IRON), (0.8, 1.25, EYE)], 8, 2.15)
            lathe(
                head.move(7.5, side * 3, 5, roll=side * 108),
                [(-3.4, 1.5, WHITE), (3, 1, WHITE)],
                6,
            )
        for j in range(-3, 4):
            beard = head.move(8 - abs(j) * 0.86, 2.05 * j, 0.4, pitch=-19, roll=j * 2)
            lathe(
                beard,
                [
                    (-12 + abs(j) * 2, 0.42, WHITE),
                    (-6 + abs(j), 1.54, WHITE),
                    (0, 1.85, WHITE),
                ],
                6,
            )
        lathe(head.move(8.5, 0, 1, pitch=93), [(-1, 2, GOLD), (2.3, 1.4, GOLD)], 8)
        lathe(
            head.move(z=6),
            [(0, 9.3, WHITE), (3, 9.3, RED), (7, 7, RED), (10, 4, WINE), (11, 2, WINE)],
            12,
            1,
            -0.45,
        )
        lathe(head.move(-5, 0, 16, pitch=-110), [(-1, 3.4, RED), (6, 1.5, WHITE)], 8)
        lathe(
            head.move(-11, 0, 14),
            [(-3, 1, WHITE), (-1, 3, WHITE), (1, 3, WHITE), (3, 1, WHITE)],
            8,
        )
        for side in (-1, 1):
            self.group("pauldron" + str(side))
            shoulder = chest.move(0, side * 17, 12)
            lathe(
                shoulder.move(roll=-side * 17),
                [
                    (-6, 8, IRON),
                    (-4, 10, GOLD),
                    (-2, 10.5, RED),
                    (4, 10, RED),
                    (8, 7.5, WINE),
                    (9, 5.2, GOLD),
                    (10, 4, VENT),
                ],
                12,
                1.02,
            )
            # Separate enamel badge, recessed into the shoulder casting.
            badge = shoulder.move(0, side * 9, 2, roll=-side * 74)
            lathe(badge, [(-2, 6, IRON), (1.4, 6, GOLD), (2.2, 5.2, FROST)], 12)
            upper = shoulder.move(
                yaw=sweep * 0.65 if side < 0 else -18,
                pitch=-arm if side < 0 else -guard,
                roll=side * 15,
            )
            self.group("bicep" + str(side))
            lathe(
                upper,
                [
                    (-14, 4.3, IRON),
                    (-11, 5, GOLD),
                    (-10, 5, STEEL),
                    (-5, 5, WINE),
                    (0, 4, IRON),
                ],
                8,
            )
            self.group("elbow" + str(side))
            elbow = Frame(upper([0, 0, -14]), chest.axes)
            self.bearing(elbow.move(y=side * 3, roll=-side * 90), 4.6, 2.6)
            wrist = elbow.move(
                yaw=sweep if side < 0 else -27,
                pitch=-fore if side < 0 else -(guard + 60),
            )
            self.group("gauntlet" + str(side))
            lathe(
                wrist,
                [
                    (-15, 5, IRON),
                    (-13, 6, GOLD),
                    (-12, 6.5, WHITE),
                    (-10, 6.8, RED),
                    (-4, 7.3, WINE),
                    (-2, 6.8, IRON),
                    (0, 4, IRON),
                ],
                10,
            )
            lathe(
                wrist.move(z=-17),
                [(-4, 4, IRON), (-2, 5, STEEL), (3, 5, IRON), (5, 4, IRON)],
                8,
            )
            for j in range(4):
                lathe(
                    wrist.move(3, (j - 1.5) * 2.5, -18, pitch=-18),
                    [(-3, 1.65, IRON), (1, 1.65, STEEL), (3, 1.25, IRON)],
                    6,
                )
            if side > 0:
                continue
            self.group("saw")
            saw = Frame(wrist([0, 0, -18]), chest.axes).move(yaw=sweep, pitch=-blade)
            lathe(
                saw,
                [
                    (-5, 5, IRON),
                    (-3, 7, STRIPE),
                    (0, 7, RED),
                    (6, 6, IRON),
                    (8, 5, IRON),
                ],
                10,
                0.85,
            )
            for s in (-1, 1):
                self.bearing(saw.move(1, s * 5, 0, roll=-90 * s), 4, 1.7)
            # A single bar with inset stripe panels and individual carbide teeth.
            lathe(
                saw.move(pitch=90),
                [(6, 3.6, STEEL), (32, 3.6, IRON), (35, 2.5, STEEL), (36, 1, IRON)],
                8,
                0.32,
            )
            for s in (-1, 1):
                for i in range(8):
                    x0 = 6.5 + i * 3.1
                    self.panel(
                        saw(
                            [
                                [x0, s * 1.4, -2.6],
                                [x0 + 3.1, s * 1.4, -2.6],
                                [x0 + 4.7, s * 1.4, 2.6],
                                [x0 + 1.6, s * 1.4, 2.6],
                            ]
                        )[::-s],
                        RED if i % 2 else WHITE,
                    )
                for i in range(9):
                    lathe(
                        saw.move(8 + i * 3, 0, s * 3, pitch=18 if s > 0 else 162),
                        [(-0.5, 1.1, IRON), (1.8, 0.7, STEEL)],
                        5,
                    )
        return self


# Pitch forward, turn, upper arm, lower arm, sweep, blade lift, guard, chin.
IDLE = (4, 0, 13, 53, -12, -14, 18, 0)
SWING = [
    (0, -9, 2, 46, -23, -22, 30, 1),
    (-4, -18, 8, 63, -35, 8, 38, 3),
    (-8, -26, 23, 82, -44, 34, 46, 4),
    (-3, -14, 43, 85, -21, 20, 36, 3),
    (12, 6, 68, 88, 8, 7, 10, 9),
    (15, 18, 72, 84, 26, 3, -5, 10),
    (11, 26, 67, 77, 40, 0, -10, 7),
    (7, 28, 60, 72, 48, -9, -4, 6),
    (4, 24, 60, 79, 45, -5, 5, 5),
    (2, 17, 62, 83, 36, 1, 12, 4),
    (6, 8, 67, 88, 23, 5, 22, 6),
    (12, -1, 72, 86, 12, 10, 31, 8),
    (9, -8, 62, 78, 0, 6, 37, 6),
    (5, -3, 34, 67, -10, -12, 28, 3),
]
HIT = [
    (-9, -12, 23, 57, -28, -24, 44, -12),
    (-21, -18, 28, 64, -33, -20, 57, -20),
    (-14, -16, 18, 49, -28, -23, 28, 16),
    (-5, -8, 8, 50, -20, -14, 23, 13),
    IDLE,
]


def build():
    idle = [
        np.array(IDLE)
        + np.sin(i * np.pi * 2 / 9) * np.array([1.6, 2, 1, 3, 0, 2, 3, 1])
        for i in range(9)
    ]
    poses = []
    # Two variations of the same cut. Wind the blade low
    # then carry through overhead, or bring it down into the knee line.
    variants = []
    for direction in (1, -1):
        for j, key in enumerate(SWING):
            v = np.array(key, dtype=float)
            lift = [1, -13, -20, -13, 19, 26, 29, 25, 16, 9, 3, -12, -8, -3][
                j
            ] * (1 if direction == 1 else -0.4)
            v[[2, 3, 5]] += lift * np.array([0.52, 0.68, 1.25])
            v[0] -= lift * 0.18
            variants.append(v)
    for i, key in enumerate(idle + SWING + HIT + variants):
        mesh = Forge().build(key)
        points = np.array(mesh.points)
        if not i:
            scale = 3200 / points[:, 2].max()
            groups = mesh.parts
        assert groups == mesh.parts
        assert points[groups["saw"] : groups["pauldron1"], 2].min() * scale > 20, i
        poses.append((f"servo{i}", points * scale - [0, 0, 1056]))
    return poses, np.array(mesh.faces), mesh.uv, groups
