#!/usr/bin/env python3
"""Summarises tasting-flight result files. Usage: python3 -I tools/flight/summary.py FILE.jsonl [MORE.jsonl ...]
Per pair: the question, each player's vote resolved to A/B/same plus tag, and per variant the
duration, how the fight ended, damage taken by attacker class (own grenades and rockets are "self"), median monster lifetime under fire
(first damage to death), total stuck seconds and marks. Standard library only."""
import json
import statistics
import sys


def attacker_label(name):
    """The engine logs damage the player did to themselves (their own grenades, rockets) with attacker "player"."""
    return "self" if name == "player" else name


def load(path):
    recs, bad = [], 0
    with open(path, encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            try:
                recs.append(json.loads(line))
            except ValueError:
                bad += 1
    return recs, bad


def cell_numbers(recs, pid, variant):
    """The numbers for one fight (pair id, variant a or b), or None when it has no cell_end. Shared with report.py."""
    cs = next((r for r in recs if r["type"] == "cell_start" and r["pair"] == pid and r["variant"] == variant), None)
    ce = next((r for r in recs if r["type"] == "cell_end" and r["pair"] == pid and r["variant"] == variant), None)
    if not ce:
        return None
    mons = [r for r in recs if r["type"] == "monster" and r["pair"] == pid and r["variant"] == variant]
    life = [m["death"] - m["first_dmg"] for m in mons if m.get("death") is not None and m.get("first_dmg") is not None]
    return {
        "start": cs,
        "end": ce,
        "duration": ce["duration"],
        "reason": ce["reason"],
        "kills": ce["kills"],
        "total": ce["total"],
        "dmg_total": ce["dmg_total"],
        "damage_by": [(attacker_label(k), x) for k, x in sorted(ce["dmg_by_class"].items(), key=lambda kv: -kv[1])],
        "life_median": statistics.median(life) if life else None,
        "life_n": len(life),
        "stuck": sum(m.get("stuck_total", 0) for m in mons),
        "marks": [r for r in recs if r["type"] == "mark" and r["pair"] == pid and r["variant"] == variant],
        "load_s": cs["load_s"] if cs else None,
    }


def summarise(path):
    recs, bad = load(path)
    hdr = next((r for r in recs if r.get("type") == "header"), None)
    ftr = next((r for r in recs if r.get("type") == "footer"), None)
    print(f"== {path}")
    if not hdr:
        print("   no header: not a flight file")
        return None
    status = "completed" if ftr and ftr.get("completed") else "NOT completed" + (f" ({ftr.get('note')})" if ftr else ", no footer")
    print(f"   flight {hdr['flight']}  player {hdr['player']}  {hdr.get('date', '')}  seed {hdr['seed']}  skill {hdr.get('skill')}  {status}"
          + (f"  [{bad} unreadable lines]" if bad else ""))
    out = {}
    for p in hdr["pairs"]:
        pid = p["id"]
        vote = next((r for r in recs if r["type"] == "vote" and r["pair"] == pid), None)
        tag = next((r for r in recs if r["type"] == "tag" and r["pair"] == pid), None)
        print(f"\n   [{pid}] {p['question']}")
        label = {"a": "A", "b": "B", "same": "no difference"}
        print(f"     vote: {label.get(vote['variant'], '?') if vote else 'none recorded'}"
              + (f" (answer {vote['raw']}{', via ' + vote['via'] if vote.get('via') else ''}, {vote['seconds']} s to answer)" if vote else "")
              + f"   tag: {tag['word'] if tag else '-'}   first fight was {p['first'].upper()}")
        out[pid] = vote["variant"] if vote else None
        for v in ("a", "b"):
            n = cell_numbers(recs, pid, v)
            if not n:
                print(f"     {v.upper()}: no cell_end")
                continue
            dmg = ", ".join(f"{k} {int(x)}" for k, x in n["damage_by"]) or "none"
            med = f"{n['life_median']:.1f} s (n={n['life_n']})" if n["life_n"] else "n/a"
            print(f"     {v.upper()}: {n['duration']:.0f} s, ended by {n['reason']}, {n['kills']}/{n['total']} down; damage taken {int(n['dmg_total'])} ({dmg})")
            print(f"        monster life under fire (median) {med}; stuck {n['stuck']:.1f} s total; marks "
                  + (", ".join(f"{m['kind']}@{m['t']:.0f}s" for m in n["marks"]) if n["marks"] else "none")
                  + (f"; load {n['load_s']:.1f} s" if n["load_s"] is not None else ""))
    return out


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    results = [summarise(p) for p in argv[1:]]
    if len(argv) > 2:
        print("\n== votes across files (A / B / same)")
        pids = []
        for r in results:
            for k in (r or {}):
                if k not in pids:
                    pids.append(k)
        for pid in pids:
            vs = [r.get(pid) for r in results if r]
            print(f"   {pid:14s} A {vs.count('a')}  B {vs.count('b')}  same {vs.count('same')}  none {vs.count(None)}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
