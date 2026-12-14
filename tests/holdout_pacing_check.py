#!/usr/bin/env python3
"""Reads one drill-holdout director telemetry file and reports how the defense was paced (docs/missions.md).

    python3 -I tests/holdout_pacing_check.py FILE [--label TEXT] [--expect paced|legacy|any] [--recover 12]

Prints one line per measure and PASS or FAIL. With --expect paced (the terrain_holdout_pacing 1 default) the
pacing conditions are checked; with legacy (0) they are only reported, so the two runs read side by side.
Stdlib only.
"""
import argparse
import json
import math
import statistics
import sys

SPAN_STALL_NOTICE = 1.5  # seconds a stall may go before the client is told
OVERLAP_START_GAP = 8.0  # two bursts starting closer than this stacked
STAGE_GUARD = 3.0        # no top-up this close to a stage change
MAX_SILENCE = 20.0       # active hold seconds with no warning or wave


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--label", default="")
    ap.add_argument("--expect", default="any", choices=["paced", "legacy", "any"])
    ap.add_argument("--recover", type=float, default=12.0)
    args = ap.parse_args()
    L = args.label
    ev = [json.loads(x) for x in open(args.file, encoding="utf-8") if x.strip()]
    by = lambda t: [e for e in ev if e.get("type") == t]
    mission = by("mission")
    mt = lambda phase: [e["t"] for e in mission if e.get("phase") == phase]
    bad = []
    foot = (ev[-1] if ev and ev[-1].get("type") == "footer" else {})
    started, done = mt("hold_started"), mt("hold_done")
    stages, stalls, shown = mt("hold_stage"), mt("hold_stalled"), mt("stall_shown")
    sched = by("hold_sched")
    paced = any(e.get("what") == "begin" for e in sched)
    print(f"{L}: pacing {'ON' if paced else 'off'}; hold {started[:1]} -> {done[:1]}; stages at {stages}; stalls {stalls}; mission {foot.get('reason')}")
    if not started or not done:
        print(f"{L}: FAIL: the hold did not start and finish")
        return 1
    t0, t1 = started[0], done[0]
    spawns, bursts, warns = by("spawn"), by("burst"), by("hold_warn")
    arrives = by("arrive")
    drill = next((e["drill"] for e in sched if e.get("what") == "begin"), None)

    # who spawned during the hold, and when
    hold_sp = [s for s in spawns if t0 <= s["t"] <= t1 + 8]
    reasons = {}
    for s in hold_sp:
        reasons[s["reason"]] = reasons.get(s["reason"], 0) + 1
    print(f"{L}: spawns from {t0:.1f} to {t1 + 8:.1f} (hold plus 8 s): {len(hold_sp)} by reason {reasons}")
    indep = [s for s in spawns if t0 <= s["t"] <= t1 and not s["reason"].startswith("hold") or (t0 <= s["t"] <= t1 and s["reason"] == "holdtop")]
    indep_names = sorted({s["reason"] for s in indep})
    print(f"{L}: spawns during the hold from a source other than the stage waves: {len(indep)} {indep_names}")

    # bursts: start and the span the groups took
    rows = []
    for i, b in enumerate(bursts):
        nxt = [x["t"] for x in bursts[i + 1:] if x["reason"] == b["reason"]]
        end_cap = min([b["t"] + 25.0] + nxt)
        mine = [s["t"] for s in spawns if s["reason"] == b["reason"] and b["t"] <= s["t"] < end_cap]
        rows.append((b["t"], max(mine) if mine else b["t"], b["reason"], len(mine)))
    rows = [r for r in rows if t0 - 1 <= r[0] <= t1 + args.recover + 30]
    rows.sort()
    for r in rows:
        print(f"{L}:   burst {r[2]:<18} starts {r[0]:7.2f} last group {r[1]:7.2f} ({r[3]} groups)")
    pursuit = ('return', 'chase')  # the return and the chase are one beat by design
    stacked = [(a, b) for a, b in zip(rows, rows[1:]) if (b[0] - a[0] < OVERLAP_START_GAP or b[0] < a[1]) and not (a[2] in pursuit and b[2] in pursuit)]
    print(f"{L}: bursts starting within {OVERLAP_START_GAP:.0f} s of the previous or inside its span: {len(stacked)} "
          f"{[(a[2], b[2], round(b[0] - a[0], 1)) for a, b in stacked]}")
    if stacked:
        bad.append(f"{len(stacked)} stacked bursts")
    if indep and args.expect == "paced":
        bad.append(f"{len(indep)} independent spawns during the hold: {indep_names}")

    # top-ups next to a stage change
    tops = [r for r in rows if "top" in r[2] and t0 <= r[0] <= t1]
    near_stage = [r for r in tops if any(abs(r[0] - st) < STAGE_GUARD for st in stages[1:])]
    after = [r for r in rows if r[0] > t0 and any(0 <= st - r[0] < STAGE_GUARD for st in stages[1:])]
    print(f"{L}: top-ups {len(tops)}; within {STAGE_GUARD:.0f} s of a stage change {len(near_stage)} "
          f"(by director time: {[(r[2], round(r[0], 1)) for r in near_stage]}); bursts landing just before one: {len(after)}")
    if near_stage and args.expect == "paced":
        bad.append("top-up next to a stage change")

    # warnings and silence
    if paced:
        leads = []
        for r in rows:
            if r[2].startswith("hold") and t0 <= r[0] <= t1:
                w = [x for x in warns if x.get("reason") == r[2] and 0 < r[0] - x["t"] <= 12]
                leads.append(round(r[0] - w[-1]["t"], 1) if w else None)
        print(f"{L}: warning lead (wall seconds) before each paced wave: {leads}")
        if any(x is None for x in leads):
            bad.append("a wave without a warning")
        marks = sorted([t0] + [x["t"] for x in warns] + [r[0] for r in rows if t0 <= r[0] <= t1] + [t1])
        gap = max(b - a for a, b in zip(marks, marks[1:]))
        print(f"{L}: longest stretch of the hold with no warning or wave: {gap:.1f} s")
        if gap > MAX_SILENCE + 6 * len(stalls):
            bad.append(f"{gap:.0f} s of silence")
    else:
        marks = sorted([t0] + [r[0] for r in rows if t0 <= r[0] <= t1] + [t1])
        gap = max(b - a for a, b in zip(marks, marks[1:]))
        print(f"{L}: no warnings in this mode; longest stretch with no wave {gap:.1f} s")

    # stalls
    for st in stalls:
        n = [x for x in shown if 0 <= x - st <= SPAN_STALL_NOTICE]
        print(f"{L}: stall at {st:.1f}: client told {'at +%.1f s' % (n[0] - st) if n else 'never (countdown frozen, no message)'}")
        if not n and args.expect == "paced":
            bad.append("a stall with no message")

    # lanes and arrivals
    if paced:
        lanes = next((e for e in by("hold_lanes")), None)
        print(f"{L}: lanes {json.dumps(lanes) if lanes else None}")
        axis = 0 if not lanes or lanes["axis"] == "x" else 1
        ok = tot = 0
        per = {}
        for s in hold_sp:
            if not s["reason"].startswith("hold") or not drill:
                continue
            name = s["reason"].split("_")[-1]
            d = s["pos"][axis] - drill[axis]
            side = "neg" if d < 0 else "pos"
            want = {"west": "neg", "south": "neg", "east": "pos", "north": "pos"}.get(name)
            tot += 1
            hit = want is None or want == side or name == "both"
            ok += hit
            per.setdefault(s["reason"], [0, 0])
            per[s["reason"]][0] += 1
            per[s["reason"]][1] += hit
        print(f"{L}: spawns on the intended side {ok} of {tot}; by wave (spawned, right side) {per}")
        if tot and ok < tot:
            bad.append("a wave spawned on the wrong side")
    hold_ids = {s["id"] for s in spawns if t0 <= s["t"] <= t1 + 8}
    arr = [a for a in arrives if a["id"] in hold_ids]
    dead = {d["id"] for d in by("death")} | {r["id"] for r in by("reclaim")} | {a["id"] for a in arrives}
    res = [i for i in hold_ids if i in dead]
    rate = len({a["id"] for a in arr}) / len(res) if res else 0.0
    allspawn = {s["id"] for s in spawns}
    ar_all = {a["id"] for a in arrives}
    res_all = [i for i in allspawn if i in dead]
    print(f"{L}: arrival rate of the hold's spawns {rate * 100:.0f}% ({len({a['id'] for a in arr})} of {len(res)} resolved, {len(hold_ids)} spawned); "
          f"whole mission {len(ar_all) / len(res_all) * 100 if res_all else 0:.0f}%")
    hd = [a["hold_d"] for a in arr if "hold_d" in a]
    if hd:
        print(f"{L}: arrivals' distance from the drill: median {statistics.median(hd):.0f}, max {max(hd)}, within the hold radius (700) {sum(1 for x in hd if x <= 700)} of {len(hd)}")
    sec = sorted(a["secs"] for a in arr)
    if sec:
        print(f"{L}: seconds to arrive: median {statistics.median(sec):.1f}, p90 {sec[max(0, int(len(sec) * 0.9) - 1)]:.1f}")
    if args.expect == "paced" and rate < 0.60:
        bad.append(f"hold arrival rate {rate * 100:.0f}% under 60%")

    # extraction
    pur = [r for r in rows if r[2] in ("return", "chase")]
    for r in pur:
        print(f"{L}: {r[2]} starts at {r[0]:.1f}, {r[0] - t1:.1f} s after the drill was through")
    if pur and args.expect == "paced" and min(r[0] for r in pur) - t1 < args.recover - 1:
        bad.append("pursuit inside the recovery window")
    clash = [r for r in rows if r[2] in ("return", "chase") and any(o is not r and o[0] <= r[0] <= o[1] + 2 and o[2] not in ("return", "chase") for o in rows)]
    if clash:
        print(f"{L}: pursuit overlapping a hold or swarm burst: {[(c[2], c[0]) for c in clash]}")
    print(f"{L}: mission ended with reason {foot.get('reason')}")
    if foot.get("reason") != "complete":
        bad.append("the mission did not complete")
    if bad:
        print(f"{L}: {'FAIL' if args.expect == 'paced' else 'NOTE'}: " + "; ".join(bad))
        return 1 if args.expect == "paced" else 0
    print(f"{L}: PASS")
    return 0


sys.exit(main())
