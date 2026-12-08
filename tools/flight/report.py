#!/usr/bin/env python3
"""Builds one page from tasting-flight result files.

    python3 -I tools/flight/report.py FILE.jsonl [MORE.jsonl ...] -o OUTDIR [--clips [--wait SECONDS]] [--title TEXT]

Writes OUTDIR/index.html: for each pair the question, what variants A and B were (the manifest lines
that differ), every player's vote resolved to a variant plus tag, a tally, the numbers summary.py
computes for each variant, and for every bookmark its pictures. A coop file (several players, played
together on one server) is shown as one flight per player: each player has a row in the vote table
and their own columns of numbers (their damage, deaths, digs and bookmarks; the fights are shared). Self-contained: images and clips are
sibling files under OUTDIR/clips/ linked relatively, there is no script and no network resource.

The pictures come from clips.py, which replays each bookmarked fight's demo headless in the engine.
Without --clips the page shows whatever OUTDIR/clips/index.json already holds, and says where a
bookmark has no picture yet. --clips runs clips.py first (it needs the engine built in build-drg and
no other vkquake running; --wait SECONDS waits for one to finish).

Standard library only."""
import argparse
import html
import importlib.util
import json
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def load_summary():
    spec = importlib.util.spec_from_file_location("flight_summary", HERE / "summary.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


SUM = load_summary()
E = html.escape

VARIANT_WORD = {"a": "A", "b": "B", "same": "no difference"}
RAW_WORD = {"1": "1 (first fight)", "2": "2 (second fight)", "same": "3 (no difference)"}
VIA_WORD = {"key": "number key", "cmd": "console command", "target": "shot a target"}


def slug(text):
    return re.sub(r"[^A-Za-z0-9_-]", "-", text)


class Flight:
    """One player's flight out of one result file (a solo file is one Flight; a coop file has one per player)."""

    def __init__(self, path, number, label=None, pid=None, name=None, shared=None):
        self.path = Path(path)
        self.label = label or f"P{number}"
        self.shared = shared  # all records of the file, for what the players did together
        recs, self.bad = SUM.load(path)
        if shared is None:
            self.shared = recs
        if pid is None:
            self.recs = recs
        else:
            self.recs = SUM.player_view(recs, pid, name)
        self.pid, self.name = pid, name
        self.header = next((r for r in self.recs if r.get("type") == "header"), None)
        self.footer = next((r for r in self.recs if r.get("type") == "footer"), None)
        self.pairs = {p["id"]: p for p in (self.header or {}).get("pairs", [])}
        self.marks = []  # keyed like clips.py's: the mark's place among all marks of the file
        for r in self.recs:
            if r.get("type") == "mark":
                self.marks.append((f"{self.path.stem}-m{r.get('_ord', len(self.marks))}", r))
        self.joined_cells = {}
        for r in self.shared:
            if r.get("type") == "cell_start":
                self.joined_cells[(r["pair"], r["variant"])] = r.get("players")
        self.left = any(r.get("type") == "player_leave" and r.get("pid") == pid for r in self.shared) if pid is not None else False

    def of(self, kind, pair):
        return next((r for r in self.recs if r.get("type") == kind and r.get("pair") == pair), None)

    def took_part(self, pair):
        """Did this player take part in the second fight of the pair (the one they vote after)? None when the file does not say."""
        players = [pl for (pr, v), pl in self.joined_cells.items() if pr == pair and pl is not None]
        if not players or self.pid is None:
            return None
        return all(self.pid in pl for pl in players)

    def vote_close(self, pair):
        return next((r for r in self.shared if r.get("type") == "vote_close" and r.get("pair") == pair), None)


# --------------------------------------------------------------------------------------------
# What A and B were
# --------------------------------------------------------------------------------------------

def variant_lines(flights, pid):
    """(lines only A ran, lines only B ran, lines both ran, shell and cap notes) from the first file that has the pair's cells."""
    for fl in flights:
        a = next((r for r in fl.recs if r.get("type") == "cell_start" and r["pair"] == pid and r["variant"] == "a"), None)
        b = next((r for r in fl.recs if r.get("type") == "cell_start" and r["pair"] == pid and r["variant"] == "b"), None)
        if a and b:
            ca, cb = a.get("commands", []), b.get("commands", [])
            only_a = [c for c in ca if c not in cb]
            only_b = [c for c in cb if c not in ca]
            both = [c for c in ca if c in cb]
            notes = []
            if a.get("shell") != b.get("shell"):
                notes.append(f"map: A {a.get('shell')}, B {b.get('shell')}")
            else:
                notes.append(f"map: {a.get('shell')}")
            if a.get("cap") != b.get("cap"):
                notes.append(f"time cap: A {a.get('cap')} s, B {b.get('cap')} s")
            else:
                notes.append(f"time cap: {a.get('cap')} s")
            if a.get("roster") != b.get("roster"):
                notes.append(f"monsters at the start: A {roster_text(a.get('roster'))}, B {roster_text(b.get('roster'))}")
            else:
                notes.append(f"monsters at the start: {roster_text(a.get('roster'))}")
            return only_a, only_b, both, notes
    return None


def roster_text(roster):
    if not roster:
        return "none"
    return ", ".join(f"{n} {k}" for k, n in roster.items())


# --------------------------------------------------------------------------------------------
# Votes
# --------------------------------------------------------------------------------------------

def vote_rows(flights, pid):
    rows = []
    for fl in flights:
        p = fl.pairs.get(pid)
        if not p:
            continue
        v, t = fl.of("vote", pid), fl.of("tag", pid)
        rows.append({"flight": fl, "pair": pid, "first": p.get("first"), "vote": v, "tag": t["word"] if t else None, "variant": v["variant"] if v else None})
    return rows


def order_analysis(rows):
    """Do the votes follow the variant (A or B) or the order the fights were met in?"""
    decisive = [r for r in rows if r["variant"] in ("a", "b")]
    if len(rows) < 2:
        return None
    n = len(decisive)
    if n == 0:
        return "No player picked a variant, so there is nothing to follow."
    var = {"a": 0, "b": 0}
    pos = {"first": 0, "second": 0}
    for r in decisive:
        var[r["variant"]] += 1
        pos["first" if r["variant"] == r["first"] else "second"] += 1
    counts = f"By variant: A {var['a']}, B {var['b']}. By position: first fight {pos['first']}, second fight {pos['second']}."
    firsts = {r["first"] for r in decisive}
    k_var, k_pos = max(var.values()), max(pos.values())
    if n < 2:
        return f"Only one decisive vote. {counts}"
    if len(firsts) == 1:
        return f"Every decisive player met the fights in the same order (first fight was {next(iter(firsts)).upper()}), so order cannot be told from variant. {counts}"
    if k_var == n and k_pos < n:
        return f"The votes follow the variant: all {n} decisive votes picked the same variant although the order differed. {counts}"
    if k_pos == n and k_var < n:
        return f"The votes follow the order, not the variant: all {n} decisive votes picked the same position while the variants swapped places. {counts}"
    return f"The votes follow neither cleanly. {counts}"


def verdict(rows):
    tally = {"a": 0, "b": 0, "same": 0, None: 0}
    for r in rows:
        tally[r["variant"]] += 1
    if not rows or all(r["variant"] is None for r in rows):
        text = "No vote recorded."
    elif tally["a"] > tally["b"]:
        text = f"A won ({tally['a']} of {len(rows)} votes)"
    elif tally["b"] > tally["a"]:
        text = f"B won ({tally['b']} of {len(rows)} votes)"
    elif tally["a"] == tally["b"] == 0:
        text = "No difference (everyone said so)" if len(rows) > 1 else "No difference"
    else:
        text = f"A and B tied ({tally['a']} each)"
    if tally["a"] != tally["b"] and tally["same"]:
        text += f", {tally['same']} saw no difference"
    return tally, text


# --------------------------------------------------------------------------------------------
# HTML pieces
# --------------------------------------------------------------------------------------------

CSS = """
:root{--bg:#fbfaf8;--fg:#1d1d1f;--mute:#6b6b70;--line:#d9d6d0;--card:#fff;--a:#1f5fbf;--b:#b24a00;--good:#1d7a3a;--bad:#b3261e;--warn:#8a6200;--soft:#f1efeb}
@media (prefers-color-scheme:dark){:root:not([data-theme="light"]){--bg:#17171a;--fg:#e8e6e1;--mute:#9a9aa0;--line:#34343a;--card:#202025;--a:#7fb0ff;--b:#ff9f5a;--good:#6fd08c;--bad:#ff8a80;--warn:#e0b04c;--soft:#26262b}}
:root[data-theme="dark"]{--bg:#17171a;--fg:#e8e6e1;--mute:#9a9aa0;--line:#34343a;--card:#202025;--a:#7fb0ff;--b:#ff9f5a;--good:#6fd08c;--bad:#ff8a80;--warn:#e0b04c;--soft:#26262b}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);font:16px/1.5 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif}
main{max-width:1100px;margin:0 auto;padding:24px 16px 64px}
h1{font-size:1.6rem;margin:0 0 4px}h2{font-size:1.25rem;margin:0 0 6px}h3{font-size:1rem;margin:20px 0 6px}
p{margin:6px 0}.mute{color:var(--mute)}.small{font-size:.88rem}
section.pair{background:var(--card);border:1px solid var(--line);border-radius:8px;padding:16px;margin:24px 0}
table{border-collapse:collapse;width:100%;margin:8px 0;font-size:.93rem}
th,td{border:1px solid var(--line);padding:5px 8px;text-align:left;vertical-align:top}
th{background:var(--soft);font-weight:600}
td.num{font-variant-numeric:tabular-nums}
.scroll{overflow-x:auto}
.a{color:var(--a);font-weight:600}.b{color:var(--b);font-weight:600}
.good{color:var(--good)}.bad{color:var(--bad)}.warn{color:var(--warn)}
code{font:.88rem ui-monospace,Menlo,Consolas,monospace;background:var(--soft);padding:1px 5px;border-radius:4px;word-break:break-word}
.verdict{font-size:1.05rem;margin:6px 0 2px}
.defs{display:grid;grid-template-columns:auto 1fr;gap:4px 12px;margin:8px 0}
.mark{border-top:1px solid var(--line);margin-top:16px;padding-top:12px}
.mark img.still{max-width:100%;height:auto;border:1px solid var(--line);border-radius:6px;display:block}
.mark video{max-width:100%;width:640px;border-radius:6px;display:block;margin:8px 0}
.strip{display:flex;flex-wrap:wrap;gap:6px;margin:8px 0;padding:0;list-style:none}
.strip li{width:136px;font-size:.78rem;color:var(--mute);text-align:center}
.strip img{width:136px;height:auto;display:block;border:2px solid transparent;border-radius:4px}
.strip li.at img{border-color:var(--bad)}.strip li.at{color:var(--fg);font-weight:600}
.note{border-left:4px solid var(--warn);background:var(--soft);padding:6px 10px;margin:8px 0;border-radius:0 6px 6px 0}
nav ul{margin:6px 0;padding-left:20px}
a{color:var(--a)}
@media (max-width:640px){th,td{padding:4px 5px}.strip li,.strip img{width:104px}}
"""


def td(text, cls=""):
    return f"<td{' class=' + cls if cls else ''}>{text}</td>"


def fmt_s(x, digits=0):
    return "-" if x is None else f"{x:.{digits}f} s"


def variant_span(v):
    return f'<span class="{v}">{VARIANT_WORD.get(v, v)}</span>' if v in ("a", "b") else E(VARIANT_WORD.get(v, "-"))


def numbers_table(flights, pid):
    cols = []
    for fl in flights:
        if pid in fl.pairs:
            for v in ("a", "b"):
                cols.append((fl, v, SUM.cell_numbers(fl.recs, pid, v)))
    if not cols:
        return ""
    multi = len(flights) > 1
    head1 = "<tr><th rowspan=2>Per fight</th>"
    head2 = "<tr>"
    for fl in flights:
        if pid in fl.pairs:
            head1 += f"<th colspan=2>{E(fl.label)}</th>"
            head2 += f'<th class="a">A</th><th class="b">B</th>'
    head1 += "</tr>"
    head2 += "</tr>"
    if not multi:
        head1 = "<tr><th></th><th>A</th><th>B</th></tr>"
        head2 = ""

    def row(name, fn):
        cells = ""
        for fl, v, n in cols:
            cells += td(fn(n) if n else '<span class="mute">no data</span>', "num")
        return f"<tr><th>{name}</th>{cells}</tr>"

    def ended(n):
        cls = "bad" if n["reason"] == "death" else "warn" if n["reason"] in ("cap", "stopped", "skip") else ""
        return f'<span class="{cls}">{E(n["reason"])}</span>'

    def dmg(n):
        parts = ", ".join(f"{E(k)} {int(x)}" for k, x in n["damage_by"]) or "none"
        return f"{int(n['dmg_total'])} <span class=\"mute small\">({parts})</span>"

    rows = [
        row("Ended by", ended),
        row("Length", lambda n: fmt_s(n["duration"])),
        row("Monsters down", lambda n: f"{n['kills']} of {n['total']}"),
        row("Damage taken", dmg),
        row("Monster life under fire (median)", lambda n: f"{n['life_median']:.1f} s <span class=\"mute small\">(n={n['life_n']})</span>" if n["life_n"] else "n/a"),
        row("Monsters stuck (total)", lambda n: fmt_s(n["stuck"], 1)),
        *([row("Player died", lambda n: ("at " + fmt_s(n["death_t"])) if n.get("died") else "no" + (" (left during the fight)" if n.get("left") else "")),
           row("Digs (to the nearest player)", lambda n: str(n.get("digs") or 0))]
          if any(fl.pid is not None for fl, _, _ in cols) else []),
        row("Load time", lambda n: fmt_s(n["load_s"], 1)),
        row("Bookmarks", lambda n: ", ".join(f"{E(m['kind'])} at {m['t']:.1f} s" for m in n["marks"]) or "none"),
    ]
    return f'<div class="scroll"><table>{head1}{head2}{"".join(rows)}</table></div>'


def no_vote_reason(fl, pair):
    """Why a player has no vote for a pair: they were not there, they left, or the vote closed on its timeout without them."""
    if fl.took_part(pair) is False:
        return "did not take part in these fights (joined later)"
    close = fl.vote_close(pair)
    if fl.pid is not None and close and fl.pid in close.get("missing", []):
        return f"no vote: the vote closed by {close['reason']} after {close['seconds']} s without this player's answer"
    if fl.left:
        return "no vote recorded (left the flight)"
    return "no vote recorded"


def vote_table(flights, pid, rows, only_a, only_b):
    if not rows:
        return ""
    desc = {"a": " ".join(only_a), "b": " ".join(only_b)}
    out = "<table><tr><th>Player</th><th>Fights met as</th><th>Answered</th><th>Chose</th><th>Cast by</th><th>Took</th><th>Tag</th></tr>"
    for r in rows:
        fl, v = r["flight"], r["vote"]
        first = r["first"]
        order = f"{first.upper()} then {'B' if first == 'a' else 'A'}"
        if v:
            chose = variant_span(v["variant"])
            if v["variant"] in ("a", "b") and desc[v["variant"]]:
                chose += f' <span class="mute small">{E(desc[v["variant"]])}</span>'
            out += (f"<tr><td>{E(fl.label)} <span class=\"mute small\">{E(str(fl.header.get('player', '')))}</span></td>{td(order)}{td(E(RAW_WORD.get(v['raw'], v['raw'])))}"
                    f"{td(chose)}{td(E(VIA_WORD.get(v.get('via'), v.get('via') or 'not recorded')))}{td(E(str(v.get('seconds', '-'))) + ' s', 'num')}{td(E(r['tag'] or '-'))}</tr>")
        else:
            out += f"<tr><td>{E(fl.label)}</td>{td(order)}<td colspan=5 class=\"mute\">{E(no_vote_reason(fl, r['pair']))}</td></tr>"
    return out + "</table>"


def mark_card(fl, key, mark, clips, flights_by_pair):
    pid = mark["pair"]
    v = mark["variant"]
    out = f'<div class="mark" id="{E(slug(key))}"><h3>Bookmark: {E(mark["kind"])} at {mark["t"]:.1f} s into fight {variant_span(v)} '
    out += f'<span class="mute small">({E(fl.label)}, {E(str(fl.header.get("player", "")))})</span></h3>'
    hit = f'last hit by {E(str(mark["last_attacker"]))} {mark["last_hit_ago"]:.1f} s earlier' if mark.get("last_attacker") else "not hit before this"
    pos = ", ".join(str(round(x)) for x in mark["pos"])
    out += f'<p class="small mute">At position ({pos}), health {int(mark["health"])}, {hit}.</p>'
    e = clips.get(key)
    if not e:
        out += '<p class="note">No picture yet for this bookmark. Run the report with <code>--clips</code> (or <code>tools/flight/clips.py</code>) on a machine with the engine built.</p>'
    elif e["status"] in ("no_demo", "failed"):
        out += f'<p class="note">No picture: {E(e.get("note", e["status"]))}.</p>'
    else:
        if e["status"] == "check":
            out += f'<p class="note">Check this one: {E(e.get("note", "the capture did not verify"))}.</p>'
        err = e.get("position_error")
        out += (f'<p class="small mute">Replay check: the demo\'s view position at the captured moment is {err} units from the bookmark\'s position '
                f'({"matches" if e.get("position_ok") else "does not match"}).</p>')
        out += f'<a href="{E(e["still"])}"><img class="still" loading="lazy" src="{E(e["still"])}" alt="The moment of the bookmark"></a>'
        if e.get("video"):
            out += f'<video controls preload="none" loop muted playsinline poster="{E(e["still"])}" src="{E(e["video"])}"></video>'
        ff = e.get("frame_files") or []
        offs = e.get("offsets") or []
        items = ""
        for k, f in enumerate(ff):
            if not f:
                continue
            o = offs[k] if k < len(offs) else 0
            at = " class=at" if o == 0 else ""
            cap = "bookmark" if o == 0 else f"{o:+.1f} s"
            items += f'<li{at}><a href="{E(f)}"><img loading="lazy" src="{E(f)}" alt="frame {cap}"></a>{cap}</li>'
        if items:
            out += f'<ul class="strip">{items}</ul>'
    return out + "</div>"


def pair_section(flights, pid, clips):
    first_with = next((fl for fl in flights if pid in fl.pairs), None)
    question = first_with.pairs[pid]["question"]
    rows = vote_rows(flights, pid)
    tally, vtext = verdict(rows)
    vl = variant_lines(flights, pid)
    out = f'<section class="pair" id="pair-{E(slug(pid))}"><h2>{E(pid)}</h2><p>{E(question)}</p>'
    out += f'<p class="verdict"><strong>{E(vtext)}</strong> <span class="mute small">(A {tally["a"]}, B {tally["b"]}, no difference {tally["same"]}'
    out += f', no vote {tally[None]})</span></p>' if tally[None] else ")</span></p>"
    oa = order_analysis(rows)
    if oa:
        out += f'<p class="small">{E(oa)}</p>'
    only_a, only_b = [], []
    if vl:
        only_a, only_b, both, notes = vl
        out += '<h3>What A and B were</h3><div class="defs">'
        out += f'<span class="a">A</span><span>{" ".join("<code>" + E(c) + "</code>" for c in only_a) or "<span class=mute>no command of its own (it differs by map or in the same commands)</span>"}</span>'
        out += f'<span class="b">B</span><span>{" ".join("<code>" + E(c) + "</code>" for c in only_b) or "<span class=mute>no command of its own (it differs by map or in the same commands)</span>"}</span>'
        out += f'<span class="mute">both</span><span class="small">{" ".join("<code>" + E(c) + "</code>" for c in both) or "none"}</span>'
        out += f'<span class="mute">also</span><span class="small">{E("; ".join(notes))}</span></div>'
    out += "<h3>Votes</h3>" + vote_table(flights, pid, rows, only_a, only_b)
    out += "<h3>Numbers</h3>" + numbers_table(flights, pid)
    marks = [(fl, k, m) for fl in flights for k, m in fl.marks if m["pair"] == pid]
    if marks:
        out += "<h3>Bookmarks</h3>"
        for fl, k, m in marks:
            out += mark_card(fl, k, m, clips, None)
    return out + "</section>", tally, vtext, len(marks)


def build(flights, clips, title):
    pids = []
    for fl in flights:
        for pid in fl.pairs:
            if pid not in pids:
                pids.append(pid)
    sections, summary = [], []
    for pid in pids:
        s, tally, vtext, nmarks = pair_section(flights, pid, clips)
        sections.append(s)
        q = next(fl.pairs[pid]["question"] for fl in flights if pid in fl.pairs)
        summary.append((pid, q, tally, vtext, nmarks))
    out = [f'<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>{E(title)}</title><style>{CSS}</style></head><body><main>']
    out.append(f"<h1>{E(title)}</h1>")
    out.append('<p class="mute">Which variant won each pair, how the votes were cast, the numbers behind them, and a picture for every bookmark. A and B are the manifest\'s two variants; players never saw which was which.</p>')
    if any(fl.pid is not None for fl in flights):
        out.append('<p class="note">A coop flight: the players were on one server and played the same fights in the same order, and each voted privately. '
                   'How long a fight lasted, how it ended and what the monsters did are the same in every column; damage taken, deaths, digs, bookmarks and votes are each player\'s own. '
                   'The engine does not record who dug, so a dig counts for the nearest player.</p>')
    out.append('<div class="scroll"><table><tr><th>File</th><th>Player</th><th>Flight</th><th>Date</th><th>Seed</th><th>State</th></tr>')
    for fl in flights:
        h = fl.header or {}
        done = fl.footer and fl.footer.get("completed")
        state = "completed" if done else '<span class="warn">not completed' + (f" ({E(str(fl.footer.get('note')))})" if fl.footer and fl.footer.get("note") else "") + "</span>"
        out.append(f"<tr><td>{E(fl.label)} <span class=\"mute small\">{E(fl.path.name)}</span></td><td>{E(str(h.get('player', '')))}</td><td>{E(str(h.get('flight', '')))}</td>"
                   f"<td>{E(str(h.get('date', '')))}</td><td>{E(str(h.get('seed', '')))}</td><td>{state}</td></tr>")
    out.append("</table></div>")
    out.append('<h3>Verdicts</h3><div class="scroll"><table><tr><th>Pair</th><th>Question</th><th>Result</th><th>Bookmarks</th></tr>')
    for pid, q, tally, vtext, nmarks in summary:
        out.append(f'<tr><td><a href="#pair-{E(slug(pid))}">{E(pid)}</a></td><td>{E(q)}</td><td>{E(vtext)}</td><td class="num">{nmarks or "-"}</td></tr>')
    out.append("</table></div>")
    out.extend(sections)
    out.append('<p class="mute small">Four players is a small sample: a pair is keep, drop or tune evidence only when the votes are close to unanimous and the numbers agree. '
               'Numbers can show an enemy is broken (stuck, never arrived) but not that a fight is fun. The raw result files are the record.</p>')
    out.append("</main></body></html>")
    return "".join(out)


def main(argv):
    ap = argparse.ArgumentParser(description="Builds one HTML page from tasting-flight result files.")
    ap.add_argument("files", nargs="+")
    ap.add_argument("-o", "--outdir", required=True)
    ap.add_argument("--title", default=None)
    ap.add_argument("--clips", action="store_true", help="capture the bookmark pictures first (tools/flight/clips.py)")
    ap.add_argument("--wait", type=int, default=0, help="with --clips: wait up to this many seconds for another vkquake to end")
    ap.add_argument("--redo", action="store_true", help="with --clips: capture again even where files exist")
    args = ap.parse_args(argv)
    out = Path(args.outdir)
    out.mkdir(parents=True, exist_ok=True)
    if args.clips:
        cmd = [sys.executable, "-I", str(HERE / "clips.py"), *args.files, "-o", str(out), "--wait", str(args.wait)] + (["--redo"] if args.redo else [])
        r = subprocess.run(cmd)
        if r.returncode:
            print("report: clips.py reported problems (see above); the page says which bookmarks have no picture", file=sys.stderr)
    flights = []
    for p in args.files:
        recs, _ = SUM.load(p)
        players = SUM.players_of(recs)
        if len(players) < 2 or not any(r.get("type") == "player_join" for r in recs):
            flights.append(Flight(p, len(flights) + 1))
            continue
        names = [n for _, n in players]
        for pid, name in players:
            label = name if names.count(name) == 1 and name else f"{name or 'player'} #{pid}"
            flights.append(Flight(p, len(flights) + 1, label=label, pid=pid, name=name))
    bad = [f.path for f in flights if not f.header]
    if bad:
        print(f"report: not a flight file (no header): {', '.join(map(str, bad))}", file=sys.stderr)
        return 2
    try:
        clips = json.loads((out / "clips" / "index.json").read_text())
    except (OSError, ValueError):
        clips = {}
    names = sorted({str(f.header.get("flight", "flight")) for f in flights})
    title = args.title or f"Tasting flight: {', '.join(names)}"
    (out / "index.html").write_text(build(flights, clips, title), encoding="utf-8")
    nm = sum(len(f.marks) for f in flights)
    shown = sum(1 for f in flights for k, _ in f.marks if clips.get(k, {}).get("still"))
    print(f"report: wrote {out / 'index.html'} ({len(flights)} files, {nm} bookmarks, {shown} with pictures)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
