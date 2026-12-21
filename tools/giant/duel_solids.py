"""Collision for the duel's mechs: convex hulls per rigid casting, and each casting's transform in every pose.

Layout, little endian: "DHUL", parts, poses, hulls; poses x parts x 3x4 row-major floats (rest to pose);
then per hull: part, verts, planes; verts x 3 floats; planes x (normal, index of a vertex on it).
"""

import struct

import numpy as np
from scipy.spatial import ConvexHull, QhullError

from rigid_titan import fit

k = np.arange(48) + 0.5
polar, azimuth = np.arccos(1 - 2 * k / 48), np.pi * (1 + 5**0.5) * k
DIRECTIONS = np.vstack(
    [
        np.column_stack([np.cos(azimuth) * np.sin(polar), np.sin(azimuth) * np.sin(polar), np.cos(polar)]),
        np.eye(3),
        -np.eye(3),
    ]
)


def spans(parts, total):
    starts = list(parts.values())
    return dict(zip(parts, zip(starts, [*starts[1:], total])))


def transforms(poses, parts):
    """(pose, part) -> 3x4 taking rest-pose points to that pose."""
    rest = poses[0][1]
    out = np.zeros((len(poses), len(parts), 3, 4))
    for j, (a, b) in enumerate(spans(parts, len(rest)).values()):
        centre = rest[a:b].mean(0)
        for i, (_, p) in enumerate(poses):
            r = fit(rest[a:b], p[a:b])
            out[i, j, :, :3] = r.T
            out[i, j, :, 3] = p[a:b].mean(0) - centre @ r
            assert abs(rest[a:b] @ r + out[i, j, :, 3] - p[a:b]).max() < 2, "a casting bends"
    return out


def components(points, faces):
    welded = np.unique(points.round(0), axis=0, return_inverse=True)[1].ravel()[faces]
    label = np.arange(welded.max() + 1)
    while True:
        before = label.copy()
        low = label[welded].min(1)
        for c in range(3):
            np.minimum.at(label, welded[:, c], low)
        if np.array_equal(before, label):
            break
    owner = label[welded[:, 0]]
    return [points[faces[owner == o]] for o in np.unique(owner)]


def cut(tris, axis, at):
    """Triangles on each side of a plane, clipped to it."""
    sides = []
    for sign in (1, -1):
        out = []
        for t in tris:
            d = sign * (at - t[:, axis])
            if (d >= 0).all():
                out.append(t)
            elif (d > 0).any():
                poly = []
                for i in range(3):
                    p, q, dp, dq = t[i], t[i - 2], d[i], d[i - 2]
                    if dp >= 0:
                        poly.append(p)
                    if dp * dq < 0:
                        poly.append(p + (q - p) * dp / (dp - dq))
                out += [np.array([poly[0], poly[i], poly[i + 1]]) for i in range(1, len(poly) - 1)]
        sides.append(np.array(out).reshape(-1, 3, 3))
    return sides


def hull(points):
    try:
        return ConvexHull(points)
    except (QhullError, ValueError):
        return None


def decompose(tris, slack, least):
    """Split until no surface lies deeper than slack inside its hull."""
    points = tris.reshape(-1, 3)
    size = np.ptp(points, axis=0)
    whole = hull(points)
    if whole is None or size.max() < 60:
        return []
    centres = tris.mean(1)
    area = np.linalg.norm(np.cross(tris[:, 1] - tris[:, 0], tris[:, 2] - tris[:, 0]), axis=1)
    depth = -(centres @ whole.equations[:, :3].T + whole.equations[:, 3]).max(1)
    if np.average(depth > slack, weights=area + 1e-6) < 0.06 or size.max() < least:
        return [points[whole.vertices]]
    best = None
    for axis in range(3):
        if size[axis] < least * 0.8:
            continue
        for u in (0.3, 0.5, 0.7):
            sides = cut(tris, axis, points[:, axis].min() + u * size[axis])
            hulls = [hull(s.reshape(-1, 3)) if len(s) else None for s in sides]
            if None in hulls:
                continue
            volume = sum(h.volume for h in hulls)
            if best is None or volume < best[0]:
                best = volume, sides
    if best is None or best[0] > whole.volume * 0.97:
        return [points[whole.vertices]]
    return [h for s in best[1] for h in decompose(s, slack, least)]


def solids(path, poses, faces, parts, slack=55, least=260):
    rest = poses[0][1]
    out, points = [], 0
    for j, (a, b) in enumerate(spans(parts, len(rest)).values()):
        mine = faces[(faces[:, 0] >= a) & (faces[:, 0] < b)]
        for tris in components(rest, mine):
            for cloud in decompose(tris, slack, least):
                cloud = cloud[np.unique((cloud @ DIRECTIONS.T).argmax(0))]
                shape = hull(cloud)
                if shape is None or np.ptp(cloud, axis=0).max() < 60:
                    continue
                normals, first = np.unique(shape.equations[:, :3].round(2), axis=0, return_index=True)
                data = struct.pack("<3i", j, len(cloud), len(normals)) + cloud.astype("<f4").tobytes()
                for f in first:
                    n = shape.equations[f, :3]
                    data += struct.pack("<3fi", *n, (cloud @ n).argmax())
                out.append(data)
                points += len(normals)
    xf = transforms(poses, parts)
    path.write_bytes(
        b"DHUL" + struct.pack("<3i", len(parts), len(poses), len(out)) + xf.astype("<f4").tobytes() + b"".join(out)
    )
    print(f"{path.name}: {len(out)} hulls, {points} planes")
