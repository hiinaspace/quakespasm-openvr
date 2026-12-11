#!/usr/bin/env python3
"""Checks one director telemetry file against the gate-B conditions (docs/director.md).

    python3 -I tests/director_check.py FILE [--label TEXT] [--min-arrival 0.6] [--cycles 3]

Prints the measured numbers, one line each, then PASS or FAIL with the reasons. Stdlib only.
"""
import argparse
import json
import statistics
import sys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--label", default="")
    ap.add_argument("--min-arrival", type=float, default=0.60)
    ap.add_argument("--cycles", type=int, default=3)
    ap.add_argument("--min-seconds", type=float, default=240.0)
    args = ap.parse_args()
    ev = []
    for line in open(args.file, encoding="utf-8"):
        line = line.strip()
        if line:
            ev.append(json.loads(line))
    head = ev[0] if ev and ev[0].get("type") == "header" else None
    foot = ev[-1] if ev and ev[-1].get("type") == "footer" else None
    bad = []
    if not head:
        bad.append("no header")
    if not foot:
        bad.append("no footer")
        foot = {}
    cv = (head or {}).get("cvars", {})
    lo, hi, cap = cv.get("min", 700), cv.get("max", 2200), cv.get("max_live", 24)
    by = lambda t: [e for e in ev if e.get("type") == t]
    spawns, arrives, deaths, reclaims = by("spawn"), by("arrive"), by("death"), by("reclaim")
    duration = foot.get("duration", 0)
    print(f"{args.label}: game time {duration:.0f} s, {len(spawns)} spawns, {len(arrives)} arrivals, "
          f"{len(deaths)} deaths, {len(reclaims)} reclaims, seed {head and head.get('seed')}")
    if duration < args.min_seconds:
        bad.append(f"mission lasted {duration:.0f} s of game time, under {args.min_seconds:.0f}")

    # cycles
    cycles = sum(1 for e in by("phase") if e["from"] == "relax" and e["to"] == "build")
    print(f"{args.label}: build/peak/relax cycles completed: {cycles} (footer says {foot.get('cycles')})")
    if cycles < args.cycles:
        bad.append(f"only {cycles} complete cycles")

    # swarm warning before the swarm
    warns, swarms = by("swarm_warn"), by("swarm")
    ok = bool(swarms) and all(any(0 < s["t"] - w["t"] <= 8 for w in warns) for s in swarms)
    print(f"{args.label}: swarms {len(swarms)}, warnings {len(warns)}, "
          f"warning lead {[round(s['t'] - w['t'], 1) for s in swarms for w in warns if 0 < s['t'] - w['t'] <= 8]}")
    if not ok:
        bad.append("no swarm with a warning before it")
    sw_spawns = [s for s in spawns if s["reason"] == "swarm"]
    print(f"{args.label}: swarm spawns {len(sw_spawns)}, sides {sorted(set(s['side'] for s in sw_spawns))}")
    if swarms and not sw_spawns:
        bad.append("the swarm spawned nothing")

    # waves on the objective events
    objs = by("objective")
    for down, reason in ((1, "wave1"), (2, "return")):
        o = [e for e in objs if e["down"] == down]
        w = [s for s in spawns if s["reason"] == reason and o and s["t"] >= o[0]["t"]]
        print(f"{args.label}: objective {down} at {o[0]['t'] if o else None}: {len(w)} '{reason}' spawns")
        if not o or not w:
            bad.append(f"no '{reason}' wave after objective {down}")
    chase = [s for s in spawns if s["reason"] == "chase"]
    print(f"{args.label}: chase spawns (behind, after the return leg starts) {len(chase)}")

    # every spawn: unseen and in the ring
    out = [s for s in spawns if s["exposed"] != 0 or not (lo <= s["path"] <= hi)]
    print(f"{args.label}: spawn records outside the rules (exposed or outside [{lo},{hi}]): {len(out)}")
    if out:
        bad.append(f"{len(out)} spawns break the ring or exposure rule, e.g. {out[0]}")
    sides = {}
    for s in spawns:
        sides[s["side"]] = sides.get(s["side"], 0) + 1
    print(f"{args.label}: spawn sides {sides}")

    # arrival
    arrived_ids = {a["id"] for a in arrives}
    resolved = {d["id"] for d in deaths} | {r["id"] for r in reclaims} | arrived_ids
    kinds = {}
    for s in spawns:
        k = kinds.setdefault(s["kind"], [0, 0, 0])
        k[0] += 1
        k[1] += s["id"] in resolved
        k[2] += s["id"] in arrived_ids
    tot_res = sum(1 for s in spawns if s["id"] in resolved)
    rate = len(arrived_ids) / tot_res if tot_res else 0.0
    print(f"{args.label}: arrival rate {rate * 100:.0f}% of resolved spawns ({len(arrived_ids)} of {tot_res}); "
          f"{len(arrived_ids)} of {len(spawns)} counting spawns still walking")
    for k, (n, r, a) in sorted(kinds.items()):
        print(f"{args.label}:   {k}: spawned {n}, resolved {r}, arrived {a}"
              f" ({(a / r * 100) if r else 0:.0f}% of resolved)")
    if arrives:
        secs = sorted(a["secs"] for a in arrives)
        print(f"{args.label}: seconds to arrive: median {statistics.median(secs):.1f}, p90 {secs[int(len(secs) * 0.9) - 1 if len(secs) > 1 else 0]:.1f}")
    if rate < args.min_arrival:
        bad.append(f"arrival rate {rate * 100:.0f}% is under {args.min_arrival * 100:.0f}%")

    # reclaims, stuck-visible, cap
    why = {}
    for r in reclaims:
        why[r["why"]] = why.get(r["why"], 0) + 1
    print(f"{args.label}: reclaims {why}, roster monsters among them {sum(r['roster'] for r in reclaims)}")
    stops = foot.get("stops", {})
    for k, v in sorted(stops.items()):
        if v:
            print(f"{args.label}:   stop classes, {k}: {v}")
    print(f"{args.label}: stuck but fighting (shooter with sight): {foot.get('stuck_fighting', 0)}; nudged {foot.get('nudged', 0)} times")
    sv = by("stuck_visible")
    print(f"{args.label}: monsters seen stuck beyond the reclaim time plus margin: {len(sv)}")
    if sv:
        bad.append(f"{len(sv)} monsters stood stuck in a player's sight past the reclaim time plus margin")
    peak = max([s["live"] for s in spawns] or [0])
    print(f"{args.label}: most live director monsters at a spawn: {peak} (cap {cap})")
    if peak > cap:
        bad.append("the live cap was exceeded")
    print(f"{args.label}: phase seconds {foot.get('phase_secs')}, damage {foot.get('damage')}, by {foot.get('damage_by')}")
    print(f"{args.label}: director frame cost mean {foot.get('frame_ms_mean')} ms, worst {foot.get('frame_ms_max')} ms; "
          f"field flood mean {foot.get('flood_ms_mean')} ms worst {foot.get('flood_ms_max')} ms; objective flood {foot.get('objective_ms')} ms")
    if foot and foot.get("reason") != "complete":
        bad.append(f"the mission ended with reason {foot.get('reason')}, not complete")
    if bad:
        print(f"{args.label}: FAIL: " + "; ".join(bad))
        return 1
    print(f"{args.label}: PASS")
    return 0


sys.exit(main())
