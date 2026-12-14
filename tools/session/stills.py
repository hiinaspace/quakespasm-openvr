#!/usr/bin/env python3
"""Stills at a session's bookmarks, from the client demos (tel_demo 1), for report.py --stills.

For each server bookmark made by a player, the demo is the one that player's client was recording on
that map (the client file's map_load event names it). A demo's clock is the server's clock (svc_time), so
the frame is the demo at the bookmark's own "t"; no position matching is needed (unlike the flights'
clips.py, whose engine script and headless runner this reuses). Needs the engine in build-drg and the GPU
(tests/run-headless.sh); run it through local-job. Results: OUT/stills/<server stem>-<id>.png and
OUT/stills/index.json.
"""
from __future__ import annotations

import json
import shutil
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "flight"))
import clips  # noqa: E402  (tools/flight/clips.py)


def plan(session: Path, servers, clients):
    """[(server stem, bookmark id, demo path relative to the gamedir, t)]"""
    out = []
    for sf in servers:
        for log_time, p in sf.messages("/server/events"):
            if p.get("type") != "bookmark" or p.get("slot", -1) < 0:
                continue
            name = p.get("name", "")
            for cf in clients:
                if cf.path.stem.replace("client-", "") != "".join(c if c.isalnum() or c in "-_." else "_" for c in name):
                    continue
                loads = [(t, e) for t, e in cf.messages("/client/events") if e.get("type") == "map_load" and e.get("demo") and t <= log_time + 2e9]
                if loads:
                    out.append((sf.path.stem, p["id"], loads[-1][1]["demo"], float(p["t"])))
                break
    return out


def capture(session: Path, servers, clients, out: Path):
    session = Path(session).resolve()
    gamedir_path = session.parent.parent  # <basedir>/<gamedir>/sessions/<stamp>
    basedir, gamedir = gamedir_path.parent, gamedir_path.name
    dest = out / "stills"
    dest.mkdir(parents=True, exist_ok=True)
    index_path = dest / "index.json"
    index = json.loads(index_path.read_text()) if index_path.exists() else {}
    todo = [x for x in plan(session, servers, clients) if f"{x[0]}#{x[1]}" not in index]
    by_demo: dict[str, list] = {}
    for stem, mid, demo, t in todo:
        if (gamedir_path / f"{demo}.dem").exists():
            by_demo.setdefault(demo, []).append((t, stem, mid))
    if not by_demo:
        return {(k.split("#")[0], int(k.split("#")[1])): v for k, v in index.items()}
    plans, ids = [], {}
    for idx, (demo, marks) in enumerate(sorted(by_demo.items())):
        samples = []
        for t, stem, mid in sorted(marks):
            sid = len(ids)
            ids[sid] = (stem, mid)
            samples.append((t, sid))
        plans.append((idx, demo, samples))
    script = clips.capture_script(plans).replace("playdemo flight/", "playdemo ")
    before = set(p.name for p in gamedir_path.glob("vkQuake-*.png"))
    with tempfile.TemporaryDirectory() as work:
        log = clips.run_engine(script, basedir, gamedir, work, "stills")
    shots = clips.parse_shots(log)
    after = sorted((p for p in gamedir_path.glob("vkQuake-*.png") if p.name not in before), key=lambda p: p.name)
    for shot, png in zip(shots, after):
        stem, mid = ids[shot["sample"]]
        target = dest / f"{stem}-{mid}.png"
        shutil.move(str(png), target)
        index[f"{stem}#{mid}"] = f"stills/{target.name}"
    for png in after[len(shots) :]:
        png.unlink(missing_ok=True)
    index_path.write_text(json.dumps(index, indent=1))
    return {(k.split("#")[0], int(k.split("#")[1])): v for k, v in index.items()}


# ----------------------------------------------------------------------------------------------------------------
# The inspection loop (docs/utw-try.md): a stills sheet for a mission and seed, and a replay check.
#
#   sayu-run --small -- uv run --with mcap --with numpy --with pillow python tools/session/stills.py sheet holdout 80
#   sayu-run --small -- uv run --with mcap --with numpy --with pillow python tools/session/stills.py replay SERVER_DIR CLIENT_DIR --event mission:hold_started
# ----------------------------------------------------------------------------------------------------------------
import argparse  # noqa: E402
import math  # noqa: E402
import os  # noqa: E402
import re  # noqa: E402
import subprocess  # noqa: E402
import time  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
RECIPES = {"survey": (7, "drgbox"), "vault": (6, "drgbox"), "holdout": (7, "drgbig"), "worm": (0, "drgbig")}
MISSION_NEXT = {"survey": "survey", "vault": "vaults", "holdout": "holdout", "worm": "worm"}


def scratch_base(home: Path, name: str, data: Path, sessions: Path | None = None) -> Path:
    base = home / name
    gd = base / "id1"
    (gd / "maps").mkdir(parents=True, exist_ok=True)
    for f in ("pak0.pak", "progs"):
        link = gd / f
        if link.is_symlink() or link.exists():
            link.unlink()
        link.symlink_to((data / f).resolve())
    for m in (data / "maps").glob("*.bsp"):
        link = gd / "maps" / m.name
        if link.is_symlink():
            link.unlink()
        link.symlink_to(m.resolve())
    if sessions is not None:
        link = gd / "sessions"
        if link.is_symlink():
            link.unlink()
        link.symlink_to(sessions.resolve())
    return base


def default_data() -> Path:
    for c in (REPO / "run" / "id1", Path("/home/s/code/Quakespasm-VR-weekend/run/id1")):
        if (c / "pak0.pak").exists():
            return c
    raise SystemExit("stills: no game data (set UTW_DATA)")


def sheet_marks_pass(mission, seed, home, port):
    """Starts the launcher with a headless client, reads the marks line, the cave hash and the mesh, stops it."""
    cmd = [str(REPO / "tests" / "utw-try.sh"), mission, str(seed), "--client", "headless", "--at", "start", "--calm", "--quiet-client", "--seconds", "3", "--home", str(home), "--port", str(port)]
    r = subprocess.run(cmd, cwd=REPO, capture_output=True, text=True, timeout=240)
    out = r.stdout
    marks_line = next((l for l in out.splitlines() if "mission: marks" in l), None)
    if not marks_line:
        raise SystemExit("stills: the launcher printed no marks line:\n" + out[-1500:] + r.stderr[-500:])
    marks = {name: [float(a), float(b), float(c)] for name, a, b, c in re.findall(r"(\w+):(-?\d+),(-?\d+),(-?\d+)", marks_line.split("marks", 1)[1])}
    hashm = re.search(r"terrain: seed \d+, .*hash (\w+)", out)
    revm = re.search(r"revision (\S+)", out)
    stamp = re.search(r"stamp (\S+)", out).group(1)
    glb = next((home / "sessions" / f"{stamp}-server").glob("*-cave.glb"))
    return marks, (hashm.group(1) if hashm else "?"), (revm.group(1) if revm else "?"), glb, out


def shot_script(views, extra_wait=45):
    s = """set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
condition 1 cls.signon == 4 && cl.worldmodel != 0
continue
condition 1
ignore 1 90
continue
call (void)Cbuf_AddText("god; notarget; viewsize 120; r_drawviewmodel 0; crosshair 0; scr_showfps 0; con_notifytime 0; scr_centertime 0; terrain_clearmonsters all\\n")
ignore 1 40
continue
"""
    for v in views:
        o = v["origin"]
        s += f"""call (void)Cbuf_AddText("setpos {o[0]:.1f} {o[1]:.1f} {o[2]:.1f} {v['pitch']:.1f} {v['yaw']:.1f} 0\\n")
ignore 1 {extra_wait}
continue
call (void)Cbuf_AddText("screenshot png\\n")
ignore 1 8
continue
"""
    s += 'call (void)Cbuf_AddText("echo SHEET DONE; condump; quit\\n")\nignore 1 20\ncontinue\n'
    return s


def sheet_main(args):
    from PIL import Image  # noqa: E402

    import sheet as sh  # noqa: E402

    mission = args.mission
    if mission not in RECIPES:
        raise SystemExit(f"stills sheet: mission one of {', '.join(RECIPES)}")
    recipe, shell = RECIPES[mission]
    home = Path(args.home)
    t0 = time.time()
    marks, hash_, rev, glb, launcher_out = sheet_marks_pass(mission, args.seed, home, args.port)
    t1 = time.time()
    cave = sh.Cave(glb)
    views, info = sh.plan_views(cave, marks, mission)
    data = default_data()
    base = scratch_base(home, "shots", data)
    for old in (base / "id1").glob("vkQuake-*.png"):
        old.unlink()
    script = shot_script(views)
    work = Path(home) / "work"
    work.mkdir(parents=True, exist_ok=True)
    gdb = work / "sheet.gdb"
    gdb.write_text(script)
    log = work / "sheet-headless.log"
    env = dict(
        os.environ,
        DRG_LOG=str(log),
        DRG_MAP=shell,
        DRG_ARGS=f"+terrain_karst {recipe} +terrain_karst_features 63 +terrain_seed {args.seed} +mission_next {MISSION_NEXT[mission]} +terrain_director 0 +terrain_crawlers 0 +mission_hold_waves 0 +tel_record 0 +terrain_worm 0",
    )
    if log.exists():
        log.unlink()
    subprocess.run(["bash", str(REPO / "tests" / "run-headless.sh"), str(gdb), str(base)], cwd=REPO, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=420)
    t2 = time.time()
    pngs = sorted((base / "id1").glob("vkQuake-*.png"), key=lambda p: p.name)
    stills = [Image.open(p).convert("RGB") for p in pngs[: len(views)]]
    while len(stills) < len(views):
        stills.append(None)
    goal = "drill" if "drill" in marks else "target0" if "target0" in marks else "start"
    plan_im = sh.plan_image(cave, marks, views, info, px_per_cell=3)
    sec_im = sh.section_image(cave, marks["start"][:2], marks[goal][:2], marks, floor_z=info["goal_floor"], title=f"section start -> {goal}", figure_xy=marks[goal][:2])
    cross = sh.section_image(cave, (marks[goal][0] - 700, marks[goal][1]), (marks[goal][0] + 700, marks[goal][1]), marks, floor_z=info["goal_floor"], title=f"section west-east through the {goal}", figure_xy=marks[goal][:2])
    sec_both = Image.new("RGB", (sec_im.size[0], sec_im.size[1] + cross.size[1] + 4), (16, 16, 20))
    sec_both.paste(sec_im, (0, 0))
    sec_both.paste(cross.resize((min(cross.size[0], sec_im.size[0]), cross.size[1])), (0, sec_im.size[1] + 4))
    area = info["walk_area"]
    lines = [
        f"revision {rev}   cave hash {hash_}   recipe {recipe} on {shell}   marks {', '.join(f'{k} {v[0]:.0f},{v[1]:.0f},{v[2]:.0f}' for k, v in marks.items())}",
        f"walkable floor {area / 1e6:.2f} M units^2 = {area / info['footprint']:.0f} player footprints; the start reaches {info['reach_area'] / area * 100:.0f}% of it",
        f"start -> {goal}: {info['path_start_goal']:.0f} units of walking" + (f"; {goal} -> beacon: {info['path_goal_beacon']:.0f}" if info["path_goal_beacon"] else ""),
        f"within the hold radius (700) of the {goal}: {info['near_area'] / 1e6:.2f} M units^2 = {info['near_area'] / info['footprint']:.0f} player footprints",
        "player: 32 x 32 x 56, eye 46 above the floor; step 18; walkable = floor normal z >= 0.55 with 58 clear above",
        "views are engine screenshots from a listen server, calm (no director, crawlers or waves), god mode, no weapon model",
        "route is a graph through the exported mesh (5x5-cell hops within a step), not the monsters' own pathfinding",
    ]
    out = Path(args.out)
    if not out.is_absolute():
        out = REPO / out
    sheet_path = out / f"{mission}-{args.seed}.png"
    size = sh.compose(stills, plan_im, sec_both, f"{mission} seed {args.seed}  ({RECIPES[mission][1]})", lines, views, sheet_path)
    sidecar = {
        "mission": mission, "seed": args.seed, "revision": rev, "cave_hash": hash_, "marks": marks, "views": views,
        "metrics": {k: v for k, v in info.items() if not isinstance(v, (list, set))},
        "seconds": {"marks_pass": round(t1 - t0, 1), "engine_stills": round(t2 - t1, 1), "total": round(time.time() - t0, 1)},
        "stills_captured": sum(1 for s in stills if s is not None),
    }
    (out / f"{mission}-{args.seed}.json").write_text(json.dumps(sidecar, indent=1))
    print(f"sheet: {sheet_path} {size[0]}x{size[1]}, {sidecar['stills_captured']}/{len(views)} engine stills, {sidecar['seconds']}")
    return 0 if sidecar["stills_captured"] == len(views) else 1


def replay_main(args):
    import pair  # noqa: E402

    sdir, cdir = Path(args.server_dir), Path(args.client_dir)
    servers, loads = pair.server_maps(sdir), pair.client_loads(cdir)
    srv = next((s for s in servers if (args.map is None or s["map"] == args.map) and (args.seed is None or s["seed"] == args.seed)), None)
    if srv is None:
        raise SystemExit("replay: no matching server map")
    typ, _, phase = args.event.partition(":")
    ev = next((p for _, p in srv["events"] if p.get("type") == typ and (not phase or p.get("phase") == phase)), None)
    if ev is None:
        raise SystemExit(f"replay: no {args.event} on {srv['map']} {srv['seed']}")
    t = float(ev["t"]) + args.offset
    hit = pair.locate(srv, loads, t)
    if hit is None:
        raise SystemExit("replay: no client demo was open then")
    load, demo_t, skew = hit
    # where the server had the client's player at t (the player slot is the client's name's slot)
    slot_pos = None
    for _, p in srv["players"]:
        if p.get("t", 0) >= t:
            for q in p.get("p", []):
                if q.get("n") == load["client"] or len(p["p"]) == 1:
                    slot_pos = q["o"]
                    break
            break
    sessions_root = Path(load["file"]).resolve().parent.parent
    home = Path(args.home)
    base = scratch_base(home, "replay", default_data(), sessions=sessions_root)
    for old in (base / "id1").glob("vkQuake-*.png"):
        old.unlink()
    plans = [(0, load["demo"], [(demo_t, 0)])]
    script = clips.capture_script(plans).replace("playdemo flight/", "playdemo ")
    work = home / "work"
    work.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    log_text = clips.run_engine(script, base, "id1", work, "replay")
    shots = clips.parse_shots(log_text)
    pngs = sorted((base / "id1").glob("vkQuake-*.png"), key=lambda p: p.name)
    res = {"event": args.event, "map": srv["map"], "seed": srv["seed"], "server_t": t, "demo": load["demo"], "demo_t": demo_t, "client_clock_skew_s": round(skew, 3), "engine_seconds": round(time.time() - t0, 1)}
    if shots:
        res["replay_t"] = shots[0]["t"]
        res["replay_pos"] = shots[0]["pos"]
        res["server_pos"] = slot_pos
        if slot_pos:
            res["distance_units"] = round(math.dist(shots[0]["pos"], slot_pos), 1)
    if pngs:
        out = Path(args.out)
        out.mkdir(parents=True, exist_ok=True)
        dest = out / f"replay-{srv['map']}-{srv['seed']}-{args.event.replace(':', '_')}.png"
        pngs[0].replace(dest)
        res["still"] = str(dest)
    print(json.dumps(res, indent=1))
    return 0 if shots and res.get("distance_units", 1e9) < args.tolerance else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description="stills.py sheet MISSION SEED | stills.py replay SERVER_DIR CLIENT_DIR --event E")
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("sheet", help="a stills sheet for a mission and seed")
    s.add_argument("mission")
    s.add_argument("seed", type=int)
    s.add_argument("--out", default="review/loop")
    s.add_argument("--home", default="/tmp/utw-sheet")
    s.add_argument("--port", type=int, default=26012)
    r = sub.add_parser("replay", help="replay the client demo at a server event and compare positions")
    r.add_argument("server_dir")
    r.add_argument("client_dir")
    r.add_argument("--event", required=True)
    r.add_argument("--map")
    r.add_argument("--seed", type=int)
    r.add_argument("--offset", type=float, default=0.0, help="seconds after the event")
    r.add_argument("--out", default="/tmp/utw-sheet/replay")
    r.add_argument("--home", default="/tmp/utw-sheet")
    r.add_argument("--tolerance", type=float, default=96.0, help="units the replayed view may differ from the server's player")
    a = ap.parse_args(argv)
    return sheet_main(a) if a.cmd == "sheet" else replay_main(a)


if __name__ == "__main__":
    sys.exit(main())
