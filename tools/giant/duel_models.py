"""Bake the duel IDPO meshes locally. Clip directions are in glTF world axes."""

import struct
import json
from pathlib import Path
import numpy as np
from build_glacier_titan import unpack_model, skin_poses, mdltool, REPO
from foundry import build
from duel_glb import export
from duel_sky import flight
from duel_solids import solids, spans, transforms


def mdl(path, poses, faces, uv, skin, flags=0, skins=1):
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
            skins,
            w,
            h,
            a.shape[1],
            len(faces),
            len(poses),
            0,
            flags,
            1,
        )
    )
    data += (bytes(4) + skin.tobytes()) * skins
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


def subset(poses, faces, uv, parts, names):
    """The named castings alone, with their own vertex numbers."""
    where = spans(parts, len(poses[0][1]))
    keep = np.concatenate([np.arange(*where[n]) for n in names])
    index = np.full(len(poses[0][1]), -1)
    index[keep] = np.arange(len(keep))
    return (
        [(n, p[keep]) for n, p in poses],
        index[faces[index[faces[:, 0]] >= 0]],
        np.asarray(uv)[keep],
    )


def hot(png):
    """The violet and pink light in a skin turned to furnace orange."""
    from io import BytesIO
    from PIL import Image

    image = Image.open(BytesIO(png))
    alpha = image.getchannel("A") if "A" in image.getbands() else None
    rgb = np.asarray(image.convert("RGB")).astype(float)
    peak = rgb.max(2)
    violet = np.clip((np.minimum(rgb[:, :, 0], rgb[:, :, 2]) - rgb[:, :, 1]) / 45, 0, 1)
    orange = np.clip(peak * 1.35, 0, 255)[:, :, None] * [1, 0.42, 0.04]
    rgb += (orange - rgb) * violet[:, :, None]
    image = Image.fromarray(rgb.astype("u1"))
    if alpha:
        image.putalpha(alpha)
    out = BytesIO()
    image.save(out, "PNG")
    return out.getvalue()


def wreck(poses, faces, uv, parts, name, seed):
    """A casting after a direct hit: buckled plates, nearly half of them gone, over an ember core."""
    rng = np.random.default_rng(seed)
    a, b = spans(parts, len(poses[0][1]))[name]
    rest, tiles = poses[0][1][a:b], np.asarray(uv)[a:b]
    middle = (rest.min(0) + rest.max(0)) / 2
    mine = faces[(faces[:, 0] >= a) & (faces[:, 0] < b)] - a
    points, tris, st = [middle + (rest - middle) * 0.86], [mine], [tiles % 64 + [0, 192]]
    count = len(rest)
    firsts = np.unique(mine[:, 0])
    for first, last in zip(firsts, [*firsts[1:], len(rest)]):
        if rng.random() < 0.45:
            continue
        plate = rest[first:last].copy()
        out = plate.mean(0) - middle
        out /= np.linalg.norm(out) + 1e-6
        if rng.random() < 0.55:
            # Bent out along one edge.
            plate[: len(plate) // 2] += out * rng.uniform(20, 95)
            plate += out * rng.uniform(2, 24)
        look = tiles[first:last]
        if rng.random() < 0.6:
            look = look % 64 + [64, 192]
        face = mine[mine[:, 0] == first] - first + count
        # Both sides show once a neighbour is missing.
        tris += [face, face[:, ::-1]]
        points.append(plate)
        st.append(look)
        count += len(plate)
    points = np.vstack(points)
    j = list(parts).index(name)
    return (
        [(n, points @ m[:, :3].T + m[:, 3]) for (n, _), m in zip(poses, transforms(poses, parts)[:, j])],
        np.vstack(tris),
        np.vstack(st),
    )


def sidestep(poses, parts):
    """Twelve 150 ms poses. Counter-rotate each planted foot against the
    server's 20 degree orbit. Keys are relative to the turning root."""
    from rigid_titan import rotation

    start = len(poses)
    rest = poses[0][1]
    pivot = np.array([1440.0, 0.0, 0.0])
    names = list(parts)
    for k in range(1, 13):
        phase = k / 12
        xyz = rest.copy()
        for name, i, j in zip(
            names, parts.values(), [*list(parts.values())[1:], len(rest)]
        ):
            if name in (
                "boot-1",
                "boot1",
                "Left_boot",
                "Right_boot",
                "Right_greave",
                "Left_greave",
            ):
                u = np.clip(
                    2 * phase - (name in ("boot1", "Left_boot", "Left_greave")), 0, 1
                )
                turn = 20 * (u * u * (3 - 2 * u) - phase)
                xyz[i:j] = (rest[i:j] - pivot) @ rotation(2, turn).T + pivot
                xyz[i:j, 2] += 133 * np.sin(np.pi * u) ** 2
            else:
                xyz[i:j, 2] += 47 * np.sin(phase * 2 * np.pi) ** 2
                xyz[i:j, 1] += 60 * np.sin(phase * 2 * np.pi)
        poses.append((f"step{k}", xyz))
    return [0, *range(start, start + 12)]


def titan(folder):
    pos, uv, faces, _, *rig = unpack_model(
        REPO / "Misc/titan_assets/agarthan-titan.glb"
    )
    keys = json.loads(Path(__file__).with_name("duel_motion.json").read_text())
    poses = [(name, p * 0.4) for name, p in skin_poses(pos, *rig, duel=keys)]
    from rigid_titan import castings

    parts, poses, faces, uv = castings(poses, faces, uv, rig)
    stride = sidestep(poses, parts)
    from duel_barrage import traverse, salvo_models

    clips = traverse(poses, parts)
    clips.update(flight(poses, parts, False))
    salvo_models(folder, mdl)
    base = REPO / "Misc/vq_pak/progs/titan/glacier_titan.mdl"
    skin = np.frombuffer(
        base.read_bytes(), offset=88, count=512 * 512, dtype="u1"
    ).reshape(512, 512)
    st = np.clip(np.rint(uv * 512), 0, 511)
    # The server reads the whole body for the hook. Players see it in groups,
    # so that the ones to shoot next can glow orange.
    mdl(folder / "duel.mdl", poses, faces, st, skin)
    solids(folder / "duel.hul", poses, faces, parts)
    looks = {s: Path(str(base) + s).read_bytes() for s in ("_0.png", "_0_glow.png")}
    for name, group in {
        "boots": ("Left_boot", "Right_boot"),
        "knees": ("Left_greave", "Right_greave"),
        "fists": ("Left_fist", "Right_fist"),
        "arms": ("Left_arm", "Right_arm"),
        "core": ("Crown_and_core",),
    }.items():
        path = folder / f"duel_{name}.mdl"
        mdl(path, *subset(poses, faces, st, parts, group), skin, skins=1 if name == "boots" else 2)
        for s, png in looks.items():
            Path(str(path) + s).write_bytes(png)
            if name != "boots":
                Path(str(path) + s.replace("_0", "_1")).write_bytes(hot(png))
    export(
        folder / "duel.glb",
        poses,
        faces,
        uv,
        parts,
        {
            "Idle": ([0, 1, 2, 3, 0], 0.65),
            "Orbit_step": (stride, 0.15),
            "Uppercut": ([0, *range(17, 23), 0], 0.45),
            "Low_hook": ([0, *range(23, 29), 0], 0.45),
            **clips,
            "Counter": ([0, 4, 5, 6, 7, 8, 9, 0], 0.45),
            "Collapse": ([0, 10, 11, 12, 13], 0.45),
            "Hit": ([0, 14, 15, 16, 0], 0.45),
        },
    )


def santa(folder):
    """Bake the independent boiler suit and its metal and emission atlases."""
    skin = np.zeros((256, 256), dtype="u1")
    # Riveted enamel plates, brass, dark iron, ermine, warm lamps, hazard tape.
    y, x = np.indices((64, 64))
    edge = np.minimum.reduce([x, 63 - x, y, 63 - y])
    rivets = (np.minimum(x, 63 - x) - 7) ** 2 + (np.minimum(y, 63 - y) - 7) ** 2 < 10
    for i, index in enumerate([72, 105, 4, 12, 235, 5, 8, 76, 246, 73, 8, 2]):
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
        (167, 18, 12),
        (109, 113, 122),
        (29, 27, 25),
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
        if i == 9:
            c[:] = [144, 23, 17]
            for angle in np.arange(6) * np.pi / 3:
                u = (x - 32) * np.cos(angle) + (y - 32) * np.sin(angle)
                v = (x - 32) * np.sin(angle) - (y - 32) * np.cos(angle)
                c[
                    (u > 0)
                    & (u < 25)
                    & ((abs(v) < 2.3) | ((abs(abs(v) - u + 12) < 2) & (u < 20)))
                ] = [233, 232, 213]
        if i in (4, 8):
            c[edge > 5] = color
            light[target] = np.clip(c * 0.78, 0, 255)
        rgb[target] = np.clip(c, 0, 255)
    # Two more tiles for his broken parts: ember and soot.
    heat = sum(np.sin(x * a + y * b + c) for a, b, c in [(0.1, 0.06, 0), (-0.05, 0.13, 2), (0.15, -0.1, 4)])
    heat = np.clip(0.5 + 0.2 * heat, 0, 1)[:, :, None]
    ember, soot = np.s_[192:, :64], np.s_[192:, 64:128]
    rgb[ember] = np.clip([120, 14, 3] + heat * [150, 75, 4] + heat**4 * [0, 90, 25], 0, 255)
    light[ember] = rgb[ember] * 0.85
    rgb[soot] = 26 + 26 * heat * [1, 0.8, 0.7]
    skin[ember], skin[soot] = 235, 2
    poses, faces, uv, groups = build()
    stride = sidestep(poses, groups)
    clips = flight(poses, groups, True)
    faces = np.asarray(faces)
    mdl(folder / "santa.mdl", poses, faces, uv, skin)
    solids(folder / "santa.hul", poses, faces, groups)
    # Same order as duel_sites in titan_fight.inc
    sites = ("pauldron1", "saw", "pauldron-1", "boiler")
    models = {"santa_body": subset(poses, faces, uv, groups, [g for g in groups if g not in sites])}
    for i, site in enumerate(sites):
        models[f"santa_part{i}"] = subset(poses, faces, uv, groups, [site])
        models[f"santa_wreck{i}"] = wreck(poses, faces, uv, groups, site, 40 + i)
    for name, mesh in models.items():
        mdl(folder / f"{name}.mdl", *mesh, skin)
        Image.fromarray(rgb).save(folder / f"{name}.mdl_0.png")
        Image.fromarray(light).save(folder / f"{name}.mdl_0_glow.png")
    export(
        folder / "santa.glb",
        poses,
        faces,
        np.asarray(uv) / 256,
        groups,
        {
            "Idle": ([*range(9), 0], 0.55),
            "Orbit_step": (stride, 0.15),
            **clips,
            "Rising_cut": ([0, *range(28, 42), 0], 0.4),
            "Low_cut": ([0, *range(42, 56), 0], 0.4),
            "Double_cut": ([0, *range(9, 23), 0], 0.4),
            "Hit": ([0, *range(23, 28)], 0.18),
        },
    )


def shutters(folder):
    """Four retracting castings around a white core. Reuse a quadrant as a gib."""
    from foundry import Frame, Forge

    skin = np.zeros((256, 256), dtype="u1")
    y, x = np.indices((64, 64))
    for i, index in enumerate((4, 8, 245, 254, 2)):
        edge = np.minimum.reduce([x, 63 - x, y, 63 - y])
        tile = (
            index
            + ((x * 7 + y * 11 + x * y) % 13 < 5)
            + (edge == 5) * 2
            - (edge < 5) * 2
        )
        skin[(i // 4) * 64 : (i // 4 + 1) * 64, i % 4 * 64 : i % 4 * 64 + 64] = (
            tile if index < 224 else index
        )
    base = Frame(np.zeros(3), np.eye(3))
    frames = []
    for k in range(2):
        mesh = Forge()
        for i in range(4):
            # Each wedge slides outward before it ejects on breakage.
            f = base.move(roll=90 * i).move(0, k * 70)

            def p(x, r, a):
                return f([x, r * np.cos(np.radians(a)), r * np.sin(np.radians(a))])

            prof = [
                (-48, 4),
                (-48, 99),
                (0, 108),
                (22, 91),
                (25, 71),
                (33, 67),
                (33, 4),
            ]
            for j, (a, b) in enumerate(zip(prof, prof[1:] + prof[:1])):
                for theta in (-43, -21.5, 0, 21.5):
                    mesh.panel(
                        [
                            p(*a, theta),
                            p(*a, theta + 21.5),
                            p(*b, theta + 21.5),
                            p(*b, theta),
                        ],
                        [0, 4, 1, 0, 1, 0, 4][j],
                    )
            for theta in (-43, 43):
                for j in range(1, len(prof) - 1):
                    mesh.panel(
                        [p(*prof[t], theta) for t in (0, j, j + 1)][
                            :: 1 if theta > 0 else -1
                        ],
                        4,
                    )
            if i == 0 and not k:
                mdl(
                    folder / "shard.mdl",
                    [("shard", 2.65 * (np.array(mesh.points) - [0, 57, 0]))],
                    np.array(mesh.faces),
                    mesh.uv,
                    skin,
                )
        mesh.lathe(
            base.move(pitch=90),
            [
                (-68, 43, 4),
                (-10, 76, 2),
                (8, 63, 3),
                (14, 47, 4),
                (15, 24, 3),
                (20, 14, 3),
            ],
            12,
        )
        frames.append(("exposed" if k else "sealed", np.array(mesh.points)))
    mdl(folder / "shutter.mdl", frames, np.array(mesh.faces), mesh.uv, skin)
