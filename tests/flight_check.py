#!/usr/bin/env python3
"""Validates a flight JSONL file. Usage: python3 -I tests/flight_check.py FILE [--via key,cmd,target,...]
Exit 0 when every check passes, 1 otherwise. Standard library only.

Checks: every line is JSON; a header (schema 1) first and a completed footer last; one cell_start
and one cell_end per cell (2 per pair); one vote per pair whose resolved variant agrees with the raw
answer and the header's order; at least one dmg with an attacker classname, one monster with a death
time, one mark. (The last three are what the smoke flight is built to produce.)
A vote's "via" (how it was cast: key, cmd or target) is optional in older files, but when present must
be one of those. --via lists the expected "via" of each pair's vote, in order (tests/flight_vote_target.gdb
expects target,cmd)."""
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
    if hdr and hdr[0].get("schema") != 1:
        problems.append("schema is not 1")
    ncells = 2 * len(pairs)
    if len(of("cell_start")) != ncells:
        problems.append(f"{len(of('cell_start'))} cell_start, expected {ncells}")
    if len(of("cell_end")) != ncells:
        problems.append(f"{len(of('cell_end'))} cell_end, expected {ncells}")
    votes = of("vote")
    if len(votes) != len(pairs):
        problems.append(f"{len(votes)} votes, expected {len(pairs)}")
    for p in pairs:
        v = [x for x in votes if x.get("pair") == p["id"]]
        if len(v) != 1:
            problems.append(f"pair {p['id']}: {len(v)} votes")
            continue
        raw, var = v[0].get("raw"), v[0].get("variant")
        if "via" in v[0] and v[0]["via"] not in ("key", "cmd", "target"):
            problems.append(f"pair {p['id']}: vote via {v[0]['via']!r} is not key, cmd or target")
        first = p.get("first")
        second = "b" if first == "a" else "a"
        want = {"1": first, "2": second, "same": "same"}.get(raw)
        if want != var:
            problems.append(f"pair {p['id']}: raw {raw!r} with first={first} should resolve to {want}, file says {var}")
        starts = [c for c in of("cell_start") if c.get("pair") == p["id"]]
        if [c.get("variant") for c in sorted(starts, key=lambda c: c.get("order", 0))] != [first, second]:
            problems.append(f"pair {p['id']}: cells did not run in the header's order")
    if want_via is not None:
        got = [v.get("via") for v in votes]
        if got != want_via:
            problems.append(f"votes were cast via {got}, expected {want_via}")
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
    print(f"OK {path}: {len(recs)} records, {len(pairs)} pairs, {len(of('dmg'))} dmg, "
          f"{len(of('monster'))} monster, {len(of('mark'))} mark, {len(of('tag'))} tag, votes via {[v.get('via', '-') for v in votes]}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
