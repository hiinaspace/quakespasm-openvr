#!/usr/bin/env python3
"""Match a client demo to the server's map and time (docs/telemetry.md), for sessions whose server and client
wrote separate folders.

    uv run --with mcap python tools/session/pair.py ROOT --stamp STAMP [query] [--merge]
    uv run --with mcap python tools/session/pair.py SERVER_DIR CLIENT_DIR [query] [--merge OUT]

`tests/utw-try.sh` gives both folders one stamp: ROOT/STAMP-server and ROOT/STAMP-client (a friend's client folder,
from another machine, can be copied beside them under any name: give it as CLIENT_DIR, or pass --client-dir).
Without a query this lists every server map with the client demos that were open on it and the clock skew between
the two sides. Queries (several allowed; each prints the demo to replay and the time in it):

    --bookmarks              every F7 bookmark on the server and the demo and time it falls in
    --event TYPE[:PHASE]     the first server event of that type (and mission phase), e.g. --event mission:hold_started
    --t SECONDS              a server time (in the map chosen by --map [--seed])
    --map NAME [--seed N]    which server map a query is about (default: the first one)

How it matches. A demo's clock is the server's clock (svc_time), so a server time t is demo time t. The map's
demo is the client's map_load of the same map that was open when the server started that map (or joined later),
checked by wall clock: both files log wall-clock nanoseconds. The reported `skew` is informational: how far the
client's own `cl.time` (its map_load time plus wall time since) is from the server's time at that moment. It is
about 0.02 s for a client that joined as the map started and 0.5 s for one that joined later; it is not an error
in the demo time, which is the server's own. `stills.py replay` checks the mapping against the server's player
positions.

--merge makes OUT (default ROOT/STAMP-paired) holding links to both folders' files, so `report.py` and `stills.py`
see server and client files in one folder (demo paths in the client's events still resolve through ROOT).
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sessionlib  # noqa: E402


def server_maps(server_dir: Path):
    """[{map, seed, file, start_wall, end_wall, t_start, events}] in start order."""
    out = []
    for f in sorted(server_dir.glob("server-*.mcap")):
        m = sessionlib.read_mcap(f)
        ev = m.messages("/server/events")
        start = next(((w, p) for w, p in ev if p.get("type") == "map_start"), None)
        meta = m.metadata.get("session", {})
        if start is None:
            continue
        end = next(((w, p) for w, p in reversed(ev) if p.get("type") == "map_end"), None)
        last = m.wall_span()[1]
        out.append(
            {
                "map": start[1].get("map", meta.get("map")),
                "seed": start[1].get("seed", int(meta.get("seed", 0) or 0)),
                "mission": start[1].get("mission"),
                "file": f,
                "start_wall": start[0],
                "end_wall": end[0] if end else last,
                "t_start": float(start[1].get("t", 0.0)),
                "events": ev,
                "players": m.messages("/server/players"),
            }
        )
    out.sort(key=lambda s: s["start_wall"])
    return out


def client_loads(client_dir: Path):
    """[{client, map, demo, wall, t, until}] for every map_load of every client file; `until` is the wall time the
    client left that map (level_change or disconnect), or None."""
    out = []
    for f in sorted(client_dir.glob("client-*.mcap")):
        m = sessionlib.read_mcap(f)
        ev = m.messages("/client/events")
        loads = [(w, p) for w, p in ev if p.get("type") == "map_load"]
        ends = [w for w, p in ev if p.get("type") in ("level_change", "disconnect")]
        for i, (w, p) in enumerate(loads):
            until = next((e for e in ends if e > w), None)
            out.append(
                {
                    "client": f.stem.replace("client-", ""),
                    "file": f,
                    "map": p.get("map"),
                    "demo": p.get("demo"),
                    "wall": w,
                    "t": float(p.get("t", 0.0)),
                    "until": until,
                    "events": ev,
                }
            )
    out.sort(key=lambda c: c["wall"])
    return out


def demos_for(server, loads):
    """Client demos that were open on this server map."""
    res = []
    for c in loads:
        if c["map"] != server["map"] or not c["demo"]:
            continue
        # joined after the server map started (up to 2 s of slack for a clock step) and before it ended
        if c["wall"] >= server["start_wall"] - 2e9 and c["wall"] <= server["end_wall"] + 2e9:
            res.append(c)
    return res


def server_t_to_wall(server, t):
    return server["start_wall"] + int((t - server["t_start"]) * 1e9)


def locate(server, loads, t, client=None):
    """The demo and time for server time t on this server map: (load, demo_time, skew_s) or None."""
    wall = server_t_to_wall(server, t)
    cands = [c for c in demos_for(server, loads) if (client is None or c["client"] == client) and c["wall"] <= wall + 2e9 and (c["until"] is None or c["until"] >= wall - 2e9)]
    if not cands:
        return None
    c = max(cands, key=lambda c: c["wall"])
    client_clock = c["t"] + (wall - c["wall"]) / 1e9
    return c, t, client_clock - t


def find_dirs(args):
    if args.client_dir:
        return Path(args.paths[0]), Path(args.client_dir)
    if len(args.paths) == 2:
        return Path(args.paths[0]), Path(args.paths[1])
    root = Path(args.paths[0])
    if args.stamp:
        s, c = root / f"{args.stamp}-server", root / f"{args.stamp}-client"
        if s.is_dir() and c.is_dir():
            return s, c
        raise SystemExit(f"pair: need {s} and {c}")
    raise SystemExit("pair: give ROOT --stamp STAMP, or SERVER_DIR CLIENT_DIR")


def fmt(t):
    return f"{int(t // 60)}:{t % 60:04.1f}"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("paths", nargs="+")
    ap.add_argument("--stamp")
    ap.add_argument("--client-dir")
    ap.add_argument("--map")
    ap.add_argument("--seed", type=int)
    ap.add_argument("--bookmarks", action="store_true")
    ap.add_argument("--event", action="append", default=[])
    ap.add_argument("--t", type=float, action="append", default=[])
    ap.add_argument("--merge", nargs="?", const="", default=None)
    ap.add_argument("--json", action="store_true", help="machine-readable result")
    args = ap.parse_args(argv)
    sdir, cdir = find_dirs(args)
    servers, loads = server_maps(sdir), client_loads(cdir)
    result = {"server_dir": str(sdir), "client_dir": str(cdir), "maps": [], "queries": []}
    for s in servers:
        entry = {"map": s["map"], "seed": s["seed"], "mission": s["mission"], "server_file": s["file"].name, "demos": []}
        for c in demos_for(s, loads):
            lo = locate(s, loads, s["t_start"] + 1.0, c["client"])
            entry["demos"].append({"client": c["client"], "demo": c["demo"], "skew_s": None if lo is None else round(lo[2], 3)})
        result["maps"].append(entry)

    def pick():
        for s in servers:
            if (args.map is None or s["map"] == args.map) and (args.seed is None or s["seed"] == args.seed):
                return s
        raise SystemExit(f"pair: no server map matches --map {args.map} --seed {args.seed}")

    def answer(label, s, t):
        hit = locate(s, loads, t)
        q = {"query": label, "map": s["map"], "seed": s["seed"], "server_t": round(t, 3)}
        if hit:
            c, dt, skew = hit
            q.update(client=c["client"], demo=c["demo"], demo_t=round(dt, 3), skew_s=round(skew, 3))
        else:
            q["demo"] = None
        result["queries"].append(q)

    if args.bookmarks:
        for s in servers:
            for _, p in s["events"]:
                if p.get("type") == "bookmark":
                    answer(f"bookmark {p.get('id')} {p.get('name', '')} {p.get('note', '')}".strip(), s, float(p["t"]))
    for q in args.event:
        typ, _, phase = q.partition(":")
        s = pick()
        ev = next((p for _, p in s["events"] if p.get("type") == typ and (not phase or p.get("phase") == phase)), None)
        if ev is None:
            result["queries"].append({"query": q, "demo": None, "error": f"no {q} event on {s['map']} {s['seed']}"})
        else:
            answer(f"event {q}", s, float(ev["t"]))
    for t in args.t:
        answer(f"t {t}", pick(), t)

    if args.merge is not None:
        out = Path(args.merge) if args.merge else sdir.parent / (sdir.name.removesuffix("-server") + "-paired")
        out.mkdir(parents=True, exist_ok=True)
        for src in list(sdir.iterdir()) + list(cdir.iterdir()):
            dst = out / src.name
            if src.is_file() and not dst.exists():
                dst.symlink_to(src.resolve())
        result["merged"] = str(out)

    if args.json:
        print(json.dumps(result, indent=1))
        return 0
    print(f"server {sdir}\nclient {cdir}")
    for e in result["maps"]:
        d = ", ".join(f"{x['client']}:{x['demo'].split('/')[-1] if x['demo'] else '-'} skew {'-' if x['skew_s'] is None else x['skew_s']}s" for x in e["demos"]) or "no client demo"
        print(f"  {e['map']:9} seed {e['seed']:<3} {e['mission'] or '':8} {e['server_file']:28} {d}")
    for q in result["queries"]:
        if q.get("demo"):
            print(f"{q['query']}: {q['map']} seed {q['seed']} server {fmt(q['server_t'])} -> {q['client']} {q['demo']} at {fmt(q['demo_t'])}  (skew {q['skew_s']}s)")
        else:
            print(f"{q['query']}: no client demo ({q.get('error', 'none open then')})")
    if "merged" in result:
        print(f"merged: {result['merged']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
