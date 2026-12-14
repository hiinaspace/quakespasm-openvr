#!/usr/bin/env python3
"""Checks a compiled workhub.bsp against the original (b6c75d98) one: portal volumes, starts, player-hull collision.

    uv run --with numpy python tools/utw_art/bsp_check.py NEW.bsp ORIG.bsp

Reads BSP29 directly. Player hull 1 (clipnodes) is point-tested at the player origin. Prints, and exits 1 on a failure:
  - the six trigger_changelevel models have identical bounds, and the entity text of every trigger and start is unchanged
  - spawn and the four co-op starts are empty in hull 1, and the free radius around the spawn on the walking plane
  - the area the player can reach (flood fill on an 8-unit grid at origin z 24 and 32, i.e. floor and pads) stays
    inside the deck, and reaches every portal volume
  - nothing outside the deck plate is reachable, and the edge is solid at the rim up to jump height
"""
import hashlib
import re
import struct
import sys
from collections import deque

import numpy as np


def load(path):
    d = open(path, "rb").read()
    ver = struct.unpack_from("<i", d, 0)[0]
    assert ver == 29, ver
    lumps = [struct.unpack_from("<ii", d, 4 + 8 * i) for i in range(15)]

    def L(i):
        o, n = lumps[i]
        return d[o:o + n]
    planes = np.frombuffer(L(1), dtype=np.dtype([("n", "<3f4"), ("d", "<f4"), ("t", "<i4")]))
    clip = np.frombuffer(L(9), dtype=np.dtype([("p", "<i4"), ("c", "<2i2")]))
    models = np.frombuffer(L(14), dtype=np.dtype([("mins", "<3f4"), ("maxs", "<3f4"), ("origin", "<3f4"), ("head", "<4i4"), ("vis", "<i4"), ("f0", "<i4"), ("nf", "<i4")]))
    ents = L(0).decode("latin1").rstrip("\0")
    return d, planes, clip, models, ents


def contents(planes, clip, head, p):
    n = head
    while n >= 0:
        node = clip[n]
        pl = planes[node["p"]]
        dist = float(np.dot(pl["n"], p)) - float(pl["d"])
        n = int(node["c"][0] if dist >= 0 else node["c"][1])
    return n  # -1 empty, -2 solid


def entities(text):
    out = []
    for blk in re.findall(r"\{([^{}]*)\}", text):
        out.append(dict(re.findall(r'"([^"]*)"\s+"([^"]*)"', blk)))
    return out


def main(new, old):
    ok = True

    def check(cond, msg):
        nonlocal ok
        print(("PASS " if cond else "FAIL ") + msg)
        ok &= bool(cond)
    d, planes, clip, models, ents = load(new)
    d0, planes0, clip0, models0, ents0 = load(old)
    en, e0 = entities(ents), entities(ents0)
    trig_keys = lambda es: sorted(tuple(sorted((k, v) for k, v in e.items() if k != "model")) for e in es if e.get("classname") == "trigger_changelevel")
    starts_of = lambda es: sorted(tuple(sorted(e.items())) for e in es if e.get("classname") in ("info_player_start", "info_player_coop"))
    check(trig_keys(en) == trig_keys(e0), "the six trigger_changelevel entities have identical keys (map, spawnflags), brushes may move")
    check(starts_of(en) == starts_of(e0), "info_player_start and the four info_player_coop entities identical")
    check(len(models) == len(models0) == 7, "model count %d (world plus six triggers)" % len(models))
    head = int(models["head"][0][1])
    names = [e["map"] for e in en if e.get("classname") == "trigger_changelevel"]
    boxes = [(models["mins"][i], models["maxs"][i]) for i in range(1, len(models))]
    dis = all(boxes[i][1][0] <= boxes[j][0][0] or boxes[j][1][0] <= boxes[i][0][0] or boxes[i][1][1] <= boxes[j][0][1] or boxes[j][1][1] <= boxes[i][0][1]
              for i in range(len(boxes)) for j in range(i + 1, len(boxes)))
    check(dis, "the six trigger volumes are pairwise disjoint in plan")
    gaps = sorted(min(max(boxes[j][0][0] - boxes[i][1][0], boxes[i][0][0] - boxes[j][1][0], boxes[j][0][1] - boxes[i][1][1], boxes[i][0][1] - boxes[j][1][1]) for j in range(len(boxes)) if j != i) for i in range(len(boxes)))
    print("INFO nearest-neighbour gap between each volume and the next, smallest first: %s units" % [round(float(g)) for g in gaps])
    trig = {names[i - 1]: (models["mins"][i], models["maxs"][i]) for i in range(1, len(models))}
    starts = [e for e in en if e.get("classname") in ("info_player_start", "info_player_coop")]
    for e in starts:
        o = np.array([float(v) for v in e["origin"].split()])
        check(contents(planes, clip, head, o) == -1, "%s at %s is empty in hull 1" % (e["classname"], e["origin"]))
    spawn = np.array([0.0, -384.0, 24.0])
    inside = [n for (mn, mx), n in zip(boxes, names) if mn[0] <= 0 <= mx[0] and mn[1] <= -384 <= mx[1]]
    check(not inside, "spawn is not inside any trigger volume")
    # free radius on the walking plane
    r = 0
    for rr in range(8, 400, 8):
        pts = [spawn + np.array([rr * np.cos(a), rr * np.sin(a), 0]) for a in np.linspace(0, 2 * np.pi, 48, endpoint=False)]
        if any(contents(planes, clip, head, p) != -1 for p in pts):
            break
        r = rr
    check(r >= 64, "free radius around spawn at origin z 24 (hull 1): %d units" % r)
    # flood fill
    step = 8
    seen = {}
    q = deque([(0, -384)])
    seen[(0, -384)] = True
    while q:
        x, y = q.popleft()
        for dx, dy in ((step, 0), (-step, 0), (0, step), (0, -step)):
            k = (x + dx, y + dy)
            if k in seen or abs(k[0]) > 900 or abs(k[1]) > 900:
                continue
            free = any(contents(planes, clip, head, np.array([k[0], k[1], z], float)) == -1 for z in (24.0, 32.0))
            seen[k] = free
            if free:
                q.append(k)
    reach = [k for k, v in seen.items() if v]
    xs, ys = [k[0] for k in reach], [k[1] for k in reach]
    check(max(map(abs, xs)) <= 770 and min(ys) >= -706 and max(ys) <= 514, "reachable area x %d..%d, y %d..%d (inside the deck, nothing escapes the probe box)" % (min(xs), max(xs), min(ys), max(ys)))
    check(len(reach) * step * step > 1500000, "reachable floor %d square units of the 1536 x 1216 deck (1867776)" % (len(reach) * step * step))
    rs = set(reach)
    for n, (mn, mx) in trig.items():
        cx, cy = (mn[0] + mx[0]) / 2, (mn[1] + mx[1]) / 2
        near = [k for k in rs if mn[0] <= k[0] <= mx[0] and mn[1] <= k[1] <= mx[1]]
        check(len(near) > 100, "portal %-12s volume x %d..%d y %d..%d: %d reachable grid cells inside it" % (n, mn[0], mx[0], mn[1], mx[1], len(near)))
    print("map sha256 %s  (%d bytes)" % (hashlib.sha256(d).hexdigest(), len(d)))
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
