#!/usr/bin/env python3
"""Validates a flight JSONL file.
Usage: python3 -I tests/flight_check.py FILE [--via key,cmd,target,...] [--min-players N] [--differ] [--expect-timeout]
Exit 0 when every check passes, 1 otherwise. Standard library only.

Checks: every line is JSON; a header (schema 1 or 2) first and a completed footer last; one cell_start
and one cell_end per cell (2 per pair); per pair one vote per player (a schema 1 file: one vote) whose resolved
variant agrees with the raw answer and the header's order; at least one dmg with an attacker classname, one
monster with a death time, one mark. (The last three are what the smoke flight is built to produce.)
A vote's "via" (how it was cast: key, cmd or target) is optional in older files, but when present must
be one of those.

Schema 2 adds players. Every player_join has a distinct pid and a name; every dmg, mark, vote, tag, death
and player_end names a known pid with its name; each fight has one player_end per player listed in its
cell_start and the cell_end's damage is their sum; each pair has one vote_close (all, timeout or nobody)
whose "voted" list is exactly the players with a vote record, and a vote is never cast twice by a player.
Options:
  --via LIST          the expected "via" of every vote record, in file order (tests/flight_vote_target.gdb: target,cmd)
  --min-players N     at least N players have vote records
  --differ            some pair has two players whose resolved votes differ
  --expect-timeout    some pair's vote closed by timeout (a player did not answer)"""
import json
import sys


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    path = argv[1]
    want_via = None
    if "--via" in argv:
        want_via = argv[argv.index("--via") + 1].split(",")
    min_players = int(argv[argv.index("--min-players") + 1]) if "--min-players" in argv else 0
    want_differ = "--differ" in argv
    want_timeout = "--expect-timeout" in argv
    problems = []
    recs = []
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            if not line.strip():
                continue
            try:
                recs.append(json.loads(line))
            except ValueError as e:
                problems.append(f"line {n}: not JSON ({e})")
    with open(path, "rb") as f:
        data = f.read()
    if data and not data.endswith(b"\n"):
        problems.append("file does not end with a newline (truncated?)")

    def of(t):
        return [r for r in recs if r.get("type") == t]

    hdr, ftr = of("header"), of("footer")
    if len(hdr) != 1 or not recs or recs[0].get("type") != "header":
        problems.append("no single header as the first record")
    if len(ftr) != 1 or not recs or recs[-1].get("type") != "footer":
        problems.append("no footer as the last record")
    elif not ftr[0].get("completed"):
        problems.append("footer says the flight did not complete")
    pairs = hdr[0].get("pairs", []) if hdr else []
    schema = hdr[0].get("schema") if hdr else None
    if hdr and schema not in (1, 2):
        problems.append("schema is not 1 or 2")
    ncells = 2 * len(pairs)
    if len(of("cell_start")) != ncells:
        problems.append(f"{len(of('cell_start'))} cell_start, expected {ncells}")
    if len(of("cell_end")) != ncells:
        problems.append(f"{len(of('cell_end'))} cell_end, expected {ncells}")

    # players (schema 2)
    players = {}
    if schema == 2:
        if hdr[0].get("mode") not in ("solo", "coop"):
            problems.append(f"header mode {hdr[0].get('mode')!r} is not solo or coop")
        for j in of("player_join"):
            if not isinstance(j.get("pid"), int) or not j.get("name"):
                problems.append(f"player_join without a pid and a name: {j}")
            elif j["pid"] in players:
                problems.append(f"pid {j['pid']} joined twice")
            else:
                players[j["pid"]] = j["name"]
        if not players:
            problems.append("no player_join record")
        for t in ("dmg", "mark", "vote", "tag", "death", "player_end"):
            for r in of(t):
                if r.get("pid") not in players:
                    problems.append(f"{t} record names unknown pid {r.get('pid')}")
                elif r.get("name") != players[r["pid"]]:
                    problems.append(f"{t} record for pid {r['pid']} has name {r.get('name')!r}, joined as {players[r['pid']]!r}")
        # one player_end per player of each fight, and the fight's damage is the sum
        for c in of("cell_start"):
            key = (c.get("pair"), c.get("variant"))
            ends = [e for e in of("player_end") if (e.get("pair"), e.get("variant")) == key]
            if sorted(e.get("pid") for e in ends) != sorted(c.get("players", [])):
                problems.append(f"fight {key}: player_end for {sorted(e.get('pid') for e in ends)}, cell_start lists {c.get('players')}")
            ce = [e for e in of("cell_end") if (e.get("pair"), e.get("variant")) == key]
            if ce and abs(sum(e.get("dmg_total", 0) for e in ends) - ce[0].get("dmg_total", 0)) > 1:
                problems.append(f"fight {key}: cell_end dmg_total {ce[0].get('dmg_total')} is not the players' sum")
        for e in of("player_end"):
            if not isinstance(e.get("pos"), list) or "dmg_by_class" not in e or "died" not in e:
                problems.append(f"player_end for pid {e.get('pid')} lacks pos, dmg_by_class or died")
    else:
        players = {1: hdr[0].get("player") if hdr else ""}

    votes = of("vote")
    voters = {}
    for p in pairs:
        v = [x for x in votes if x.get("pair") == p["id"]]
        seen = [x.get("pid", 1) for x in v]
        if len(set(seen)) != len(seen):
            problems.append(f"pair {p['id']}: a player voted twice ({seen})")
        if schema != 2 and len(v) != 1:
            problems.append(f"pair {p['id']}: {len(v)} votes")
        if not v:
            problems.append(f"pair {p['id']}: no vote")
            continue
        first = p.get("first")
        second = "b" if first == "a" else "a"
        for x in v:
            raw, var = x.get("raw"), x.get("variant")
            if "via" in x and x["via"] not in ("key", "cmd", "target"):
                problems.append(f"pair {p['id']}: vote via {x['via']!r} is not key, cmd or target")
            want = {"1": first, "2": second, "same": "same"}.get(raw)
            if want != var:
                problems.append(f"pair {p['id']}: raw {raw!r} with first={first} should resolve to {want}, file says {var}")
            voters.setdefault(x.get("pid", 1), set()).add(p["id"])
        starts = [c for c in of("cell_start") if c.get("pair") == p["id"]]
        if [c.get("variant") for c in sorted(starts, key=lambda c: c.get("order", 0))] != [first, second]:
            problems.append(f"pair {p['id']}: cells did not run in the header's order")
        if schema == 2:
            vc = [c for c in of("vote_close") if c.get("pair") == p["id"]]
            if len(vc) != 1:
                problems.append(f"pair {p['id']}: {len(vc)} vote_close records")
            else:
                if vc[0].get("reason") not in ("all", "timeout", "nobody"):
                    problems.append(f"pair {p['id']}: vote_close reason {vc[0].get('reason')!r}")
                if sorted(vc[0].get("voted", [])) != sorted(seen):
                    problems.append(f"pair {p['id']}: vote_close voted {vc[0].get('voted')} but the votes are from {seen}")
                if vc[0].get("reason") == "all" and vc[0].get("missing"):
                    problems.append(f"pair {p['id']}: closed by all with missing players {vc[0].get('missing')}")
                if vc[0].get("reason") == "timeout" and not vc[0].get("missing"):
                    problems.append(f"pair {p['id']}: closed by timeout with nobody missing")
    if want_via is not None:
        got = [v.get("via") for v in votes]
        if got != want_via:
            problems.append(f"votes were cast via {got}, expected {want_via}")
    if min_players and len(voters) < min_players:
        problems.append(f"votes from {len(voters)} players, expected at least {min_players}")
    if want_differ:
        differ = False
        for p in pairs:
            resolved = {x.get("variant") for x in votes if x.get("pair") == p["id"]}
            differ = differ or len(resolved) > 1
        if not differ:
            problems.append("no pair has two players with different votes")
    if want_timeout and not any(c.get("reason") == "timeout" for c in of("vote_close")):
        problems.append("no vote closed by timeout")
    if not any(r.get("attacker") for r in of("dmg")):
        problems.append("no dmg record with an attacker classname")
    if not any(r.get("death") is not None for r in of("monster")):
        problems.append("no monster record with a death time")
    if not of("mark"):
        problems.append("no mark record")
    if problems:
        print("FAIL " + path)
        for p in problems:
            print("  - " + p)
        return 1
    print(f"OK {path}: {len(recs)} records, {len(pairs)} pairs, {len(players)} players, {len(of('dmg'))} dmg, "
          f"{len(of('monster'))} monster, {len(of('mark'))} mark, {len(of('tag'))} tag, votes via {[v.get('via', '-') for v in votes]}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
