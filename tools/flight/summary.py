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
            cs = next((r for r in recs if r["type"] == "cell_start" and r["pair"] == pid and r["variant"] == v), None)
            ce = next((r for r in recs if r["type"] == "cell_end" and r["pair"] == pid and r["variant"] == v), None)
            if not ce:
                print(f"     {v.upper()}: no cell_end")
                continue
            mons = [r for r in recs if r["type"] == "monster" and r["pair"] == pid and r["variant"] == v]
            life = [m["death"] - m["first_dmg"] for m in mons if m.get("death") is not None and m.get("first_dmg") is not None]
            stuck = sum(m.get("stuck_total", 0) for m in mons)
            marks = [r for r in recs if r["type"] == "mark" and r["pair"] == pid and r["variant"] == v]
            dmg = ", ".join(f"{attacker_label(k)} {int(x)}" for k, x in sorted(ce["dmg_by_class"].items(), key=lambda kv: -kv[1])) or "none"
            med = f"{statistics.median(life):.1f} s (n={len(life)})" if life else "n/a"
            ml = f"{ce['kills']}/{ce['total']} down"
            print(f"     {v.upper()}: {ce['duration']:.0f} s, ended by {ce['reason']}, {ml}; damage taken {int(ce['dmg_total'])} ({dmg})")
            print(f"        monster life under fire (median) {med}; stuck {stuck:.1f} s total; marks "
                  + (", ".join(f"{m['kind']}@{m['t']:.0f}s" for m in marks) if marks else "none")
                  + (f"; load {cs['load_s']:.1f} s" if cs else ""))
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
