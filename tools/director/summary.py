#!/usr/bin/env python3
"""Summarises director telemetry files (docs/director.md).

    python3 -I tools/director/summary.py FILE [FILE ...]

Per mission: waves, spawns by type, arrival rate and median seconds to arrive, reclaims by reason, time share
per phase, damage by class. Stdlib only.
"""
import json
import statistics
import sys


def load(path):
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                try:
                    out.append(json.loads(line))
                except ValueError:
                    pass  # a line cut off by a crash
    return out


def summarise(path):
    ev = load(path)
    by = lambda t: [e for e in ev if e.get("type") == t]
    head = by("header")[0] if by("header") else {}
    foot = by("footer")[-1] if by("footer") else None
    spawns, arrives, deaths, reclaims = by("spawn"), by("arrive"), by("death"), by("reclaim")
    print(f"== {path}")
    print(f"seed {head.get('seed')} recipe {head.get('recipe')} skill {head.get('skill')} players {head.get('players')}"
          f"  ended: {foot['reason'] if foot else 'no footer (the run was cut off)'}")
    last_t = max((e.get("t", 0) for e in ev), default=0)
    print(f"game time {foot['duration'] if foot else last_t:.0f} s")
    reasons = {}
    groups = {}
    for s in spawns:
        reasons[s["reason"]] = reasons.get(s["reason"], 0) + 1
        groups[s["group"]] = s["reason"]
    waves = {}
    for g, r in groups.items():
        waves[r] = waves.get(r, 0) + 1
    print("waves (groups) by reason: " + (", ".join(f"{r} {n}" for r, n in sorted(waves.items())) or "none"))
    print(f"swarm warnings {len(by('swarm_warn'))}, swarms {len(by('swarm'))}, objective events {[e['down'] for e in by('objective')]}")
    kinds = {}
    for s in spawns:
        kinds.setdefault(s["kind"], {"spawned": 0, "arrived": 0, "resolved": 0})["spawned"] += 1
    arrived = {a["id"] for a in arrives}
    resolved = {d["id"] for d in deaths} | {r["id"] for r in reclaims} | arrived
    for s in spawns:
        k = kinds[s["kind"]]
        k["arrived"] += s["id"] in arrived
        k["resolved"] += s["id"] in resolved
    print("spawns by type: " + (", ".join(f"{k} {v['spawned']}" for k, v in sorted(kinds.items())) or "none"))
    tot_r = sum(v["resolved"] for v in kinds.values())
    print(f"arrival: {len(arrived)} of {tot_r} resolved ({(100 * len(arrived) / tot_r) if tot_r else 0:.0f}%), {len(arrived)} of {len(spawns)} spawned")
    for k, v in sorted(kinds.items()):
        print(f"  {k}: {v['arrived']} of {v['resolved']} resolved arrived")
    if arrives:
        secs = sorted(a["secs"] for a in arrives)
        print(f"seconds to arrive: median {statistics.median(secs):.1f}, slowest {secs[-1]:.1f}")
    why = {}
    for r in reclaims:
        why[r["why"]] = why.get(r["why"], 0) + 1
    print("reclaims: " + (", ".join(f"{w} {n}" for w, n in sorted(why.items())) or "none") +
          f"; stuck in sight past the margin: {len(by('stuck_visible'))}")
    stops = (foot or {}).get("stops", {})
    for k, v in sorted(stops.items()):
        if v:
            print(f"  stops, {k}: " + ", ".join(f"{c} {n}" for c, n in sorted(v.items())))
    if foot:
        print(f"stuck but fighting {foot.get('stuck_fighting', 0)}, stuck idle in view {foot.get('stuck_visible', 0)}, nudged {foot.get('nudged', 0)} times")
    if deaths:
        alive = sorted(d["alive"] for d in deaths)
        print(f"deaths {len(deaths)}, median seconds alive {statistics.median(alive):.1f}")
    ps = (foot or {}).get("phase_secs")
    if ps:
        tot = sum(ps.values()) or 1
        print("time per phase: " + ", ".join(f"{k} {v:.0f} s ({100 * v / tot:.0f}%)" for k, v in ps.items()) +
              f"; cycles {foot.get('cycles')}")
    dmg = {}
    for d in by("dmg"):
        dmg[d["by"]] = dmg.get(d["by"], 0) + d["take"]
    print("damage by class: " + (", ".join(f"{k} {v:.0f}" for k, v in sorted(dmg.items(), key=lambda x: -x[1])) or "none")
          + f"; player deaths {len(by('player_death'))}")
    if foot:
        print(f"director cost per server frame: mean {foot.get('frame_ms_mean')} ms, worst {foot.get('frame_ms_max')} ms")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    for p in sys.argv[1:]:
        summarise(p)
