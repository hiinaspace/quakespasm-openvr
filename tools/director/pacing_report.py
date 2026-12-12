#!/usr/bin/env python3
"""Pacing numbers of tests/director_mission.sh runs, one row per seed (docs/director.md, "Pacing check").

    uv run --with mcap python tools/director/pacing_report.py TESTDIR [TESTDIR ...]

TESTDIR is a director_mission.sh scratch folder (director-mission.XXXX). For each seed it reads the director's
jsonl (base-<seed>/id1/flight/) and, when there is one, the server's and the client's MCAP
(base-<seed>/id1/sessions/, clientbase-<seed>/id1/sessions/): phase seconds, spawns, arrivals, the roster at
map start, fiend share of the run, damage taken by class, ammunition picked up (by source) and fired, kill
drops, and sound messages per second (server sent, client parsed).
"""
import json
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "session"))
try:
    import sessionlib  # needs the mcap package
except ImportError:
    sessionlib = None

HP = {"monster_dog": 25, "monster_knight": 75, "monster_demon1": 65, "monster_hell_knight": 250, "monster_ogre": 200, "monster_army": 30,
      "dog": 25, "knight": 75, "fiend": 65, "hellknight": 250, "saucer": 80, "robot2": 160, "robot0": 400, "robot1": 700, "yeti": 600}


def jsonl(path):
    out = []
    for line in open(path, encoding="utf-8"):
        line = line.strip()
        if line:
            try:
                out.append(json.loads(line))
            except ValueError:
                pass
    return out


def seed_row(base: Path):
    files = sorted((base / "id1" / "flight").glob("director-*.jsonl"))
    if not files:
        return None
    ev = jsonl(files[-1])
    by = lambda t: [e for e in ev if e.get("type") == t]
    head = (by("header") or [{}])[0]
    foot = (by("footer") or [{}])[-1]
    spawns = by("spawn")
    row = {"seed": head.get("seed"), "game_s": foot.get("duration"), "phase_s": foot.get("phase_secs"), "cycles": foot.get("cycles"),
           "swarms": foot.get("swarms"), "spawns": len(spawns), "spawn_kinds": dict(Counter(s["kind"] for s in spawns)),
           "arrivals": len(by("arrive")), "director_deaths": len(by("death")), "reclaims": len(by("reclaim")),
           "damage_by": foot.get("damage_by"), "drops": foot.get("drops"), "sounds": foot.get("sounds"),
           "stuck_visible_dir": foot.get("stuck_visible"), "director_hp": sum(HP.get(s["kind"], 0) for s in spawns)}
    phases = by("phase")
    row["over_target_at_change"] = sum(1 for p in phases if p.get("pressure", 0) >= p.get("target", 1e9))
    row["phase_changes"] = len(phases)
    roster = Counter()
    if sessionlib:
        servers = sorted((base / "id1" / "sessions").glob("*/server-drgbox-*.mcap"))
        if servers:
            sv = sessionlib.read_mcap(servers[-1])
            for _, m in sv.messages("/server/monsters"):
                if m.get("full"):
                    roster = Counter(x.get("c") for x in m.get("m", []) if not x.get("dir"))
                    break
            events = [p for _, p in sv.messages("/server/events")]
            picks = [e for e in events if e.get("type") == "pickup"]
            got = Counter()
            for p in picks:
                for a in ("shells", "nails", "rockets", "cells"):
                    if p.get(a):
                        got[(p.get("source"), a)] += p[a]
            row["picked"] = {f"{s}:{a}": n for (s, a), n in sorted(got.items())}
            fired = Counter()
            for e in events:
                if e.get("type") == "shot":
                    fired[e.get("ammo")] += e.get("n", 1)
            row["fired"] = dict(fired)
            row["stuck_visible_tel"] = sum(1 for e in events if e.get("type") == "stuck_visible")
            row["stuck_visible_tel_by"] = dict(Counter(e.get("class") for e in events if e.get("type") == "stuck_visible"))
            taken = Counter()
            for e in events:
                if e.get("type") == "damage" and e.get("dir") == "taken":
                    taken[e.get("by")] += e.get("amount", 0)
            row["taken_by"] = {k: round(v) for k, v in taken.most_common()}
            perf = [p for _, p in sv.messages("/server/perf") if p.get("dir")]
            snd = [p.get("svc_sound", 0) for p in perf]
            row["svc_sound_per_s_server"] = round(sum(snd) / len(snd), 2) if snd else None
            row["svc_sound_max_s_server"] = max(snd) if snd else None
        clients = sorted((base.parent / ("clientbase-" + base.name.split("-", 1)[1]) / "id1" / "sessions").glob("*/client-*.mcap"))
        if clients:
            cl = sessionlib.read_mcap(clients[-1])
            snd = [p.get("svc_sound") for _, p in cl.messages("/client/perf") if p.get("svc_sound") is not None and p.get("map") == "drgbox"]
            row["svc_sound_per_s_client"] = round(sum(snd) / len(snd), 2) if snd else None
    row["roster"] = dict(roster)
    n_roster = sum(roster.values())
    fiends = roster.get("monster_demon1", 0) + row["spawn_kinds"].get("fiend", 0)
    total = n_roster + row["spawns"]
    row["fiend_share"] = round(fiends / total, 3) if total else None
    row["roster_hp"] = sum(HP.get(c, 0) * n for c, n in roster.items())
    return row


def main():
    for d in sys.argv[1:]:
        for base in sorted(Path(d).glob("base-*")):
            r = seed_row(base)
            if r:
                print(json.dumps(r))


if __name__ == "__main__":
    main()
