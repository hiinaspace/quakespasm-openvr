"""Bake the duel IDPO meshes locally. Clip directions are in glTF world axes."""

import struct
import json
from pathlib import Path
import numpy as np
from build_glacier_titan import unpack_model, skin_poses, mdltool, REPO
from build_giant import read, pak_files


def mdl(path, poses, faces, uv, skin):
    # One normal per vertex, batched to keep the high-poly Titan bake quick.
    a = np.array([p for _, p in poses])
    lo, hi = a.min(axis=(0, 1)), a.max(axis=(0, 1))
    step = np.maximum((hi - lo) / 255, 0.0001)
    quant = np.rint((a - lo) / step).astype("u1")
    w, h = skin.shape[::-1]
    data = bytearray(
        struct.pack(
            "<4si10f8if",
            b"IDPO",
            6,
            *step,
            *lo,
            np.linalg.norm(a, axis=2).max(),
            0,
            0,
            0,
            1,
            w,
            h,
            a.shape[1],
            len(faces),
            len(poses),
            0,
            0,
            1,
        )
    )
    data += bytes(4) + skin.tobytes()
    data += np.column_stack((np.zeros(len(uv)), uv)).astype("<i4").tobytes()
    data += (
        np.column_stack((np.ones(len(faces)), faces[:, [0, 2, 1]]))
        .astype("<i4")
        .tobytes()
    )
    normals = np.array(mdltool.anorms()).T
    for (name, p), q in zip(poses, quant):
        v = p[faces]
        n = np.cross(v[:, 1] - v[:, 0], v[:, 2] - v[:, 0])
        acc = np.zeros_like(p)
        for i in range(3):
            np.add.at(acc, faces[:, i], n)
        data += struct.pack(
            "<i4B4B16s", 0, *q.min(axis=0), 0, *q.max(axis=0), 0, name.encode()
        )
        data += (
            np.column_stack((q, (acc @ normals).argmax(axis=1))).astype("u1").tobytes()
        )
    path.write_bytes(data)


def titan(folder):
    pos, uv, faces, _, *rig = unpack_model(
        REPO / "Misc/titan_assets/agarthan-titan.glb"
    )
    keys = json.loads(Path(__file__).with_name("duel_motion.json").read_text())
    poses = [(name, p * 0.4) for name, p in skin_poses(pos, *rig, duel=keys)]
    # Brace through the ankles and knees. The upper assembly travels as
    # one rigid unit, so the feet stay planted even at full extension.
    weight = np.clip((poses[0][1][:, 2] - 270) / 1220, 0, 1)
    # Hands hang near knee height in bind pose. Carry the arms with the chest.
    weight = np.maximum(weight, np.clip((np.abs(poses[0][1][:, 1]) - 720) / 290, 0, 1))
    weight = weight**2 * (3 - 2 * weight)
    for name, xyz in poses:
        xyz[:, 0] += weight * {
            "charge2": -75,
            "charge3": -132,
            "strike1": 1090,
            "strike2": 855,
            "strike3": 155,
            "recoil1": -160,
            "recoil2": -110,
            "recoil3": -40,
        }.get(name, 0)
    base = REPO / "Misc/vq_pak/progs/titan/glacier_titan.mdl"
    skin = np.frombuffer(
        base.read_bytes(), offset=88, count=512 * 512, dtype="u1"
    ).reshape(512, 512)
    mdl(folder / "duel.mdl", poses, faces, np.clip(np.rint(uv * 512), 0, 511), skin)
    for suffix in ("_0.png", "_0_glow.png"):
        (folder / ("duel.mdl" + suffix)).write_bytes(
            Path(str(base) + suffix).read_bytes()
        )
    for name, p in poses:
        print(name, p.min(axis=0).round(), p.max(axis=0).round())


def santa(folder, game):
    """Build rigid armour around motion landmarks from the player's own chainsaw ogre."""
    pak = pak_files(game / "pak0.pak")
    raw = read(pak, "progs/ogre.mdl")
    header = struct.unpack_from("<4si10f8if", raw)
    ns, w, h, n, t, nf = header[12:18]
    if (ns, n, t, nf) != (1, 169, 326, 147):
        raise ValueError("Expected the stock Quake ogre in pak0.pak")
    at = 84 + 4 + w * h + 12 * n + 16 * t
    skin = np.zeros((256, 256), dtype="u1")
    # Riveted enamel plates, brass, dark iron, ermine, warm lamps, hazard tape.
    y, x = np.indices((64, 64))
    edge = np.minimum.reduce([x, 63 - x, y, 63 - y])
    rivets = (np.minimum(x, 63 - x) - 7) ** 2 + (np.minimum(y, 63 - y) - 7) ** 2 < 10
    for i, index in enumerate([72, 105, 4, 12, 235, 5, 8, 76, 246]):
        a = (
            index
            + ((x * 7 + y * 11 + x * y) % 17 < 4)
            + (edge == 3) * 2
            - (edge < 3) * 3
        )
        if i == 5:
            a = np.where(((x + y) // 14) % 2, 108, 2)
        if i < 4 or i == 6:
            a = np.where(rivets, 9, a)
        skin[(i // 4) * 64 : (i // 4 + 1) * 64, (i % 4) * 64 : (i % 4 + 1) * 64] = a
    # Painted edges, chipped enamel and grilles. The low resolution atlas
    # uses the same UV islands as the palette fallback.
    from PIL import Image

    rgb = np.zeros((256, 256, 3), dtype=np.uint8)
    light = rgb.copy()
    rng = np.random.default_rng(123)
    colors = [
        (171, 29, 22),
        (205, 131, 46),
        (52, 55, 61),
        (205, 202, 183),
        (255, 146, 33),
        (45, 43, 38),
        (102, 114, 117),
        (83, 20, 18),
        (255, 225, 136),
    ]
    for i, color in enumerate(colors):
        target = np.s_[i // 4 * 64 : i // 4 * 64 + 64, i % 4 * 64 : i % 4 * 64 + 64]
        c = np.broadcast_to(color, (64, 64, 3)).astype(float)
        noise = rng.normal(size=edge.shape)
        if i == 5:
            c[((x + y) // 13) % 2 == 0] = [232, 158, 40]
        if i == 6:
            c[(y % 8 < 4) & (x > 10) & (x < 54)] *= 0.23
        c *= (0.98 + 0.067 * noise + 0.09 * np.cos(y / 16) + 0.019 * np.sin(x * 1.7))[
            :, :, None
        ]
        c[edge < 4] *= 0.47
        c[(edge == 4) | (edge == 9)] *= 1.35
        c[(edge < 6) & (noise > 1.16)] = [145, 141, 126]
        c[rivets] = [126, 121, 110]
        c[rivets & (y % 49 <= 7)] = [211, 199, 171]
        if i in (4, 8):
            c[edge > 5] = color
            light[target] = np.clip(c * 0.78, 0, 255)
        rgb[target] = np.clip(c, 0, 255)
    Image.fromarray(rgb).save(folder / "santa.mdl_0.png")
    Image.fromarray(light).save(folder / "santa.mdl_0_glow.png")
    poses = []
    for f in [*range(9), *range(33, 47), *range(67, 72)]:
        v = (
            np.frombuffer(raw, "u1", n * 4, at + f * (28 + 4 * n) + 28).reshape(n, 4)[
                :, :3
            ]
            * header[2:5]
            + header[5:8]
        )

        def mean(*idx):
            return v[list(idx)].mean(axis=0)

        pts, faces, uv = [], [], []

        def quad(corners, mat):
            start = len(pts)
            pts.extend(corners)
            faces.extend([(start, start + 1, start + 2), (start, start + 2, start + 3)])
            uv.extend(
                [
                    (mat % 4 * 64 + u, mat // 4 * 64 + w)
                    for u, w in [(1, 1), (62, 1), (62, 62), (1, 62)]
                ]
            )

        def beam(a, b, width, depth, mat, taper=1):
            a, b = np.array(a), np.array(b)
            axis = b - a
            axis /= np.linalg.norm(axis)
            u = np.cross([0, 1, 0] if abs(axis[1]) < 0.92 else [1, 0, 0], axis)
            u /= np.linalg.norm(u)
            w = np.cross(axis, u)
            ring = [
                u * i * width * 0.5 + w * j * depth * 0.5
                for i, j in [
                    (-0.72, -1),
                    (0.72, -1),
                    (1, -0.72),
                    (1, 0.72),
                    (0.72, 1),
                    (-0.72, 1),
                    (-1, 0.72),
                    (-1, -0.72),
                ]
            ]
            for i in range(8):
                l, r = ring[i], ring[(i + 1) % 8]
                quad(
                    [a + l, a + r, b + r * taper, b + l * taper],
                    mat if i % 2 == 0 or mat in (3, 4, 8) else 2,
                )
            for end, fac, sign in [(a, 1, -1), (b, taper, 1)]:
                cap = [end + q * fac for q in ring[::sign]]
                for i in (1, 3, 5):
                    quad([cap[0], cap[i], cap[i + 1], cap[i + 2]], mat)

        def box(c, sz, mat):
            d = np.array([0, 0, sz[2] * 0.5])
            beam(c - d, c + d, sz[0], sz[1], mat)

        hip = mean(70, 71, 72, 112)
        neck = mean(89, 98, 145, 99)
        chest = 0.6 * neck + 0.4 * hip
        beam(hip, neck, 24, 32, 0, 0.87)
        box(hip, [24, 31, 6], 2)
        box(hip + [12, 0, 0], [3, 10, 6], 1)
        box(chest + [11, 0, 0], [5, 19, 12], 2)
        for y0 in range(-6, 7, 3):
            box(chest + [14, y0, 0], [1.6, 1.5, 8], 4)
        for sign in (-1, 1):
            foot = mean(77, 78, 79, 95, 96) if sign < 0 else mean(52, 53, 54, 127, 128)
            foot[2] = -21
            knee = mean(60, 103, 104, 105) if sign > 0 else mean(64, 84, 109, 110)
            thigh = hip + [0, sign * 8, 0]
            beam(thigh, knee, 10, 10, 2)
            beam(foot, knee, 13, 13, 0, 0.86)
            box(knee, [13, 14, 7], 1)
            box(foot + [2, 0, 0], [19, 14, 7], 2)
            box(foot + [2, 0, 3], [19, 14, 2], 5)
            shoulder = (
                mean(101, 102, 111, 132) if sign < 0 else mean(138, 139, 142, 162)
            )
            wrist = mean(86, 88, 92, 97) if sign < 0 else mean(150, 151, 152, 155)
            elbow = mean(56, 57, 73, 74) if sign < 0 else mean(67, 68, 69, 137)
            beam(chest, shoulder, 11, 11, 2)
            beam(shoulder, elbow, 10, 10, 2)
            beam(elbow, wrist, 13, 13, 0, 0.8)
            box(wrist, [11, 12, 10], 2)
            box(elbow * 0.25 + wrist * 0.75, [12, 13, 4], 3)
            shoulder = shoulder + [-2, 0, -2]
            box(shoulder, [16, 15, 12], 0)
            box(shoulder + [0, 0, -5], [17, 16, 3], 1)
            for side in (-1, 1):
                center = shoulder + [0, side * 7.7, 1]
                for theta in [0, np.pi / 3, -np.pi / 3]:
                    d = np.array([np.sin(theta), 0, np.cos(theta)]) * 4.5
                    beam(center - d, center + d, 1.5, 1.5, 3)
            box(shoulder + [-8, 0, 0], [2, 10, 8], 6)
            box(wrist + [4, 0, 0], [5, 13, 6], 6)
            box(foot + [0, 0, -3], [20, 15, 3], 6)
            for z in [-4, 0, 4]:
                box(knee + [6, 0, z], [3, 10, 2], 2)
            # Paired exhaust stacks and glowing furnace vents.
            stack = chest + [-12, sign * 10, 1]
            box(stack, [7, 7, 24], 6)
            for z in [7, 10, 13]:
                box(stack + [0, 0, z], [8, 8, 1.6], 1)
            box(stack + [0, 0, 14], [6, 6, 1], 4)
        head = neck + [9, 0, 7]
        box(head, [15, 17, 13], 2)
        box(head + [7, 0, 0], [4, 17, 4], 8)
        box(head + [9, 0, 0], [3, 2, 5], 1)
        for side in (-1, 1):
            box(head + [2, side * 8, 0], [8, 3, 7], 1)
        for strand in range(-2, 3):
            beam(
                head + [12, 2.5 * strand, -15 + abs(strand) * 3],
                head + [8, 3 * strand, -2],
                2,
                2,
                3,
                2.3,
            )
        box(head + [0, 0, 6], [19, 21, 4], 3)
        tip = head + [-10, 0, 19]
        beam(head + [0, 0, 7], tip, 17, 18, 0, 0.18)
        box(tip, [6, 6, 6], 3)
        # The original two arcs drive the blade, motor and striped teeth.
        motor = mean(20, 23, 25, 28, 32, 34)
        tip = mean(42, 46, 47, 48)
        beam(motor, tip, 6, 4, 2)
        for i in range(9):
            box(
                motor + (tip - motor) * ((i + 0.5) / 9),
                [5.2, 5.2, 5.2],
                0 if i % 2 else 3,
            )
        box(motor, [13, 14, 11], 0)
        for side in (-1, 1):
            box(motor + [0, side * 7, 0], [8, 2, 7], 6)
            box(motor + [0, side * 8, 0], [4, 1, 4], 4)
        box(motor + [0, 0, 4], [14, 15, 3], 5)
        poses.append((f"ogre{f}", np.array(pts)))
    lo = poses[0][1][:, 2].min()
    scale = 3200 / (poses[0][1][:, 2].max() - lo)
    poses = [(name, (p - [0, 0, lo]) * scale - [0, 0, 1056]) for name, p in poses]
    mdl(folder / "santa.mdl", poses, np.array(faces), uv, skin)
