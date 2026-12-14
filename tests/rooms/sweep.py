#!/usr/bin/env python3
"""Runs room_tool metrics over a seed list for foundry, viaduct and the existing holdout site (base), one JSON line each.

usage: sweep.py TOOL OUT.jsonl [--seeds 1,8,20,42,80 | --all] [--what foundry,viaduct,base] [--jobs 2]
The room variant for a seed is TERRAIN_ROOM_VARIANT(turn=(seed-1)&3, mirror_u=(seed>>2)&1, mirror_v=(seed>>3)&1, cover=seed).
"""
import argparse, json, subprocess, sys
from concurrent.futures import ThreadPoolExecutor


def variant_for(seed):
    return ((seed - 1) & 3) | (((seed >> 2) & 1) << 2) | (((seed >> 3) & 1) << 3) | (seed << 4)


def run(args):
    tool, what, seed = args
    var = variant_for(seed) if what != "base" else 0
    p = subprocess.run([tool, "metrics", what, str(seed), str(var)], capture_output=True, text=True, env={"OMP_NUM_THREADS": "1", "PATH": "/usr/bin:/bin"})
    line = p.stdout.strip().splitlines()[-1] if p.stdout.strip() else ""
    try:
        d = json.loads(line)
    except Exception:
        d = {"what": what, "seed": seed, "error": (p.stderr or p.stdout)[-300:]}
    return d


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("tool")
    ap.add_argument("out")
    ap.add_argument("--seeds", default="1,8,20,42,80")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--what", default="foundry,viaduct,base")
    ap.add_argument("--jobs", type=int, default=2)
    a = ap.parse_args()
    seeds = list(range(1, 81)) if a.all else [int(x) for x in a.seeds.split(",")]
    jobs = [(a.tool, w, s) for s in seeds for w in a.what.split(",")]
    with ThreadPoolExecutor(a.jobs) as ex, open(a.out, "w") as f:
        for d in ex.map(run, jobs):
            f.write(json.dumps(d) + "\n")
            f.flush()


if __name__ == "__main__":
    main()
