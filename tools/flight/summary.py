#!/usr/bin/env python3
"""Summarises tasting-flight result files. Usage: python3 -I tools/flight/summary.py FILE.jsonl [MORE.jsonl ...]
Per pair: the question, each player's vote resolved to A/B/same plus tag, and per variant the
duration, how the fight ended, damage taken by attacker class (own grenades and rockets are "self"), median monster lifetime under fire
(first damage to death), total stuck seconds and marks. A coop file (schema 2, several players) is
read as one flight each player played: the fights are shared, the votes, damage, deaths, digs and
marks are the player's own. Standard library only."""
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


PLAYER_KINDS = ("dmg", "mark", "vote", "tag", "death")


def players_of(recs):
    """[(pid, name)] of the flight: the player_join records, or the header's one player in a schema 1 file."""
    joined = [(r["pid"], r.get("name", "")) for r in recs if r.get("type") == "player_join"]
    if joined:
        return joined
    hdr = next((r for r in recs if r.get("type") == "header"), {})
    return [(1, hdr.get("player", ""))]


def player_view(recs, pid, name):
    """The records as one player's own flight, so the per-file code below works unchanged: the header names
    that player, only their dmg/mark/vote/tag/death records stay, and each cell_end carries their own damage,
    positions and health (from their player_end) with the fight's shared fields. A fight they did not take
    part in has no cell_end. Marks get "_ord", their place among all marks of the file (clips.py's key).
    Schema 1 files have one player and pass through."""
    schema2 = any(r.get("type") == "player_end" or r.get("type") == "player_join" for r in recs)
    ends = {(r["pair"], r["variant"]): r for r in recs if r.get("type") == "player_end" and r.get("pid") == pid}
    starts = {(r["pair"], r["variant"]): r for r in recs if r.get("type") == "cell_start"}
    out, ordinal = [], 0
    for r in recs:
        t = r.get("type")
        if t == "mark":
            r = dict(r, _ord=ordinal)
            ordinal += 1
        if t in PLAYER_KINDS:
            if r.get("pid", pid) == pid:
                out.append(r)
        elif t in ("player_join", "player_leave", "player_end"):
            continue
        elif t == "header":
            out.append(dict(r, player=name))
        elif t == "cell_end" and schema2:
            key = (r["pair"], r["variant"])
            st = starts.get(key)
            if st is not None and "players" in st and pid not in st["players"]:
                continue
            r2 = dict(r)
            pe = ends.get(key)
            if pe:
                r2.update(dmg_total=pe["dmg_total"], dmg_by_class=pe["dmg_by_class"], pos=pe["pos"], player_health=pe["player_health"],
                          died=pe["died"], death_t=pe["death_t"], left=pe["left"], terrain_digs=pe.get("terrain_digs", 0))
            else:
                r2.update(dmg_total=0, dmg_by_class={}, pos=[], player_health=0, died=False, death_t=None, left=False, terrain_digs=0)
            out.append(r2)
        else:
            out.append(r)
    return out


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
        "died": ce.get("died"),
        "death_t": ce.get("death_t"),
        "digs": ce.get("terrain_digs"),
        "left": ce.get("left"),
    }


def summarise(path):
    """Prints the file; returns [{pair: resolved vote or None}] with one dict per player."""
    recs, bad = load(path)
    hdr = next((r for r in recs if r.get("type") == "header"), None)
    ftr = next((r for r in recs if r.get("type") == "footer"), None)
    print(f"== {path}")
    if not hdr:
        print("   no header: not a flight file")
        return []
    players = players_of(recs)
    status = "completed" if ftr and ftr.get("completed") else "NOT completed" + (f" ({ftr.get('note')})" if ftr else ", no footer")
    who = ", ".join(f"{n} (#{p})" for p, n in players) if len(players) > 1 else hdr["player"]
    print(f"   flight {hdr['flight']}  {'players' if len(players) > 1 else 'player'} {who}  {hdr.get('date', '')}  seed {hdr['seed']}  skill {hdr.get('skill')}  {status}"
          + (f"  [{bad} unreadable lines]" if bad else ""))
    views = [(p, n, player_view(recs, p, n)) for p, n in players]
    label = {"a": "A", "b": "B", "same": "no difference"}
    outs = {p: {} for p, _, _ in views}
    for p in hdr["pairs"]:
        pid = p["id"]
        print(f"\n   [{pid}] {p['question']}   (first fight was {p['first'].upper()})")
        close = next((r for r in recs if r.get("type") == "vote_close" and r.get("pair") == pid), None)
        for ppid, name, vrecs in views:
            vote = next((r for r in vrecs if r["type"] == "vote" and r["pair"] == pid), None)
            tag = next((r for r in vrecs if r["type"] == "tag" and r["pair"] == pid), None)
            prefix = f"{name}: " if len(views) > 1 else ""
            print(f"     {prefix}vote: {label.get(vote['variant'], '?') if vote else 'none recorded'}"
                  + (f" (answer {vote['raw']}{', via ' + vote['via'] if vote.get('via') else ''}, {vote['seconds']} s to answer)" if vote else "")
                  + f"   tag: {tag['word'] if tag else '-'}")
            outs[ppid][pid] = vote["variant"] if vote else None
        if close and len(views) > 1:
            print(f"     vote closed by {close['reason']} after {close['seconds']} s"
                  + (f"; not answered: {', '.join(n for q, n in players if q in close.get('missing', []))}" if close.get("missing") else ""))
        for v in ("a", "b"):
            shared = cell_numbers(recs, pid, v)
            if not shared:
                print(f"     {v.upper()}: no cell_end")
                continue
            if len(views) == 1:
                n = cell_numbers(views[0][2], pid, v)
                if not n:
                    print(f"     {v.upper()}: no cell_end")
                    continue
            else:
                n = shared
            dmg = ", ".join(f"{k} {int(x)}" for k, x in n["damage_by"]) or "none"
            med = f"{n['life_median']:.1f} s (n={n['life_n']})" if n["life_n"] else "n/a"
            if len(views) == 1:
                print(f"     {v.upper()}: {n['duration']:.0f} s, ended by {n['reason']}, {n['kills']}/{n['total']} down; damage taken {int(n['dmg_total'])} ({dmg})")
            else:
                print(f"     {v.upper()}: {n['duration']:.0f} s, ended by {n['reason']}, {n['kills']}/{n['total']} down; damage taken by all {int(n['dmg_total'])} ({dmg})")
            print(f"        monster life under fire (median) {med}; stuck {n['stuck']:.1f} s total"
                  + (f"; load {n['load_s']:.1f} s" if n["load_s"] is not None else "")
                  + ("; marks " + (", ".join(f"{m['kind']}@{m['t']:.0f}s" for m in n["marks"]) if n["marks"] else "none") if len(views) == 1 else ""))
            if len(views) > 1:
                for ppid, name, vrecs in views:
                    pn = cell_numbers(vrecs, pid, v)
                    if not pn:
                        print(f"        {name}: did not take part")
                        continue
                    pdmg = ", ".join(f"{k} {int(x)}" for k, x in pn["damage_by"]) or "none"
                    print(f"        {name}: damage taken {int(pn['dmg_total'])} ({pdmg}); "
                          + (f"died at {pn['death_t']:.0f} s" if pn["died"] else "survived") + ("; left during the fight" if pn["left"] else "")
                          + f"; digs {pn['digs'] or 0}; marks " + (", ".join(f"{m['kind']}@{m['t']:.0f}s" for m in pn["marks"]) if pn["marks"] else "none"))
    return [outs[p] for p, _, _ in views]


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    results = [r for p in argv[1:] for r in summarise(p)]
    if len(results) > 1:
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
