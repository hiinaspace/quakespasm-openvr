#!/usr/bin/env python3
"""Geometry for the stills sheet (stills.py sheet): what a cave mission looks like in plan, in section and at the
player's height, from the cave mesh the server exported (<map>-<seed>-cave.glb) and the marks it printed.

Everything here is numpy and Pillow, no engine. Units are Quake units (a player hull is 32 x 32 x 56, the eye 46 above
the floor, a step 18). A floor is a triangle whose normal has z of at least 0.55 (terrain_slope), a floor cell is
walkable when the nearest surface above it is 58 or more away. `walk_graph` joins walkable cells whose floors are within
a step of each other, so the path from the start to the drill, and how far the rest of the cave is from either, come
from the mesh and not from a guess.
"""
from __future__ import annotations

import heapq
import math
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sessionlib  # noqa: E402

CELL = 16.0
ZBIN = 8.0
SLOPE = 0.55
HEAD = 58.0
STEP = 24.0
PLAYER_W, PLAYER_H, EYE = 32.0, 56.0, 46.0
ORIGIN_ABOVE_FLOOR = 24.0  # a player standing on a floor: the hull mins z is -24


class Cave:
    def __init__(self, glb: Path):
        pos, nrm, _col, tri = sessionlib.read_glb(Path(glb))
        self.glb = Path(glb)
        p = pos[tri].astype(np.float64)
        n = np.cross(p[:, 1] - p[:, 0], p[:, 2] - p[:, 0])
        ln = np.linalg.norm(n, axis=1) + 1e-9
        self.nz = n[:, 2] / ln
        self.tri_p = p
        self.lo, self.hi = pos.min(axis=0).astype(float), pos.max(axis=0).astype(float)
        # four samples a triangle (centroid and edge midpoints) so a big flat triangle still marks its cells
        samples = [p.mean(axis=1), (p[:, 0] + p[:, 1]) / 2, (p[:, 1] + p[:, 2]) / 2, (p[:, 2] + p[:, 0]) / 2]
        self.W = int((self.hi[0] - self.lo[0]) / CELL) + 3
        self.H = int((self.hi[1] - self.lo[1]) / CELL) + 3
        self.zn = int((self.hi[2] - self.lo[2]) / ZBIN) + 4
        floor_pts = np.concatenate([s[self.nz > SLOPE] for s in samples])
        ceil_pts = np.concatenate([s[self.nz < -0.3] for s in samples])
        self.floor_keys = np.unique(self._keys(floor_pts))
        ceil_keys = np.unique(self._keys(ceil_pts))
        # headroom of every floor key: next ceiling key above it in the same cell
        idx = np.searchsorted(ceil_keys, self.floor_keys + 1)
        ok = np.ones(len(self.floor_keys), bool)
        has = idx < len(ceil_keys)
        nxt = np.where(has, ceil_keys[np.minimum(idx, len(ceil_keys) - 1)], 0)
        same = has & (nxt // self.zn == self.floor_keys // self.zn)
        gap = (nxt % self.zn - self.floor_keys % self.zn) * ZBIN
        ok[same & (gap < HEAD)] = False
        self.walk_keys = self.floor_keys[ok]
        self.blocked_keys = self.floor_keys[~ok]

    def ray(self, e, d, limit):
        """Distance along unit d from point e to the first mesh triangle (Moller-Trumbore, both faces), or `limit`."""
        e = np.asarray(e, float)
        end = e + d * limit
        lo, hi = np.minimum(e, end) - 1.0, np.maximum(e, end) + 1.0
        tp = self.tri_p
        m = (tp.max(axis=1) >= lo).all(axis=1) & (tp.min(axis=1) <= hi).all(axis=1)
        if not m.any():
            return limit
        t = tp[m]
        e1, e2 = t[:, 1] - t[:, 0], t[:, 2] - t[:, 0]
        h = np.cross(d, e2)
        a = (e1 * h).sum(axis=1)
        ok = np.abs(a) > 1e-9
        f = np.where(ok, 1.0 / np.where(ok, a, 1.0), 0.0)
        sv = e - t[:, 0]
        u = f * (sv * h).sum(axis=1)
        q = np.cross(sv, e1)
        v = f * (q * d).sum(axis=1)
        dist = f * (q * e2).sum(axis=1)
        hit = ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (dist > 0.5)
        return float(dist[hit].min()) if hit.any() else limit

    def _keys(self, pts):
        ix = ((pts[:, 0] - self.lo[0]) / CELL).astype(np.int64) + 1
        iy = ((pts[:, 1] - self.lo[1]) / CELL).astype(np.int64) + 1
        iz = ((pts[:, 2] - self.lo[2]) / ZBIN).astype(np.int64) + 1
        return (iy * self.W + ix) * self.zn + iz

    def decode(self, keys):
        cell, iz = np.divmod(keys, self.zn)
        iy, ix = np.divmod(cell, self.W)
        return (ix - 1) * CELL + self.lo[0] + CELL / 2, (iy - 1) * CELL + self.lo[1] + CELL / 2, (iz - 1) * ZBIN + self.lo[2] + ZBIN / 2


def walk_graph(cave: Cave):
    """Nodes are the walkable floor keys; the neighbours of a node are walkable keys in the 5x5 cells around it with a
    floor within STEP. Returns (xyz array, neighbour lists)."""
    keys = cave.walk_keys
    x, y, z = cave.decode(keys)
    xyz = np.stack([x, y, z], axis=1)
    cells: dict[int, list[int]] = {}
    cell_of = keys // cave.zn
    for i, c in enumerate(cell_of.tolist()):
        cells.setdefault(c, []).append(i)
    nb: list[list[int]] = [[] for _ in range(len(keys))]
    W = cave.W
    offs = [(dx, dy) for dy in range(-2, 3) for dx in range(-2, 3) if (dx, dy) != (0, 0)]
    zs = z.tolist()
    for i, c in enumerate(cell_of.tolist()):
        zi = zs[i]
        out = nb[i]
        for dx, dy in offs:
            for j in cells.get(c + dy * W + dx, ()):
                if abs(zs[j] - zi) <= STEP:
                    out.append(j)
    return xyz, nb


def snap(xyz, p, limit=160.0):
    d = np.linalg.norm(xyz - np.asarray(p, float), axis=1)
    i = int(d.argmin())
    return (i, float(d[i])) if d[i] <= limit else (None, float(d[i]))


def dijkstra(xyz, nb, src):
    dist = np.full(len(xyz), np.inf)
    prev = np.full(len(xyz), -1, np.int64)
    dist[src] = 0.0
    pq = [(0.0, src)]
    while pq:
        d, i = heapq.heappop(pq)
        if d > dist[i]:
            continue
        xi, yi = xyz[i, 0], xyz[i, 1]
        for j in nb[i]:
            nd = d + math.hypot(xyz[j, 0] - xi, xyz[j, 1] - yi) + 0.25 * abs(xyz[j, 2] - xyz[i, 2])
            if nd < dist[j]:
                dist[j] = nd
                prev[j] = i
                heapq.heappush(pq, (nd, j))
    return dist, prev


def path_to(prev, dst):
    out = []
    i = dst
    while i >= 0:
        out.append(i)
        i = int(prev[i])
    return out[::-1]


def along(xyz, path, back_from_end, length=None):
    """Node index on `path` that is `back_from_end` units (along the path) before its end."""
    acc = 0.0
    for k in range(len(path) - 1, 0, -1):
        acc += math.hypot(*(xyz[path[k]][:2] - xyz[path[k - 1]][:2]))
        if acc >= back_from_end:
            return path[k - 1]
    return path[0]


def yaw_to(a, b):
    return math.degrees(math.atan2(b[1] - a[1], b[0] - a[0]))


def pitch_to(eye, target):
    dx = math.hypot(target[0] - eye[0], target[1] - eye[1])
    return -math.degrees(math.atan2(target[2] - eye[2], max(dx, 1.0)))


def plan_views(cave: Cave, marks: dict, mission: str):
    """The four engine views: approach, eye height at the drill (or the mission's goal), lane looking back, retreat.
    Each is {name, why, origin, pitch, yaw} with origin the player's origin (setpos), eye = origin z + 22."""
    xyz, nb = walk_graph(cave)
    info = {"nodes": len(xyz)}
    start, sd = snap(xyz, marks["start"])
    goal_name = "drill" if "drill" in marks else "target0" if "target0" in marks else "start"
    goal_p = marks[goal_name]
    goal, gd = snap(xyz, goal_p)
    beacon, bd = snap(xyz, marks["beacon"]) if "beacon" in marks else (None, 0)
    if start is None or goal is None:
        raise SystemExit(f"sheet: start or {goal_name} is not on a walkable floor in {cave.glb.name} (start {sd:.0f}, goal {gd:.0f} units off)")
    dist_s, prev_s = dijkstra(xyz, nb, start)
    reach = np.isfinite(dist_s)
    info.update(goal_floor=float(xyz[goal][2]), reachable=int(reach.sum()), snap_start=sd, snap_goal=gd, goal=goal_name)
    if not np.isfinite(dist_s[goal]):
        raise SystemExit(f"sheet: no walkable route from the start to the {goal_name}")
    path_in = path_to(prev_s, goal)
    info["path_start_goal"] = float(dist_s[goal])
    dist_g, prev_g = dijkstra(xyz, nb, goal)
    path_out = path_to(prev_g, beacon) if beacon is not None and np.isfinite(dist_g[beacon]) else None
    info["path_goal_beacon"] = float(dist_g[beacon]) if path_out else None

    def origin(i):
        return [float(xyz[i, 0]), float(xyz[i, 1]), float(xyz[i, 2] + ORIGIN_ABOVE_FLOOR)]

    def eye(o):
        return [o[0], o[1], o[2] + 22.0]

    def free_dist(e, d, limit=900.0):
        """Distance a ray from eye e along unit d travels before the mesh or the drill (a 44-unit sphere) stops it."""
        return min(cave.ray(e, d, limit), sphere_hit(e, d, goal_p, 44.0, limit))

    def sphere_hit(e, d, c, r, limit):
        c = np.asarray(c, float) + np.array([0, 0, 28.0])
        oc = c - np.asarray(e, float)
        tca = float(oc @ d)
        if tca < 0:
            return limit
        d2 = float(oc @ oc) - tca * tca
        return tca - math.sqrt(r * r - d2) if d2 < r * r else limit

    def dir_of(yaw, pitch=0.0):
        a, b = math.radians(yaw), math.radians(pitch)
        return np.array([math.cos(a) * math.cos(b), math.sin(a) * math.cos(b), -math.sin(b)])

    def pose_toward(o, target, pitch=None):
        e = eye(o)
        yaw = yaw_to(o, target)
        return yaw, (pitch_to(e, target) if pitch is None else pitch)

    def around(i, lo_r, hi_r, ang, spread=65.0):
        """Walkable nodes 96-128 (lo_r..hi_r) units from the goal in the direction `ang` +- spread, reachable from the start."""
        d = np.hypot(xyz[:, 0] - goal_p[0], xyz[:, 1] - goal_p[1])
        sel = np.nonzero((d >= lo_r) & (d <= hi_r) & reach)[0]
        out = []
        for j in sel.tolist():
            a = math.degrees(math.atan2(xyz[j, 1] - goal_p[1], xyz[j, 0] - goal_p[0]))
            if abs((a - ang + 180) % 360 - 180) <= spread:
                out.append(j)
        return out

    def lane_pose(ang, name, why, avoid=None):
        """Stand 96-128 units from the goal on the side `ang`, looking away from it down that lane, where a forward
        trace of 64 units is clear; of those the one that sees farthest."""
        best = None
        for j in around(goal, 96.0, 128.0, ang):
            o = origin(j)
            look = math.degrees(math.atan2(xyz[j, 1] - goal_p[1], xyz[j, 0] - goal_p[0]))
            e = eye(o)
            for dy in (0.0, 25.0, -25.0, 50.0, -50.0):
                if avoid is not None and abs((look + dy - avoid + 180) % 360 - 180) < 60.0:
                    continue
                d = dir_of(look + dy)
                fd = free_dist(e, d)
                if fd >= 64.0 and (best is None or fd > best[0]):
                    best = (fd, o, look + dy)
        if best is None:
            raise SystemExit(f"sheet: no clear pose for {name}")
        return {"name": name, "why": why + f" (clear {best[0]:.0f} units ahead)", "origin": best[1], "pitch": 0.0, "yaw": best[2]}

    views = []
    # 1 approach: the route point 800 units before the goal (stepping back a little if need be), aimed at the next route
    # waypoint at least 300 units ahead that the eye can see
    chosen = None
    for extra in (0, 100, 200, 300, -100, -200, 400, 500):
        a = along(xyz, path_in, 800.0 + extra)
        k0 = path_in.index(a)
        o = origin(a)
        e = eye(o)
        acc, k = 0.0, k0
        while k + 1 < len(path_in):
            acc += math.hypot(*(xyz[path_in[k + 1]][:2] - xyz[path_in[k]][:2]))
            k += 1
            if acc < 300.0:
                continue
            tgt = xyz[path_in[k]] + np.array([0, 0, 46.0])
            v = tgt - np.asarray(e)
            dist = float(np.linalg.norm(v))
            if free_dist(e, v / dist, dist) >= dist - 1.0:
                chosen = (o, tgt, acc, dist)
                break
        if chosen:
            break
    if not chosen:
        raise SystemExit("sheet: no clear approach view")
    o, tgt, acc, dist = chosen
    yaw, pitch = pose_toward(o, tgt)
    views.append({"name": "approach", "why": f"on the route about 800 units before the {goal_name}, looking at the route {acc:.0f} units on (clear line of sight)", "origin": o, "pitch": pitch, "yaw": yaw})
    # 2 eye height at the goal: 110 units short of it on the route, looking at it
    g1 = path_in[-1]
    for nid in reversed(path_in):
        g1 = nid
        if math.hypot(xyz[nid][0] - goal_p[0], xyz[nid][1] - goal_p[1]) >= 130.0:
            break
    o = origin(g1)
    t = [goal_p[0], goal_p[1], goal_p[2] + 28.0]
    views.append({"name": "eye_at_" + goal_name, "why": "player eye height, 130+ units short of the " + goal_name, "origin": o, "pitch": pitch_to(eye(o), t), "yaw": yaw_to(o, goal_p)})
    # 3 lane looking back: stand on the side the party came from, look away from the goal down the lane
    back = path_in[max(0, path_in.index(along(xyz, path_in, 400.0)))]
    ang_back = math.degrees(math.atan2(xyz[back][1] - goal_p[1], xyz[back][0] - goal_p[0]))
    views.append(lane_pose(ang_back, "lane_back", "96-128 units from the " + goal_name + " on the side the party came from, looking back down the lane"))
    # 4 retreat: the same from the side of the way out (beacon), or opposite the lane without a route
    if path_out:
        fwd = path_out[min(len(path_out) - 1, 25)]
        ang_out = math.degrees(math.atan2(xyz[fwd][1] - goal_p[1], xyz[fwd][0] - goal_p[0]))
        try:
            views.append(lane_pose(ang_out, "retreat", "96-128 units from the " + goal_name + " on the side of the way out, looking down it", avoid=views[-1]["yaw"]))
        except SystemExit:
            views.append(lane_pose(ang_back + 180.0, "retreat", "96-128 units from the " + goal_name + ", on the far side from the lane (the way out shares the lane), looking away", avoid=views[-1]["yaw"], ))
    else:
        views.append(lane_pose(ang_back + 180.0, "retreat", "96-128 units from the " + goal_name + ", opposite the lane (no route to the beacon found)", avoid=views[-1]["yaw"]))
    # 5 from_drill_wide: about 250 back along the route, 48 above eye height, looking at the goal so the room reads
    wide = None
    tgt = np.array([goal_p[0], goal_p[1], goal_p[2] + 28.0])
    best = None
    for j in around(goal, 200.0, 300.0, 0.0, spread=181.0):
        o = origin(j)
        o[2] += 48.0
        e = eye(o)
        v = tgt - np.asarray(e)
        dist = float(np.linalg.norm(v))
        if cave.ray(e, v / dist, dist) < dist - 60.0:
            continue
        clear = min(cave.ray(e, dir_of(a_, 0.0), 120.0) for a_ in range(0, 360, 45))
        score = min(clear, 120.0) - abs(dist - 250.0) * 0.1
        if clear >= 60.0 and (best is None or score > best[0]):
            best = (score, o, dist)
    if best is None:
        raise SystemExit("sheet: no clear wide pose")
    wide = (best[1], tgt, best[2])
    o, tgt, back_d = wide
    yaw, pitch = pose_toward(o, tgt)
    views.append({"name": "from_" + goal_name + "_wide", "why": f"{back_d:.0f} units from the {goal_name}, 48 above eye height, looking at it with clear space around the camera", "origin": o, "pitch": pitch, "yaw": yaw})
    # walkable area, overall and within the hold radius of the goal
    gx, gy = goal_p[0], goal_p[1]
    cellxy = {(int(round(x / CELL)), int(round(y / CELL))) for x, y, _ in xyz.tolist()}
    reach_xy = {(int(round(x / CELL)), int(round(y / CELL))) for x, y, _ in xyz[reach].tolist()}
    near = [(cx, cy) for cx, cy in reach_xy if math.hypot(cx * CELL - gx, cy * CELL - gy) <= 700.0]
    foot = PLAYER_W * PLAYER_W
    info.update(
        walk_area=len(cellxy) * CELL * CELL,
        reach_area=len(reach_xy) * CELL * CELL,
        near_area=len(near) * CELL * CELL,
        footprint=foot,
        blocked_cells=len(cave.blocked_keys),
    )
    info["path_in"] = [xyz[i].tolist() for i in path_in[:: max(1, len(path_in) // 400)]]
    info["path_out"] = [xyz[i].tolist() for i in path_out[:: max(1, len(path_out) // 400)]] if path_out else []
    info["reach_xy"] = reach_xy
    info["walk_xy"] = cellxy
    return views, info


# ------------------------------------------------------------------------------------------------------------------
# Drawing
# ------------------------------------------------------------------------------------------------------------------

def font(size=14):
    for name in ("DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            pass
    return ImageFont.load_default()


def ramp(t):
    t = np.clip(t, 0, 1)[..., None]
    lo, mid, hi = np.array([30, 40, 80]), np.array([70, 160, 200]), np.array([240, 248, 255])
    return np.where(t < 0.5, lo + (mid - lo) * (t * 2), mid + (hi - mid) * (t * 2 - 1)).astype(np.uint8)


def plan_image(cave: Cave, marks: dict, views, info, px_per_cell=2, size_limit=None):
    """Top-down: every floor by height (grey), the walkable floor coloured, what the start can reach brighter, the route
    start -> goal -> beacon, the view positions and arrows, a 500-unit scale bar and real-size player squares."""
    lo, hi = cave.lo, cave.hi
    w, h = cave.W, cave.H
    img = np.full((h, w, 3), 10, np.uint8)
    # all floors, dim
    fx, fy, fz = cave.decode(cave.floor_keys)
    col = lambda z: ramp((z - lo[2]) / max(1.0, hi[2] - lo[2]))
    order = np.argsort(fz)
    ix = ((fx[order] - lo[0]) / CELL).astype(int) + 1
    iy = h - 1 - (((fy[order] - lo[1]) / CELL).astype(int) + 1)
    img[iy, ix] = (col(fz[order]) * 0.35).astype(np.uint8)
    wx, wy, wz = cave.decode(cave.walk_keys)
    order = np.argsort(wz)
    ix = ((wx[order] - lo[0]) / CELL).astype(int) + 1
    iy = h - 1 - (((wy[order] - lo[1]) / CELL).astype(int) + 1)
    img[iy, ix] = (col(wz[order]) * 0.7).astype(np.uint8)
    for cx, cy in info["reach_xy"]:
        gx_, gy_ = int(cx + (-lo[0] / CELL) + 1), h - 1 - int(cy + (-lo[1] / CELL) + 1)
        if 0 <= gx_ < w and 0 <= gy_ < h:
            img[gy_, gx_] = np.clip(img[gy_, gx_].astype(int) * 1.35 + 20, 0, 255)
    S = px_per_cell
    im = Image.fromarray(img).resize((w * S, h * S), Image.NEAREST)
    d = ImageDraw.Draw(im)
    f = font(13)

    def P(x, y):
        return ((x - lo[0]) / CELL + 1.5) * S, (h - 1 - ((y - lo[1]) / CELL + 1.5)) * S + S

    for key, colr in (("path_in", (255, 190, 60)), ("path_out", (120, 255, 150))):
        pts = [P(p[0], p[1]) for p in info[key]]
        if len(pts) > 1:
            d.line(pts, fill=colr, width=2)
    cols = [(255, 80, 80), (255, 210, 60), (120, 170, 255), (255, 120, 255)]
    for name, p in marks.items():
        x, y = P(p[0], p[1])
        d.ellipse([x - 7, y - 7, x + 7, y + 7], outline=(255, 255, 255), width=2)
        d.text((x + 9, y - 8), name, fill=(255, 255, 255), font=f)
    for k, v in enumerate(views):
        x, y = P(v["origin"][0], v["origin"][1])
        c = cols[k % len(cols)]
        a = math.radians(v["yaw"])
        d.line([x, y, x + math.cos(a) * 34, y - math.sin(a) * 34], fill=c, width=3)
        d.ellipse([x - 5, y - 5, x + 5, y + 5], fill=c)
        d.text((x + 6, y + 4), str(k + 1), fill=c, font=f)
    # real-size player squares at the goal and a 500-unit bar
    gx, gy = P(*[marks.get("drill") or marks.get("target0") or marks["start"]][0][:2])
    sq = PLAYER_W / CELL * S
    for k in range(5):
        d.rectangle([gx + 14 + k * (sq + 2), gy + 14, gx + 14 + k * (sq + 2) + sq, gy + 14 + sq], outline=(255, 90, 90))
    bar = 500.0 / CELL * S
    d.rectangle([10, im.size[1] - 22, 10 + bar, im.size[1] - 18], fill=(255, 255, 255))
    d.text((12, im.size[1] - 40), "500 units  (red squares: five player footprints, 32 x 32)", fill=(255, 255, 255), font=f)
    return im


def section_image(cave: Cave, a_xy, b_xy, marks=None, mpp=3.0, band=20.0, title="", floor_z=None, figure_xy=None):
    """A vertical section along the line a -> b: the mesh cut by that plane, plus faint triangles within `band` units of
    it. Horizontal axis is distance along the line; a player-size figure stands at the end (b)."""
    a, b = np.asarray(a_xy, float), np.asarray(b_xy, float)
    ln = float(np.linalg.norm(b - a))
    u = (b - a) / max(ln, 1e-6)
    nrm = np.array([-u[1], u[0]])
    pad = 400.0
    s0, s1 = -pad, ln + pad
    p = cave.tri_p
    rel = p[:, :, :2] - a
    side = rel @ nrm  # (n,3) signed distance to the plane
    along_ = rel @ u
    near = (np.abs(side).min(axis=1) < band) | (np.sign(side).min(axis=1) != np.sign(side).max(axis=1))
    near &= (along_.max(axis=1) > s0) & (along_.min(axis=1) < s1)
    zlo, zhi = float(cave.lo[2]), float(cave.hi[2])
    cut = p[near][:, :, 2]
    if len(cut):
        zlo, zhi = max(zlo, float(cut.min()) - 40.0), min(zhi, float(cut.max()) + 40.0)
    W, H = int((s1 - s0) / mpp), int((zhi - zlo) / mpp)
    im = Image.new("RGB", (W, H), (10, 10, 14))
    d = ImageDraw.Draw(im)

    def X(s):
        return (s - s0) / mpp

    def Y(z):
        return H - (z - zlo) / mpp

    idx = np.nonzero(near)[0]
    for t in idx:
        sd = side[t]
        if np.sign(sd).min() != np.sign(sd).max():
            pts = []
            for i, j in ((0, 1), (1, 2), (2, 0)):
                if (sd[i] > 0) != (sd[j] > 0):
                    f = sd[i] / (sd[i] - sd[j])
                    pts.append((along_[t][i] + (along_[t][j] - along_[t][i]) * f, p[t][i][2] + (p[t][j][2] - p[t][i][2]) * f))
            if len(pts) == 2:
                nz = cave.nz[t]
                c = (235, 245, 255) if nz > SLOPE else (110, 170, 230) if nz < -0.3 else (160, 160, 175)
                d.line([X(pts[0][0]), Y(pts[0][1]), X(pts[1][0]), Y(pts[1][1])], fill=c, width=2)
        else:
            # within the band but not cut: a dot per vertex, dim
            for i in range(3):
                d.point([X(along_[t][i]), Y(p[t][i][2])], fill=(46, 56, 78))
    # player-size figure and eye line at the end, and a 200-unit bar
    if floor_z is not None:
        x0 = X(ln if figure_xy is None else float((np.asarray(figure_xy) - a) @ u))
        fl = floor_z
        d.rectangle([x0 - PLAYER_W / 2 / mpp, Y(fl + PLAYER_H), x0 + PLAYER_W / 2 / mpp, Y(fl)], outline=(255, 80, 80))
        d.line([x0 - 14 / mpp, Y(fl + EYE), x0 + 14 / mpp, Y(fl + EYE)], fill=(255, 220, 60))
    d.rectangle([12, H - 18, 12 + 200 / mpp, H - 15], fill=(255, 255, 255))
    d.text((12, H - 36), f"200 units; red: a player (32 x 56, eye line yellow) at the end of the line. {title}", fill=(255, 255, 255), font=font(13))
    for name, q in (marks or {}).items():
        sq_ = (np.asarray(q[:2]) - a) @ u
        if s0 < sq_ < s1 and abs((np.asarray(q[:2]) - a) @ nrm) < 300:
            d.ellipse([X(sq_) - 5, Y(q[2]) - 5, X(sq_) + 5, Y(q[2]) + 5], outline=(255, 255, 255))
            d.text((X(sq_) + 7, Y(q[2]) - 14), name, fill=(255, 255, 255), font=font(13))
    return im


def compose(stills, plan_im, sec_im, header, lines, views, out: Path):
    """stills: list of 4 images (any size); the sheet is one PNG."""
    f, fb = font(14), font(20)
    cw, ch = 640, 360
    gridw = cw * 2
    right_w = 760
    top_h = 3 * (ch + 22) + 8
    W = gridw + right_w
    sec = sec_im.copy()
    scale = W / sec.size[0]
    sec = sec.resize((W, max(1, int(sec.size[1] * scale))), Image.LANCZOS)
    plan = plan_im.copy()
    plan.thumbnail((right_w - 8, top_h - 150))
    H = 62 + top_h + 6 + sec.size[1] + 8
    sheet = Image.new("RGB", (W, H), (16, 16, 20))
    d = ImageDraw.Draw(sheet)
    d.text((10, 8), header, fill=(255, 255, 255), font=fb)
    d.text((10, 34), "   ".join(lines[:2]), fill=(190, 200, 215), font=f)
    y0 = 62
    for k, im in enumerate(stills):
        if im is None:
            continue
        t = im.resize((cw, ch), Image.LANCZOS)
        x, y = (k % 2) * cw, y0 + 28 * (k // 2) * 0 + (k // 2) * (ch + 22)
        sheet.paste(t, (x, y + 18))
        v = views[k]
        d.text((x + 6, y), f"{k + 1} {v['name']}: {v['why']}", fill=(255, 220, 120), font=f)
    sheet.paste(plan, (gridw + 4, y0))
    ty = y0 + plan.size[1] + 6
    for i, ln in enumerate(lines[2:]):
        d.text((gridw + 8, ty + i * 17), ln, fill=(220, 225, 235), font=f)
    sheet.paste(sec, (0, y0 + top_h + 6))
    out.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(out)
    return sheet.size
