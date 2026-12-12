#!/usr/bin/env python3
"""Checks the session folders tests/telemetry_loopback.sh leaves, then runs the session tools on them.

    uv run --with mcap --with rerun-sdk --with polars --with numpy python tests/telemetry_check.py SERVER_SESSION CLIENT_SESSION

Prints message counts per topic and sizes; exits 1 with the reasons when a gate fails. The two folders are
merged (symlinks) into SERVER_SESSION/../combined for convert.py and report.py.
"""
import json
import subprocess
import sys
from collections import Counter
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "tools" / "session"))
import sessionlib  # noqa: E402

problems = []


def need(cond, what):
    if not cond:
        problems.append(what)
    return cond


def main():
    server_dir, client_dir = Path(sys.argv[1]), Path(sys.argv[2])
    servers, _ = sessionlib.session_files(server_dir)
    _, clients = sessionlib.session_files(client_dir)
    names = sorted(p.name for p in servers)
    need(any(n.startswith("server-workhub-0") for n in names) and any(n.startswith("server-drgbox-") for n in names) and len(names) == 3, f"server files {names}")
    sfs = {p.name: sessionlib.read_mcap(p) for p in servers}
    for name, mf in sfs.items():
        lo, hi = mf.wall_span()
        mins = max((hi - lo) / 60e9, 1 / 60)
        print(f"{name}: {mf.size} bytes over {(hi - lo) / 1e9:.0f} s ({mf.size / mins / 1e6:.2f} MB/min), complete={mf.complete}; "
              + ", ".join(f"{t} {len(m)}" for t, m in mf.topics.items()))
        need(mf.complete, f"{name} not closed cleanly")
        for topic in ("/server/players", "/server/monsters", "/server/events", "/server/perf"):
            need(len(mf.messages(topic)) > 0, f"{name}: no {topic}")
    cave = next(mf for n, mf in sfs.items() if "drgbox" in n)
    ev = [p for _, p in cave.messages("/server/events")]
    types = Counter(p["type"] for p in ev)
    print("cave events:", dict(types))
    sub = Counter(p["rec"]["type"] for p in ev if p["type"] == "director")
    print("cave director records:", dict(sub))
    need(types["shot"] > 0, "no shot events")
    need(any(p["type"] == "bookmark" and p.get("slot") == 0 and p.get("note") == "first mark" for p in ev), "no bookmark from slot 0")
    need(types["player_death"] >= 1, "no player_death event")
    need(sub["player_death"] >= 1, "no director player_death record mirrored")
    need(sub["header"] == 1, "no director header mirrored")
    need(types["respawn"] >= 1, "no respawn event")
    need(any(p["type"] == "hub" and p.get("what") == "countdown" for p in ev), "no hub countdown event")
    need(any(p["type"] == "hub" and p.get("what") == "return" for p in ev), "no hub return event")
    need(types["mesh_export"] >= 1 and (cave.path.parent / next(p["file"] for p in ev if p["type"] == "mesh_export")).exists(), "no cave mesh")
    need(not any(p["type"] == "queue_overflow" and p.get("state") == "results" for p in ev), "queue overflow during the results screen")
    print("queue discards on the results screen:", sum(p.get("commands", 0) for p in ev if p["type"] == "queue_discard"))
    hub_files = [mf for n, mf in sfs.items() if "workhub" in n]
    for mf in hub_files:
        evs = [p for _, p in mf.messages("/server/events")]
        need(any(p["type"] == "mesh_export" and p.get("what") == "bsp" for p in evs), f"{mf.path.name}: no BSP mesh export")
    need(any(p["type"] == "hub" and p.get("what") == "portal" for mf in hub_files for _, p in mf.messages("/server/events")), "no hub portal event")
    need(any(p["type"] == "bookmark" and p.get("id") == 2 for mf in hub_files for _, p in mf.messages("/server/events")), "no bookmark 2 on the hub")
    monsters = cave.messages("/server/monsters")
    need(any(p.get("full") for _, p in monsters), "no full monster snapshot")
    print("monsters tracked at the first full snapshot:", next(len(p["m"]) for _, p in monsters if p.get("full")))

    need(len(clients) == 1, f"client files {clients}")
    cf = sessionlib.read_mcap(clients[0])
    lo, hi = cf.wall_span()
    print(f"{cf.path.name}: {cf.size} bytes over {(hi - lo) / 1e9:.0f} s, complete={cf.complete} ({cf.error}), read {cf.bytes_read} of {cf.size}; "
          + ", ".join(f"{t} {len(m)}" for t, m in cf.topics.items()))
    need(not cf.complete, "the SIGKILLed client's file was closed?")
    cev = Counter(p["type"] for _, p in cf.messages("/client/events"))
    print("client events:", dict(cev))
    need(cev["map_load"] == 3, f"client map loads {cev['map_load']}")
    need(cev["bookmark"] == 2 and cev["bookmark_ack"] >= 1, "client bookmarks")
    need(len(cf.messages("/client/perf")) > 10 and len(cf.messages("/client/audio")) > 10, "client perf/audio")
    demos = sorted(p.name for p in client_dir.glob("*.dem"))
    print("client demos:", demos, [p.stat().st_size for p in sorted(client_dir.glob("*.dem"))])
    need(len(demos) == 3, f"demos {demos}")

    combined = server_dir.parent.parent.parent.parent / "combined"
    combined.mkdir(exist_ok=True)
    for p in list(server_dir.iterdir()) + list(client_dir.iterdir()):
        if p.is_file() and not (combined / p.name).exists():
            (combined / p.name).symlink_to(p.resolve())
    py = [sys.executable]
    r = subprocess.run(py + [str(REPO / "tools/session/convert.py"), str(combined)], capture_output=True, text=True)
    print(r.stdout[-3000:], r.stderr[-3000:])
    need(r.returncode == 0, "convert.py failed")
    need(any((combined / "out").glob("*.rrd")) and any((combined / "out" / "parquet").rglob("*.parquet")), "no rrd/parquet")
    r = subprocess.run(py + [str(REPO / "tools/session/report.py"), str(combined)], capture_output=True, text=True)
    print(r.stdout[-1000:], r.stderr[-3000:])
    need(r.returncode == 0 and (combined / "out" / "index.html").exists(), "report.py failed")
    if problems:
        print("FAIL:", "; ".join(problems))
        return 1
    print("telemetry_check: all gates passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
