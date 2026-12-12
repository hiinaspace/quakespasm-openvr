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
