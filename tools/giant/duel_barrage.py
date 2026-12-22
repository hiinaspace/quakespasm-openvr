"""Upper-body traverse, charge and recoil for the Agarthan ranged attacks."""

import numpy as np
from rigid_titan import rotation
from foundry import Forge, Frame


def traverse(poses, parts):
    # 13 headings * (neutral + three keys per weapon). Match Duel_AimFrame.
    base = len(poses)
    rest = poses[0][1]
    torso = slice(parts["Crown_and_core"], parts["Left_boot"])
    ends = dict(zip(parts, [*list(parts.values())[1:], len(rest)]))
    for sector in range(-6, 7):
        for key in range(10):
            xyz = rest.copy()
            mode, phase = divmod(key - 1, 3)
            if key:
                for sign, side in ((-1, "Right"), (1, "Left")):
                    shoulder = np.array([-140, sign * 745, 2150])
                    elbow = np.array([56, sign * 1010, 1630])
                    # Spread both arms to brace the beam. Extend one elbow
                    # and roll the palm inwards for each launcher.
                    firing = mode and sign == (-1 if mode == 1 else 1)
                    if firing:
                        pitch = [-29, -66, -51][phase] - (11 if mode == 2 else 0)
                        fore = [-12, -4, -21][phase]
                        swivel = -sign * [7, 21, 17][phase]
                    else:
                        pitch = 18 if mode else [10, 26, 33][phase]
                        fore = -11
                        swivel = 0
                    r = (
                        rotation(2, swivel)
                        @ rotation(1, pitch)
                        @ rotation(0, sign * (5 if firing else 18))
                    )
                    arm = slice(parts[side + "_arm"], ends[side + "_arm"])
                    fist = slice(parts[side + "_fist"], ends[side + "_fist"])
                    xyz[arm] = (rest[arm] - shoulder) @ r.T + shoulder
                    xyz[fist] = (
                        (rest[fist] - elbow) @ (r @ rotation(1, fore)).T
                        + r @ (elbow - shoulder)
                        + shoulder
                    )
                hip = np.array([0, 0, 1590])
                nod = ([-9, 18, 12] if not mode else [-6, 5, -4])[phase]
                xyz[torso] = (xyz[torso] - hip) @ rotation(1, nod).T + hip
            xyz[torso] = xyz[torso] @ rotation(2, 30 * sector).T
            poses.append((f"aim{sector + 6}_{key}", xyz))
    clips = {}
    for mode, name in enumerate(("Eye_lance", "Rocket_rack", "Violet_swarm")):
        turn = [base + 60, base + 50, base + 40]
        hold = base + 40 + mode * 3 + 1
        clip = (
            [0, *turn, hold]
            + [hold + 1] * 6
            + [hold + 2, hold + 1] * 3
            + [hold, *turn[::-1], 0]
        )
        clips[name] = (clip, 0.15)
    return clips


def salvo_models(folder, mdl):
    # Fullbright porcelain fins and hot exhaust, or a thorned violet core.
    skin = np.zeros((256, 256), dtype="u1")
    for i, tone in enumerate((4, 12, 231, 254, 245, 251, 225, 239)):
        skin[(i // 4) * 64 : (i // 4 + 1) * 64, i % 4 * 64 : i % 4 * 64 + 64] = tone
    origin = Frame(np.zeros(3), np.eye(3))
    for pod, name in enumerate(("salvo", "thorn")):
        mesh = Forge()
        if pod:
            mesh.lathe(
                origin,
                [(-96, 15, 4), (-64, 74, 5), (0, 94, 4), (64, 74, 5), (96, 15, 4)],
                10,
            )
            for j in range(8):
                axis = origin.move(yaw=j * 45, pitch=60 if j % 2 else 120)
                mesh.lathe(axis, [(74, 37, 0), (98, 26, 5), (190, 2, 4)], 5)
        else:
            mesh.lathe(
                origin.move(pitch=90),
                [
                    (-386, 2, 6),
                    (-164, 33, 7),
                    (-102, 42, 3),
                    (-90, 50, 0),
                    (-57, 52, 1),
                    (38, 51, 2),
                    (62, 48, 3),
                    (145, 3, 2),
                ],
                10,
            )
            for j in range(4):
                mesh.lathe(
                    origin.move(-70, roll=90 * j),
                    [(34, 32, 0), (94, 12, 2), (107, 7, 2)],
                    4,
                    aspect=0.26,
                    offset=-0.55,
                )
        mdl(
            folder / (name + ".mdl"),
            [(name, np.array(mesh.points))],
            np.array(mesh.faces),
            mesh.uv,
            skin,
            flags=128 if pod else 1,  # EF_TRACER3 / EF_ROCKET
        )
        # Quake's fullbright range lacks violet. Keep the pale/red fallback
        # and supply emissive replacement tiles for the duel renderer.
        from PIL import Image

        colors = [
            "271535",
            "624273",
            "ff7f16",
            "fffdd7",
            "e8bbff",
            "9e2fff",
            "ff3604",
            "ffde58",
        ]
        atlas = np.zeros((256, 256, 3), dtype="u1")
        for tile, color in enumerate(colors):
            atlas[
                (tile // 4) * 64 : (tile // 4 + 1) * 64,
                tile % 4 * 64 : tile % 4 * 64 + 64,
            ] = list(bytes.fromhex(color))
        Image.fromarray(atlas).save(folder / (name + ".mdl_0.png"))
        atlas[:64, :128] = 0
        Image.fromarray(atlas).save(folder / (name + ".mdl_0_glow.png"))

    # A dial of broken concentric gold/violet runes contracts around the lens.
    # The face points down local +X. Both sides are visible from the galleries.
    charge = []
    for k in range(9):
        mesh = Forge()
        u = k / 8
        r = 42 + 84 * u
        mesh.lathe(
            origin.move(pitch=90),
            [
                (-r, 2, 5),
                (-0.6 * r, 0.8 * r, 5),
                (0, r, 4),
                (0.7 * r, 0.71 * r, 3),
                (r, 2, 3),
            ],
            12,
        )
        for band in range(2):
            radius = 485 - 290 * u + band * 86
            for j in range(36):
                if (j + band) % 6 == 0:
                    continue
                a = (j + band * 0.5) * np.pi / 18

                def p(t, d):
                    return [0, d * np.sin(t), d * np.cos(t)]

                w = 14 if band == 0 else (54 if j % 3 == 0 else 9)
                face = [
                    p(a, radius - w),
                    p(a + 0.172, radius - w),
                    p(a + 0.172, radius + w),
                    p(a, radius + w),
                ]
                for s in (1, -1):
                    mesh.panel(face[::s], (4 if j % 3 else 3) if not band else 5)
        charge.append((f"focus{k}", np.array(mesh.points)))
    mdl(folder / "focus.mdl", charge, np.array(mesh.faces), mesh.uv, skin)
    for suffix in ("_0.png", "_0_glow.png"):
        (folder / ("focus.mdl" + suffix)).write_bytes(
            (folder / ("thorn.mdl" + suffix)).read_bytes()
        )
