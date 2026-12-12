#!/usr/bin/env python3
"""One HTML page for a playtest session folder (docs/telemetry.md).

    uv run --with mcap --with numpy python tools/session/report.py SESSION_DIR [-o OUT] [--stills]

Writes OUT/index.html (OUT defaults to SESSION_DIR/out): per map, a timeline (director phases, deaths,
bookmarks, stuck monsters, queue trouble, slow frames), the deaths and what caused them, kills by weapon,
each player's health/armour and ammunition over time, the director's phases, spawns and arrivals by type,
monsters stuck in sight, movement-queue overflows and discards, slow frames, the clients' network and
audio counters, and every bookmark (with a still from the client demo when --stills found one, see
stills.py). Self-contained apart from the still images beside it; no script from the network.
"""
from __future__ import annotations

import argparse
import html
import json
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sessionlib  # noqa: E402

E = html.escape
SERIES = ["--s1", "--s2", "--s3", "--s4", "--s5", "--s6", "--s7", "--s8"]

CSS = """
.viz-root{color-scheme:light;--surface-1:#ffffff;--surface-2:#f4f4f2;--text-primary:#191919;--text-secondary:#666666;--grid:#e3e3e0;
--s1:#257de0;--s2:#f47230;--s3:#00b894;--s4:#f2a600;--s5:#ee7fac;--s6:#008a17;--s7:#6a4ce2;--s8:#ec4647;
--warn:#c77700;--crit:#d42f2f;--phase-build:#dbe9fa;--phase-peak:#fbd8c6;--phase-relax:#e8f4ea;}
@media (prefers-color-scheme: dark){:root:where(:not([data-theme="light"])) .viz-root{color-scheme:dark;--surface-1:#191919;--surface-2:#222221;
--text-primary:#efefef;--text-secondary:#9c9c9c;--grid:#333331;--s1:#338ced;--s2:#e76624;--s3:#00a888;--s4:#d28e05;--s5:#e24d8b;--s6:#0aac23;
--s7:#9887ef;--s8:#eb6263;--warn:#e39a2a;--crit:#ff6b6b;--phase-build:#1c2c40;--phase-peak:#40281c;--phase-relax:#1d3322;}}
body{margin:0;font:14px/1.45 system-ui,sans-serif}
.viz-root{background:var(--surface-1);color:var(--text-primary);padding:16px 24px;max-width:1200px;margin:auto}
h1{font-size:22px;margin:4px 0} h2{font-size:18px;margin:28px 0 6px;border-bottom:1px solid var(--grid);padding-bottom:4px}
h3{font-size:15px;margin:18px 0 4px} .muted{color:var(--text-secondary)}
table{border-collapse:collapse;margin:6px 0 12px;font-size:13px} th,td{padding:3px 10px;text-align:left;border-bottom:1px solid var(--grid);vertical-align:top}
th{color:var(--text-secondary);font-weight:600} td.num,th.num{text-align:right;font-variant-numeric:tabular-nums}
svg text{fill:var(--text-secondary);font-size:11px} .legend span{display:inline-block;margin-right:14px}
.sw{display:inline-block;width:10px;height:10px;border-radius:2px;margin-right:4px;vertical-align:-1px}
.mark{display:flex;gap:16px;align-items:flex-start;margin:10px 0} .mark img{max-width:480px;border-radius:4px}
details{margin:6px 0} code{font-size:12px}
.tag{display:inline-block;padding:0 6px;border-radius:4px;background:var(--surface-2);font-size:12px}
"""


def fmt_t(t):
    t = float(t or 0)
    return f"{int(t // 60)}:{t % 60:04.1f}"


def line_chart(series, width=1100, height=150, ymin=None, ymax=None, xmax=None, unit=""):
    """series: [(label, css var, [(x, y)...])] -> inline SVG with one y axis, legend handled by caller."""
    pts = [p for _, _, s in series for p in s]
    if not pts:
        return "<p class=muted>no samples</p>"
    x0 = 0.0
    x1 = xmax or max(p[0] for p in pts) or 1.0
    y0 = ymin if ymin is not None else min(0.0, min(p[1] for p in pts))
    y1 = ymax if ymax is not None else max(p[1] for p in pts)
    if y1 <= y0:
        y1 = y0 + 1
    L, R, T, B = 44, 70, 8, 20
    W, H = width - L - R, height - T - B

    def sx(x):
        return L + (x - x0) / (x1 - x0 or 1) * W

    def sy(y):
        return T + H - (y - y0) / (y1 - y0) * H

    out = [f'<svg viewBox="0 0 {width} {height}" width="100%" role="img">']
    for i in range(5):
        yv = y0 + (y1 - y0) * i / 4
        out.append(f'<line x1="{L}" x2="{L + W}" y1="{sy(yv):.1f}" y2="{sy(yv):.1f}" stroke="var(--grid)" stroke-width="1"/>')
        out.append(f'<text x="{L - 4}" y="{sy(yv) + 4:.1f}" text-anchor="end">{yv:.0f}{unit}</text>')
    step = 60 if x1 > 240 else 30 if x1 > 90 else 10
    t = 0.0
    while t <= x1:
        out.append(f'<text x="{sx(t):.1f}" y="{height - 4}" text-anchor="middle">{fmt_t(t)}</text>')
        t += step
    for label, var, s in series:
        if not s:
            continue
        # thin to about 2 points per pixel
        keep = max(1, len(s) // (2 * W))
        s2 = s[::keep]
        d = " ".join(f"{'M' if i == 0 else 'L'}{sx(x):.1f},{sy(y):.1f}" for i, (x, y) in enumerate(s2))
        out.append(f'<path d="{d}" fill="none" stroke="var({var})" stroke-width="2" stroke-linejoin="round"><title>{E(label)}</title></path>')
        for x, y in s2[:: max(1, len(s2) // 40)]:
            out.append(f'<circle cx="{sx(x):.1f}" cy="{sy(y):.1f}" r="5" fill="transparent"><title>{E(label)} {fmt_t(x)}: {y:g}{unit}</title></circle>')
        lx, ly = s2[-1]
        out.append(f'<text x="{sx(lx) + 4:.1f}" y="{sy(ly) + 4:.1f}" style="fill:var(--text-primary)">{E(label)}</text>')
    out.append("</svg>")
    return "".join(out)


def legend(items):
    return '<div class="legend">' + "".join(f'<span><i class="sw" style="background:var({v})"></i>{E(l)}</span>' for l, v in items) + "</div>"


def timeline(server, t_end, width=1100):
    ev = server.messages("/server/events")
    L, R = 44, 70
    W = width - L - R
    rows = ["phases", "deaths", "bookmarks", "stuck", "queue", "slow"]
    rh = 18
    height = rh * len(rows) + 24
    span = t_end or 1.0

    def sx(t):
        return L + float(t) / span * W

    out = [f'<svg viewBox="0 0 {width} {height}" width="100%" role="img">']
    for i, r in enumerate(rows):
        out.append(f'<text x="{L - 4}" y="{i * rh + 13}" text-anchor="end">{r}</text>')
        out.append(f'<line x1="{L}" x2="{L + W}" y1="{i * rh + rh - 1}" y2="{i * rh + rh - 1}" stroke="var(--grid)"/>')
    # director phases (mission time t in the record; the record's own t is mission time, the event's t is server time)
    phases = [(p["t"], p["rec"]) for _, p in ev if p.get("type") == "director" and p.get("rec", {}).get("type") == "phase"]
    start = next((p["t"] - p["rec"].get("t", 0) for _, p in ev if p.get("type") == "director" and p.get("rec", {}).get("type") == "header"), None)
    if start is not None:
        cur, cur_t = "build", start
        for t, rec in phases + [(t_end, {"to": None})]:
            out.append(f'<rect x="{sx(cur_t):.1f}" y="1" width="{max(0.5, sx(t) - sx(cur_t)):.1f}" height="{rh - 3}" fill="var(--phase-{cur})"><title>{cur} {fmt_t(cur_t)}-{fmt_t(t)}</title></rect>')
            cur, cur_t = rec.get("to"), t
            if cur is None:
                break
    marks = {
        "player_death": (1, "var(--crit)"),
        "bookmark": (2, "var(--s4)"),
        "stuck_visible": (3, "var(--s5)"),
        "queue_overflow": (4, "var(--warn)"),
        "queue_discard": (4, "var(--text-secondary)"),
        "slow_frame": (5, "var(--s7)"),
    }
    for _, p in ev:
        typ = p.get("type")
        if typ == "director" and p.get("rec", {}).get("type") == "player_death":
            continue
        if typ in marks:
            row, color = marks[typ]
            desc = {k: v for k, v in p.items() if k not in ("type", "t")}
            out.append(
                f'<rect x="{sx(p["t"]) - 2:.1f}" y="{row * rh + 2}" width="4" height="{rh - 5}" rx="1" fill="{color}"><title>{fmt_t(p["t"])} {E(typ)} {E(json.dumps(desc)[:200])}</title></rect>'
            )
    t = 0.0
    step = 60 if span > 240 else 30 if span > 90 else 10
    while t <= span:
        out.append(f'<text x="{sx(t):.1f}" y="{height - 4}" text-anchor="middle">{fmt_t(t)}</text>')
        t += step
    out.append("</svg>")
    return "".join(out)


def table(headers, rows, num=()):
    h = "".join(f'<th class="{"num" if i in num else ""}">{E(str(x))}</th>' for i, x in enumerate(headers))
    body = "".join("<tr>" + "".join(f'<td class="{"num" if i in num else ""}">{x}</td>' for i, x in enumerate(r)) + "</tr>" for r in rows)
    return f"<table><tr>{h}</tr>{body}</table>"


def server_section(sf: sessionlib.McapFile, clients, stills):
    ev = sf.messages("/server/events")
    players = sf.messages("/server/players")
    perf = sf.messages("/server/perf")
    meta = sf.metadata.get("session", {})
    start = next((p for _, p in ev if p.get("type") == "map_start"), {})
    t_vals = [p.get("t", 0) for _, p in ev] + [p.get("t", 0) for _, p in players]
    t_end = max(t_vals) if t_vals else 0
    t0 = min(t_vals) if t_vals else 0
    out = [f'<h2 id="{E(sf.path.stem)}">{E(meta.get("map", sf.path.stem))} <span class=muted>seed {E(meta.get("seed", "?"))}</span></h2>']
    lo, hi = sf.wall_span()
    state = "closed cleanly" if sf.complete else f"<b>not closed</b> ({E(sf.error or 'no footer')}): read up to the last whole record"
    out.append(
        f'<p class=muted><code>{E(sf.path.name)}</code>, {sf.size / 1e6:.2f} MB, {(hi - lo) / 1e9:.0f} s wall, game clock {fmt_t(t0)} to {fmt_t(t_end)}, {state}. '
        + ", ".join(f"{E(t)} {len(m)}" for t, m in sf.topics.items())
        + "</p>"
    )
    if start.get("mission") and start.get("mission") != "none":
        out.append(f"<p>Mission variant: <b>{E(start['mission'])}</b> (recipe {E(str(start.get('recipe', '?')))}, hub run {E(str(start.get('hub_run', '?')))})</p>")
    mission = [p for _, p in ev if p.get("type") == "mission"]
    if mission:
        out.append(f"<h3>Mission phases ({len(mission)})</h3>")
        out.append(table(["time", "variant", "phase", "detail"], [[fmt_t(p.get("t", 0)), E(p.get("variant", "")), E(p.get("phase", "")), E(p.get("detail", "") or "")] for p in mission]))
    out.append("<h3>Timeline</h3>" + timeline(sf, t_end))
    out.append(
        legend([("build", "--phase-build"), ("peak", "--phase-peak"), ("relax", "--phase-relax"), ("player death", "--crit"), ("bookmark", "--s4"), ("stuck in sight", "--s5"), ("queue overflow", "--warn"), ("slow frame", "--s7")])
    )

    # deaths
    pdeaths = [p for _, p in ev if p.get("type") == "player_death"]
    out.append(f"<h3>Player deaths ({len(pdeaths)})</h3>")
    if pdeaths:
        out.append(table(["time", "player", "killed by", "inflictor", "weapon held", "where"], [[fmt_t(p["t"]), E(p.get("name", "")), E(p.get("killer", "")), E(p.get("inflictor", "")), E(p.get("weapon_held", "")), E(str(p.get("o", "")))] for p in pdeaths]))
    taken = Counter()
    for _, p in ev:
        if p.get("type") == "damage" and p.get("dir") == "taken":
            taken[p.get("by", "?")] += p.get("amount", 0)
    if taken:
        out.append("<p>Damage taken by source: " + ", ".join(f"{E(k)} {v:.0f}" for k, v in taken.most_common()) + "</p>")
    mdeaths = [p for _, p in ev if p.get("type") == "death"]
    by_weapon = Counter((p.get("weapon") or p.get("killer") or "?") for p in mdeaths)
    by_class = Counter(p.get("victim_class", "?") for p in mdeaths)
    out.append(f"<h3>Monsters killed ({len(mdeaths)})</h3><p>by weapon or cause: " + ", ".join(f"{E(k)} {v}" for k, v in by_weapon.most_common()) + "<br>by class: " + ", ".join(f"{E(k)} {v}" for k, v in by_class.most_common()) + "</p>")
    shots = Counter()
    for _, p in ev:
        if p.get("type") == "shot":
            shots[(p.get("slot"), p.get("weapon"))] += p.get("n", 1)
    pickups = [p for _, p in ev if p.get("type") == "pickup"]

    # players
    names = {}
    series = defaultdict(lambda: defaultdict(list))
    for _, p in players:
        for pl in p.get("p", []):
            names[pl["s"]] = pl.get("n", f"slot{pl['s']}")
            s = series[pl["s"]]
            s["health"].append((p["t"] - t0, pl.get("h", 0)))
            s["armor"].append((p["t"] - t0, pl.get("ar", 0)))
            for name, v in zip(("shells", "nails", "rockets", "cells"), pl.get("am", [])):
                s[name].append((p["t"] - t0, v))
    for slot, s in sorted(series.items()):
        out.append(f"<h3>{E(names[slot])}: health and armour</h3>")
        out.append(line_chart([("health", "--s1", s["health"]), ("armour", "--s2", s["armor"])], xmax=t_end - t0))
        out.append(f"<h3>{E(names[slot])}: ammunition</h3>")
        out.append(line_chart([("shells", "--s1", s["shells"]), ("nails", "--s2", s["nails"]), ("rockets", "--s3", s["rockets"]), ("cells", "--s7", s["cells"])], xmax=t_end - t0))
        fired = ", ".join(f"{E(w)} {n:.0f}" for (sl, w), n in sorted(shots.items(), key=lambda kv: -kv[1]) if sl == slot)
        got = Counter(f"{p.get('item')} ({p.get('source')})" for p in pickups if p.get("slot") == slot)
        out.append(f"<p>Fired: {fired or 'nothing'}.<br>Picked up: " + (", ".join(f"{E(k)} x{v}" for k, v in got.most_common()) or "nothing") + ".</p>")

    # director
    recs = [p["rec"] for _, p in ev if p.get("type") == "director"]
    if recs:
        out.append("<h3>Director</h3>")
        spawns = Counter(r.get("kind") for r in recs if r.get("type") == "spawn")
        arrivals = Counter(r.get("kind") or r.get("class") for r in recs if r.get("type") == "arrive")
        reclaims = Counter(r.get("kind") or r.get("class") for r in recs if r.get("type") == "reclaim")
        kinds = sorted(set(spawns) | set(arrivals) | set(reclaims), key=lambda k: -spawns.get(k, 0))
        out.append(table(["type", "spawned", "arrived", "reclaimed"], [[E(str(k)), spawns.get(k, 0), arrivals.get(k, 0), reclaims.get(k, 0)] for k in kinds], num=(1, 2, 3)))
        beats = [r for r in recs if r.get("type") in ("phase", "burst", "swarm_warn", "swarm", "objective", "return_leg", "player_death", "mission", "footer")]
        rows = []
        for r in beats:
            rest = {k: v for k, v in r.items() if k not in ("type", "t", "types", "cvars", "count", "counts")}
            rows.append([fmt_t(r.get("t", 0)), E(r["type"]), f"<code>{E(json.dumps(rest)[:180])}</code>"])
        out.append(f"<details><summary>{len(beats)} director beats (mission time)</summary>{table(['mission t', 'record', 'fields'], rows)}</details>")
        foot = next((r for r in recs if r.get("type") == "footer"), None)
        if foot:
            out.append(f"<p class=muted>footer: <code>{E(json.dumps({k: v for k, v in foot.items() if k in ('duration', 'cycles', 'phase_secs', 'frame_ms_mean', 'frame_ms_max', 'player_deaths')}))}</code></p>")

    # stuck
    stuck = [p for _, p in ev if p.get("type") == "stuck_visible"]
    out.append(f"<h3>Monsters stuck in sight ({len(stuck)})</h3>")
    if stuck:
        out.append(
            table(
                ["time", "class", "director", "stuck s", "in view", "ranged", "nearest player", "AI state", "where"],
                [[fmt_t(p["t"]), E(p.get("class", "")), p.get("director", 0), p.get("stuck", 0), p.get("fov", 0), p.get("ranged", 0), p.get("nearest", 0), E(p.get("think", "")), E(str(p.get("o", "")))] for p in stuck],
                num=(3, 6),
            )
        )

    # network
    ovf = [p for _, p in ev if p.get("type") == "queue_overflow"]
    disc = [p for _, p in ev if p.get("type") == "queue_discard"]
    slow = [p for _, p in ev if p.get("type") == "slow_frame"]
    out.append(f"<h3>Movement queue and frames</h3><p>{len(ovf)} queue overflows, {sum(p.get('commands', 0) for p in disc)} commands discarded quietly (results screen), {len(slow)} slow server frames.</p>")
    if ovf:
        out.append(table(["time", "player", "what", "server state", "queued", "queued ms", "frame ms"], [[fmt_t(p["t"]), E(p.get("name", "")), E(p.get("what", "")), E(p.get("state", "")), p.get("queued"), p.get("queued_ms"), p.get("frame_ms")] for p in ovf[:50]], num=(4, 5, 6)))
    if slow:
        out.append(table(["time", "ms", "clients", "physics", "finish", "send", "state"], [[fmt_t(p["t"]), p.get("ms"), p.get("clients"), p.get("physics"), p.get("finish"), p.get("send"), E(p.get("state", ""))] for p in sorted(slow, key=lambda p: -p.get("ms", 0))[:20]], num=(1, 2, 3, 4, 5)))
    if perf:
        out.append("<h3>Server frame time (ms, per second: mean and worst)</h3>")
        out.append(line_chart([("mean", "--s1", [(p["t"] - t0, p.get("mean", 0)) for _, p in perf]), ("worst", "--s2", [(p["t"] - t0, p.get("max", 0)) for _, p in perf])], xmax=t_end - t0, unit=""))
        tel = [p.get("tel_ms", 0) for _, p in perf]
        out.append(f"<p class=muted>telemetry's own share: mean {sum(tel) / len(tel):.3f} ms a frame, worst second {max(p.get('tel_max', 0) for _, p in perf):.2f} ms.</p>")

    # clients over this map's wall clock
    for cf in clients:
        cp = [(t, p) for t, p in cf.messages("/client/perf") if lo - 2e9 <= t <= hi + 2e9]
        ca = [(t, p) for t, p in cf.messages("/client/audio") if lo - 2e9 <= t <= hi + 2e9]
        if not cp:
            continue
        cname = cf.path.stem.replace("client-", "")
        out.append(f"<h3>Client {E(cname)}: frame time, ping and network (wall seconds from map start)</h3>")
        out.append(line_chart([("frame worst ms", "--s2", [((t - lo) / 1e9, p.get("max", 0)) for t, p in cp]), ("ping ms", "--s1", [((t - lo) / 1e9, max(0, p.get("ping", 0))) for t, p in cp]), ("longest message gap ms", "--s7", [((t - lo) / 1e9, p.get("msg_gap_max", 0)) for t, p in cp])]))
        drops = sum(p.get("dropped", 0) for _, p in cp)
        resent = sum(p.get("resent", 0) for _, p in cp)
        hitches = [p for t, p in cf.messages("/client/events") if p.get("type") == "hitch" and lo - 2e9 <= t <= hi + 2e9]
        adrop = sum(p.get("dropped_frames", 0) + p.get("self_dropped", 0) for _, p in ca)
        aunder = sum(p.get("underrun_frames", 0) for _, p in ca)
        steam = any(p.get("steam") for _, p in ca)
        out.append(f"<p>{drops} datagrams dropped, {resent} resent, {len(hitches)} client hitches; audio: " + (f"{adrop} ring frames dropped, {aunder} underrun frames" if steam else "Steam Audio not active") + ".</p>")

    # bookmarks
    marks = [p for _, p in ev if p.get("type") == "bookmark"]
    out.append(f"<h3>Bookmarks ({len(marks)})</h3>")
    for p in marks:
        still = stills.get((sf.path.stem, p.get("id")))
        img = f'<img src="{E(still)}" alt="still at bookmark {p.get("id")}">' if still else '<span class=muted>(no still)</span>'
        out.append(f'<div class="mark">{img}<div><b>#{p.get("id")}</b> {fmt_t(p["t"])} by {E(p.get("name", "console"))}<br>{E(p.get("note", "")) or "<span class=muted>no note</span>"}<br><span class=muted>at {E(str(p.get("o", "")))}, health {p.get("health", "")}, {E(p.get("state", ""))}</span></div></div>')
    return "".join(out)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("session", type=Path)
    ap.add_argument("-o", "--out", type=Path)
    ap.add_argument("--stills", action="store_true", help="first capture stills at bookmarks from the client demos (stills.py; needs the GPU)")
    args = ap.parse_args(argv)
    out = args.out or (args.session / "out")
    out.mkdir(parents=True, exist_ok=True)
    servers, clients = sessionlib.session_files(args.session)
    sfs = [sessionlib.read_mcap(p) for p in servers]
    cfs = [sessionlib.read_mcap(p) for p in clients]
    stills = {}
    if args.stills:
        import stills as stills_mod

        stills = stills_mod.capture(args.session, sfs, cfs, out)
    elif (out / "stills" / "index.json").exists():
        stills = {(k.split("#")[0], int(k.split("#")[1])): v for k, v in json.loads((out / "stills" / "index.json").read_text()).items()}
    title = f"Session {args.session.name}"
    body = [f'<div class="viz-root"><h1>{E(title)}</h1>']
    total = sum(f.size for f in sfs + cfs)
    body.append(f"<p class=muted>{len(sfs)} server maps, {len(cfs)} client files, {total / 1e6:.1f} MB of MCAP. Times are game clock m:ss unless said. Made by tools/session/report.py.</p>")
    if sfs:
        body.append("<p>" + " · ".join(f'<a href="#{E(f.path.stem)}">{E(f.metadata.get("session", {}).get("map", f.path.stem))}</a>' for f in sfs) + "</p>")
    for cf in cfs:
        evs = [p for _, p in cf.messages("/client/events")]
        loads = [p.get("map") for p in evs if p.get("type") == "map_load"]
        body.append(f"<p class=muted>client <code>{E(cf.path.name)}</code>: maps {E(' → '.join(map(str, loads)))}; {sum(1 for p in evs if p.get('type') == 'bookmark')} bookmarks; {'closed' if cf.complete else 'not closed'}.</p>")
    for sf in sfs:
        body.append(server_section(sf, cfs, stills))
    body.append("</div>")
    page = f"<!DOCTYPE html><html lang=en><head><meta charset=utf-8><meta name=viewport content='width=device-width'><title>{E(title)}</title><style>{CSS}</style></head><body>{''.join(body)}</body></html>"
    (out / "index.html").write_text(page)
    print(out / "index.html")
    return 0


if __name__ == "__main__":
    sys.exit(main())
