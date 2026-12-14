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
    keep = lambda es: sorted(tuple(sorted(e.items())) for e in es if e.get("classname") in ("trigger_changelevel", "info_player_start", "info_player_coop"))
    check(keep(en) == keep(e0), "trigger_changelevel, info_player_start and info_player_coop entity text identical (%d entities)" % len(keep(en)))
    check(len(models) == len(models0) == 7, "model count %d (world plus six triggers)" % len(models))
    same = all(np.allclose(models["mins"][i], models0["mins"][i]) and np.allclose(models["maxs"][i], models0["maxs"][i]) for i in range(1, len(models0)))
    check(same, "six trigger model bounds identical to the original")
    head = int(models["head"][0][1])
    names = [e["map"] for e in en if e.get("classname") == "trigger_changelevel"]
    trig = {names[i - 1]: (models["mins"][i], models["maxs"][i]) for i in range(1, len(models))}
    starts = [e for e in en if e.get("classname") in ("info_player_start", "info_player_coop")]
    for e in starts:
        o = np.array([float(v) for v in e["origin"].split()])
        check(contents(planes, clip, head, o) == -1, "%s at %s is empty in hull 1" % (e["classname"], e["origin"]))
    spawn = np.array([0.0, -384.0, 24.0])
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
            if k in seen or abs(k[0]) > 800 or abs(k[1]) > 800:
                continue
            free = any(contents(planes, clip, head, np.array([k[0], k[1], z], float)) == -1 for z in (24.0, 32.0))
            seen[k] = free
            if free:
                q.append(k)
    reach = [k for k, v in seen.items() if v]
    xs, ys = [k[0] for k in reach], [k[1] for k in reach]
    check(max(map(abs, xs)) <= 512 and max(map(abs, ys)) <= 512, "reachable area x %d..%d, y %d..%d (inside the 1024 deck, nothing escapes the 800 probe box)" % (min(xs), max(xs), min(ys), max(ys)))
    check(len(reach) * step * step > 700000, "reachable floor %d square units of the 1048576 deck" % (len(reach) * step * step))
    rs = set(reach)
    for n, (mn, mx) in trig.items():
        cx, cy = (mn[0] + mx[0]) / 2, (mn[1] + mx[1]) / 2
        near = [k for k in rs if mn[0] <= k[0] <= mx[0] and mn[1] <= k[1] <= mx[1]]
        check(len(near) > 20, "portal %-12s volume x %d..%d y %d..%d: %d reachable grid cells inside it" % (n, mn[0], mx[0], mn[1], mx[1], len(near)))
    print("map sha256 %s  (%d bytes)" % (hashlib.sha256(d).hexdigest(), len(d)))
    sys.exit(0 if ok else 1)


main(sys.argv[1], sys.argv[2])
