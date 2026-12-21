"""Use the skinned rig as a motion guide for separate, rigid stone castings."""

import numpy as np


def rotation(axis, angle):
    c, s = np.cos(np.radians(angle)), np.sin(np.radians(angle))
    a, b = (axis + 1) % 3, (axis + 2) % 3
    r = np.eye(3)
    r[a, a] = r[b, b] = c
    r[a, b], r[b, a] = -s, s
    return r


def fit(src, dst):
    # Proper orthogonal Procrustes fit, forbidding reflection and scale.
    u, _, vt = np.linalg.svd((src - src.mean(0)).T @ (dst - dst.mean(0)))
    u[:, -1] *= np.linalg.det(u @ vt)
    return u @ vt


def castings(poses, faces, uv, rig):
    nodes, joints, ids, weights, _ = rig
    rest = poses[0][1]
    centres = rest[faces].mean(1)
    x, y, z = centres.T
    # Cut on face boundaries so UV islands and winding survive the split.
    # The original automatic weights spill across the hips and into the halo.
    names = [nodes[j]["name"].split(":")[-1] for j in joints]
    arms = np.array([("Arm" in n or "Hand" in n) for n in names])
    influence = (weights * arms[ids]).sum(1)[faces].mean(1)
    limb = (np.abs(y) > 740) | ((influence > 0.52) & (np.abs(y) > 475))
    side = (y > 0).astype(int)
    groups = np.select(
        [z < 345, limb & (z > 820) & (z < 1630), limb & (z >= 1630), z < 1590],
        [side * 7, 3 + side, 5 + side, 1 + side * 7],
        default=2,
    )
    # Duplicate the perimeter vertices, cap cut edges with inset stone walls.
    # Keep the original outside vertices first for grapple and socket lookup.
    parts = []
    for i in range(9):
        ids, tris = np.unique(faces[groups == i], return_inverse=True)
        tris = tris.reshape(-1, 3)
        p = rest[ids]
        edges = np.concatenate([tris[:, [j, (j + 1) % 3]] for j in range(3)])
        welded = np.unique(p.round(2), axis=0, return_inverse=True)[1].ravel()
        _, freq = np.unique(np.sort(welded[edges], axis=1), axis=0, return_inverse=True)
        boundary = edges[np.bincount(freq.ravel())[freq.ravel()] == 1]
        rim, local = np.unique(boundary, return_inverse=True)
        a, b = boundary.T
        c, d = local.reshape(-1, 2).T + len(p)
        shell = np.vstack([p, p[rim] * 0.62 + p.mean(0) * 0.38, p.mean(0)])
        tri = np.vstack(
            [
                tris,
                np.column_stack([b, a, c]),
                np.column_stack([b, c, d]),
                np.column_stack([d, c, np.full(len(d), len(shell) - 1)]),
            ]
        )
        st = np.vstack([uv[ids], uv[ids[rim]], uv[ids[0]]])
        parts.append((ids, shell, tri, st))
    result = []
    for name, guide in poses:
        # Rock over the ankle bearings. The feet remain fixed throughout.
        pitch = {
            "charge2": -3,
            "charge3": -5,
            "strike1": 23,
            "strike2": 18,
            "strike3": 4,
            "recoil1": -6,
            "recoil2": -4,
            "fall2": -4,
            "fall3": -10,
            "fall4": -18,
        }.get(name, 0)
        ankle = np.array([0.0, 0.0, 345.0])
        hip = np.array([0.0, 0.0, 1590.0])
        legs = rotation(1, pitch)
        moved = (hip - ankle) @ legs.T + ankle
        lean = rotation(1, pitch * 0.6)
        chunks = []
        for i, (ids, shell, _, _) in enumerate(parts):
            if i in (0, 7):
                xyz = shell
            elif i in (1, 8):
                xyz = (shell - ankle) @ legs.T + ankle
            else:
                r = fit(rest[ids], guide[ids])
                xyz = (shell - rest[ids].mean(0)) @ r + guide[ids].mean(0)
                xyz = (xyz - hip) @ lean.T + moved
            chunks.append(xyz)
        result.append((name, np.vstack(chunks)))
    offsets = np.cumsum([0] + [len(s) for _, s, _, _ in parts])
    names = [
        "Right_boot",
        "Right_greave",
        "Crown_and_core",
        "Right_fist",
        "Left_fist",
        "Right_arm",
        "Left_arm",
        "Left_boot",
        "Left_greave",
    ]
    return (
        dict(zip(names, map(int, offsets))),
        result,
        np.vstack([tri + offsets[i] for i, (_, _, tri, _) in enumerate(parts)]),
        np.vstack([st for _, _, _, st in parts]),
    )
