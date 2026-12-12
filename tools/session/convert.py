#!/usr/bin/env python3
"""Converts a playtest session folder (docs/telemetry.md) to Rerun recordings and Parquet tables.

    uv run --with mcap --with rerun-sdk --with polars --with numpy python tools/session/convert.py SESSION_DIR [-o OUT]
        [--no-rrd] [--no-parquet] [--every N]

For every server-<map>-<seed>.mcap: OUT/<stem>.rrd, one Rerun recording of that map: the level mesh
(the cave or the hub's BSP faces) as a Mesh3D, players and monsters as Points3D over the timelines "game"
(server seconds) and "wall" (clock time), player view directions as arrows, deaths and bookmarks as
points, events as a TextLog, and health, armour, ammo, frame times, director pressure and client perf as
Scalars. The clients' files are merged into each map's recording by wall clock. Open it with
`uv run --with rerun-sdk rerun OUT/<stem>.rrd`.

For every MCAP file: OUT/parquet/<stem>/<topic>.parquet (players and monsters in long form: one row per
player or monster per tick; monsters only on the ticks they changed plus once a second, see "full").

OUT defaults to SESSION_DIR/out.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sessionlib  # noqa: E402

PLAYER_COLORS = [(80, 200, 255), (255, 170, 60), (140, 255, 120), (255, 110, 200), (200, 200, 255), (255, 255, 120), (120, 255, 230), (255, 140, 140)]
CLASS_COLORS = {
    "dog": (200, 150, 90),
    "knight": (170, 170, 190),
    "fiend": (230, 70, 50),
    "hellknight": (200, 60, 120),
    "saucer": (120, 220, 255),
    "robot0": (160, 255, 160),
    "robot1": (100, 220, 100),
    "robot2": (60, 190, 60),
    "yeti": (240, 240, 255),
}


def class_color(name: str, director: bool):
    if name in CLASS_COLORS:
        return CLASS_COLORS[name]
    h = abs(hash(name)) % 360
    import colorsys

    r, g, b = colorsys.hsv_to_rgb(h / 360.0, 0.55 if director else 0.35, 0.95 if director else 0.75)
    return int(r * 255), int(g * 255), int(b * 255)


def stem_of(path: Path) -> str:
    return path.name[: -len(".mcap")]


# ------------------------------------------------------------------------------------------------
# Parquet
# ------------------------------------------------------------------------------------------------


def flat(d: dict, prefix="") -> dict:
    out = {}
    for k, v in d.items():
        key = f"{prefix}{k}"
        if isinstance(v, dict):
            out.update(flat(v, key + "."))
        elif isinstance(v, list):
            if len(v) == 3 and all(isinstance(x, (int, float)) for x in v):
                out[key + ".x"], out[key + ".y"], out[key + ".z"] = (float(x) for x in v)
            else:
                out[key] = json.dumps(v)
        else:
            out[key] = v
    return out


def rows_for(topic: str, msgs):
    rows = []
    for log_time, p in msgs:
        base = {"log_time_ns": log_time, "t": p.get("t")}
        if topic == "/server/players":
            for pl in p.get("p", []):
                r = dict(base)
                r.update(flat(pl))
                if "am" in pl:
                    r.pop("am", None)
                    for name, v in zip(("shells", "nails", "rockets", "cells"), pl["am"]):
                        r[name] = v
                rows.append(r)
        elif topic == "/server/monsters":
            for m in p.get("m", []):
                r = dict(base)
                r["full"] = bool(p.get("full"))
                r.update(flat(m))
                rows.append(r)
        else:
            r = dict(base)
            r.update(flat({k: v for k, v in p.items() if k != "t"}))
            rows.append(r)
    return rows


def write_parquet(mf: sessionlib.McapFile, out: Path):
    import polars as pl

    folder = out / "parquet" / stem_of(mf.path)
    folder.mkdir(parents=True, exist_ok=True)
    written = []
    for topic, msgs in mf.topics.items():
        rows = rows_for(topic, msgs)
        if not rows:
            continue
        keys = []
        for r in rows:
            for k in r:
                if k not in keys:
                    keys.append(k)
        cols = {}
        for k in keys:
            vals = [r.get(k) for r in rows]
            kinds = {type(v) for v in vals if v is not None}
            if kinds <= {int, float, bool} and kinds - {bool}:
                vals = [None if v is None else float(v) for v in vals] if float in kinds or bool in kinds else vals
            elif kinds - {int, float, bool}:
                vals = [None if v is None else (v if isinstance(v, str) else json.dumps(v)) for v in vals]
            cols[k] = vals
        df = pl.DataFrame(cols, strict=False)
        path = folder / (topic.strip("/").replace("/", "_") + ".parquet")
        df.write_parquet(path, compression="zstd")
        written.append((path, df.height))
    return written


# ------------------------------------------------------------------------------------------------
# Rerun
# ------------------------------------------------------------------------------------------------


def set_times(rr, t, log_time):
    rr.set_time("game", duration=float(t or 0.0))
    rr.set_time("wall", timestamp=log_time * 1e-9)


def event_text(p: dict) -> tuple[str, str]:
    typ = p.get("type", "?")
    level = "INFO"
    if typ in ("player_death", "queue_overflow"):
        level = "WARN"
    if typ in ("stuck_visible", "slow_frame", "hitch"):
        level = "DEBUG" if typ == "slow_frame" else "WARN"
    if typ == "bookmark":
        level = "CRITICAL"
    if typ == "director":
        rec = p.get("rec", {})
        sub = rec.get("type", "?")
        rest = {k: v for k, v in rec.items() if k not in ("type", "t", "types", "cvars")}
        return f"director {sub} {json.dumps(rest, separators=(',', ':'))[:300]}", "TRACE" if sub in ("dmg", "trace") else "INFO"
    rest = {k: v for k, v in p.items() if k not in ("type", "t")}
    return f"{typ} {json.dumps(rest, separators=(',', ':'))[:300]}", level


def log_scalar(rr, path, value):
    if value is None:
        return
    try:
        rr.log(path, rr.Scalars(float(value)))
    except (TypeError, ValueError):
        pass


def write_rrd(server: sessionlib.McapFile, clients: list[sessionlib.McapFile], out: Path, every: int = 1):
    import numpy as np
    import rerun as rr

    path = out / f"{stem_of(server.path)}.rrd"
    rr.init(f"utw-{stem_of(server.path)}", spawn=False)
    rr.save(str(path))
    rr.log("world", rr.ViewCoordinates.RIGHT_HAND_Z_UP, static=True)
    mesh = sessionlib.mesh_for(server)
    if mesh:
        pos, nrm, col, tri = sessionlib.read_glb(mesh)
        rr.log("world/level", rr.Mesh3D(vertex_positions=pos, vertex_normals=nrm, vertex_colors=col, triangle_indices=tri), static=True)
    span = server.wall_span()

    # players
    names: dict[int, str] = {}
    for i, (log_time, p) in enumerate(server.messages("/server/players")):
        if every > 1 and i % every:
            continue
        set_times(rr, p.get("t"), log_time)
        pts, cols, labels, origins, dirs = [], [], [], [], []
        for pl in p.get("p", []):
            s = pl["s"]
            names[s] = pl.get("n", f"slot{s}")
            o = pl["o"]
            alive = pl.get("alive", 1)
            c = PLAYER_COLORS[s % len(PLAYER_COLORS)] if alive else (90, 90, 90)
            pts.append(o)
            cols.append(c)
            labels.append(f"{names[s]} {pl.get('h', 0):.0f}hp {pl.get('w', '')}" + (f" [{pl['tool']}]" if pl.get("tool") else ""))
            pitch, yaw = np.radians(pl["a"][0]), np.radians(pl["a"][1])
            origins.append([o[0], o[1], o[2] + 22])
            dirs.append([64 * np.cos(pitch) * np.cos(yaw), 64 * np.cos(pitch) * np.sin(yaw), -64 * np.sin(pitch)])
            key = f"players/{names[s]}"
            log_scalar(rr, f"{key}/health", pl.get("h"))
            log_scalar(rr, f"{key}/armor", pl.get("ar"))
            for name, v in zip(("shells", "nails", "rockets", "cells"), pl.get("am", [])):
                log_scalar(rr, f"{key}/ammo/{name}", v)
            log_scalar(rr, f"{key}/ping", pl.get("ping"))
            log_scalar(rr, f"{key}/queue", pl.get("q"))
            if pl.get("hook"):
                rr.log(f"world/players/{names[s]}/hook", rr.LineStrips3D([[o, pl.get("hk", o)]], colors=[c]))
            else:
                rr.log(f"world/players/{names[s]}/hook", rr.Clear(recursive=False))
        rr.log("world/players", rr.Points3D(pts, colors=cols, radii=16.0, labels=labels, show_labels=True))
        rr.log("world/players/view", rr.Arrows3D(origins=origins, vectors=dirs, colors=cols))

    # monsters (forward-filled from the per-tick changes)
    for i, (log_time, t, state) in enumerate(sessionlib.expand_monsters(server.messages("/server/monsters"))):
        if every > 1 and i % every:
            continue
        set_times(rr, t, log_time)
        pts, cols, labels, radii = [], [], [], []
        for e, m in state.items():
            pts.append(m["o"])
            dead = m.get("h", 1) <= 0
            c = class_color(m.get("c", ""), bool(m.get("dir")))
            if dead:
                c = (60, 60, 60)
            elif m.get("np", 0) >= 6 and m.get("vis"):
                c = (255, 0, 255)  # stuck in sight
            cols.append(c)
            radii.append(12.0 if m.get("en") else 8.0)
            labels.append(f"{m.get('c', '')}#{e} {m.get('h', 0):.0f}" + (" STUCK" if m.get("np", 0) >= 6 else ""))
        rr.log("world/monsters", rr.Points3D(pts if pts else np.zeros((0, 3)), colors=cols or None, radii=radii or None, labels=labels or None))

    # events
    deaths, death_labels, marks, mark_labels = [], [], [], []
    for log_time, p in server.messages("/server/events"):
        set_times(rr, p.get("t"), log_time)
        text, level = event_text(p)
        rr.log("events/server", rr.TextLog(text, level=level))
        typ = p.get("type")
        if typ == "player_death" and "o" in p:
            deaths.append(p["o"])
            death_labels.append(f"{p.get('name', '')} by {p.get('killer', '?')}")
            rr.log("world/deaths", rr.Points3D(deaths, colors=[(255, 40, 40)] * len(deaths), radii=20.0, labels=death_labels))
        if typ == "bookmark" and "o" in p:
            marks.append(p["o"])
            mark_labels.append(f"#{p.get('id')} {p.get('note', '')}")
            rr.log("world/bookmarks", rr.Points3D(marks, colors=[(255, 255, 0)] * len(marks), radii=24.0, labels=mark_labels))
        if typ == "stuck_visible" and "o" in p:
            rr.log("world/stuck", rr.Points3D([p["o"]], colors=[(255, 0, 255)], radii=18.0, labels=[f"{p.get('class')} stuck {p.get('stuck')}s"]))
        if typ == "director" and p.get("rec", {}).get("type") == "phase":
            rr.log("director/phase", rr.TextLog(p["rec"].get("to", ""), level="INFO"))

    # server perf
    for log_time, p in server.messages("/server/perf"):
        set_times(rr, p.get("t"), log_time)
        log_scalar(rr, "perf/server/frame_mean_ms", p.get("mean"))
        log_scalar(rr, "perf/server/frame_max_ms", p.get("max"))
        log_scalar(rr, "perf/server/telemetry_ms", p.get("tel_ms"))
        log_scalar(rr, "perf/server/monsters", p.get("monsters"))
        d = p.get("dir")
        if d:
            log_scalar(rr, "director/pressure", d.get("pressure"))
            log_scalar(rr, "director/target", d.get("target"))
            log_scalar(rr, "director/live", d.get("live"))
        for c in p.get("cl", []):
            name = names.get(c["s"], f"slot{c['s']}")
            log_scalar(rr, f"perf/queue/{name}/max", c.get("q_max"))
            log_scalar(rr, f"perf/queue/{name}/overflows", c.get("ovf"))

    # the clients, over the same wall clock (no game time of their own on this map)
    lo, hi = span
    for cf in clients:
        cname = stem_of(cf.path).replace("client-", "")
        for topic in ("/client/perf", "/client/audio", "/client/events"):
            for log_time, p in cf.messages(topic):
                if not (lo - 5e9 <= log_time <= hi + 5e9):
                    continue
                rr.reset_time()
                rr.set_time("wall", timestamp=log_time * 1e-9)
                if topic == "/client/events":
                    text, level = event_text(p)
                    rr.log(f"events/client/{cname}", rr.TextLog(text, level=level))
                elif topic == "/client/perf":
                    for k in ("mean", "max", "fps", "ping", "msg_gap_max", "dropped", "resent"):
                        log_scalar(rr, f"perf/client/{cname}/{k}", p.get(k))
                else:
                    for k in ("active", "dropped_frames", "self_dropped", "underrun_frames", "mixer_channels"):
                        log_scalar(rr, f"audio/{cname}/{k}", p.get(k))
    rr.disconnect()
    return path


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("session", type=Path)
    ap.add_argument("-o", "--out", type=Path)
    ap.add_argument("--no-rrd", action="store_true")
    ap.add_argument("--no-parquet", action="store_true")
    ap.add_argument("--every", type=int, default=1, help="log every Nth tick to the .rrd (smaller files)")
    args = ap.parse_args(argv)
    out = args.out or (args.session / "out")
    out.mkdir(parents=True, exist_ok=True)
    servers, clients = sessionlib.session_files(args.session)
    if not servers and not clients:
        print(f"convert: no MCAP files in {args.session}", file=sys.stderr)
        return 1
    server_files = [sessionlib.read_mcap(p) for p in servers]
    client_files = [sessionlib.read_mcap(p) for p in clients]
    for mf in server_files + client_files:
        counts = ", ".join(f"{t} {len(m)}" for t, m in mf.topics.items())
        state = "closed" if mf.complete else f"not closed ({mf.error or 'no footer'}), read {mf.bytes_read} of {mf.size} bytes"
        print(f"{mf.path.name}: {mf.size} bytes, {state}; {counts}")
        if not args.no_parquet:
            for path, n in write_parquet(mf, out):
                print(f"  {path.relative_to(out)}: {n} rows")
    if not args.no_rrd:
        for sf in server_files:
            path = write_rrd(sf, client_files, out, every=max(1, args.every))
            print(f"{path}: {path.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
