#!/usr/bin/env python3
"""Captures what the player saw at each bookmark of tasting-flight result files.

    python3 -I tools/flight/clips.py FILE.jsonl [MORE.jsonl ...] -o OUTDIR
        [--basedir DIR] [--frames 13] [--before 5] [--after 1] [--wait SECONDS] [--redo] [--no-video]

For every `mark` record this replays that fight's demo (`cell_end.demo`, the `.dem` files beside the
JSONL) in the engine, headless on the real GPU through tests/run-headless.sh, and saves N frames from
`--before` seconds before the mark to `--after` seconds after it, with the frame at the mark itself
among them. Frames, a still, a small webm (when ffmpeg is available, else not) and one record per mark
go under OUTDIR/clips/; report.py shows them next to the pair. A mark whose demo is missing is
recorded as such, never an error.

Demo time against the mark's `t` (seconds since the fight started): the file does not store the
server clock at the fight's start, so each demo is replayed once first to trace the player's position
over the demo clock, and the clock offset is found by matching that trace to the positions the engine
logged (the once-a-second `pos` list of cell_end, and the mark's own `pos`). The frame at the mark is
taken where the replayed position is nearest the mark's `pos`, and the record keeps how close that was.
The whole thing is skipped for any mark that already has its files, unless --redo.

The engine is the one in build-drg (nix develop -c ninja -C build-drg). If a vkquake process is
already running the owner may be playing: with --wait N this waits for it (polling once a minute, up to
N seconds), without it stops. Standard library only; ffmpeg is optional (PATH, or nix shell
nixpkgs#ffmpeg)."""
import argparse
import bisect
import json
import math
import os
import re
import shutil
import statistics
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
RUN_HEADLESS = REPO / "tests" / "run-headless.sh"
POS_TOLERANCE = 64.0  # units between the replayed view position and the mark's pos
SAFE_NAME = re.compile(r"^[A-Za-z0-9_.-]+$")


# --------------------------------------------------------------------------------------------
# Reading the result files
# --------------------------------------------------------------------------------------------

def load_jsonl(path):
    recs = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line.strip():
                try:
                    recs.append(json.loads(line))
                except ValueError:
                    pass
    return recs


def mark_key(path, ordinal):
    return f"{Path(path).stem}-m{ordinal}"


def collect_marks(files):
    """One entry per mark of every file: where its demo is, or why there is none."""
    items = []
    for path in files:
        recs = load_jsonl(path)
        hdr = next((r for r in recs if r.get("type") == "header"), {})
        gamedir = hdr.get("gamedir") or "id1"
        ordinal = 0
        for r in recs:
            if r.get("type") != "mark":
                continue
            ce = next((c for c in recs if c.get("type") == "cell_end" and c.get("pair") == r["pair"] and c.get("variant") == r["variant"]), None)
            # schema 2 keeps each player's once-a-second positions in their player_end, not in the cell_end
            pe = next((c for c in recs if c.get("type") == "player_end" and c.get("pair") == r["pair"] and c.get("variant") == r["variant"] and c.get("pid") == r.get("pid")), None)
            if ce and pe:
                ce = dict(ce, pos=pe.get("pos"), player_health=pe.get("player_health"))
            item = {"key": mark_key(path, ordinal), "file": str(path), "gamedir": gamedir, "mark": r, "cell_end": ce, "demo": None, "missing": None}
            ordinal += 1
            demo = ce.get("demo") if ce else None
            if not ce:
                item["missing"] = "the fight has no cell_end record (the flight was cut off)"
            elif not demo:
                item["missing"] = "no demo was recorded for this fight (flight_demos was 0)"
            else:
                dem = Path(path).resolve().parent / (Path(demo).name + ".dem")
                if not SAFE_NAME.match(dem.stem):
                    item["missing"] = "the demo name has unexpected characters"
                elif not dem.is_file():
                    item["missing"] = f"the demo file {dem.name} is not beside the result file"
                else:
                    item["demo"] = dem
            items.append(item)
    return items


def basedir_for(item, given):
    if given:
        return Path(given).resolve()
    dem = item["demo"]
    # <base>/<gamedir>/flight/<demo>.dem
    guess = dem.parent.parent.parent
    if (guess / item["gamedir"]).is_dir():
        return guess
    return REPO / "run"


# --------------------------------------------------------------------------------------------
# The engine
# --------------------------------------------------------------------------------------------

def engine_pids():
    pids = []
    for p in Path("/proc").iterdir():
        if p.name.isdigit():
            try:
                if (p / "comm").read_text().strip() == "vkquake":
                    pids.append(int(p.name))
            except OSError:
                pass
    return pids


def wait_for_engine(wait):
    """True when no other vkquake is running (waiting up to `wait` seconds, polling once a minute)."""
    deadline = time.time() + wait
    while engine_pids():
        if time.time() >= deadline:
            return False
        print(f"clips: a vkquake process is running (pids {engine_pids()}); waiting", file=sys.stderr)
        time.sleep(min(60, max(1, deadline - time.time())))
    return True


GDB_HEAD = """set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 300
continue
"""


def trace_script(demos):
    s = GDB_HEAD
    for idx, name in demos:
        s += f"""condition 1
printf "@@DEMO {idx} begin\\n"
call (void)Cbuf_AddText("host_framerate 0.05; playdemo flight/{name}\\n")
condition 1
set $wait = 0
while !cls.demoplayback && $wait < 3000
continue
set $wait = $wait + 1
end
while cls.demoplayback
if cls.signon == 4 && cl.entities
printf "@@T %f %f %f %f\\n", cl.mtime[0], cl.entities[cl.viewentity].origin[0], cl.entities[cl.viewentity].origin[1], cl.entities[cl.viewentity].origin[2]
end
continue
end
printf "@@DEMO {idx} end\\n"
condition 1
"""
    s += 'call (void)Cbuf_AddText("quit\\n")\nignore 1 10\ncontinue\n'
    return s


def capture_script(plans):
    """plans: [(idx, name, [(time, sample_id)...])] with times ascending."""
    s = GDB_HEAD
    for idx, name, samples in plans:
        s += f"""condition 1
printf "@@DEMO {idx} begin\\n"
call (void)Cbuf_AddText("host_framerate 0.1; playdemo flight/{name}\\n")
condition 1
set $wait = 0
while !cls.demoplayback && $wait < 3000
continue
set $wait = $wait + 1
end
"""
        prev = 0.0
        for t, sid in samples:
            if t - prev > 1.5:
                # run ahead fast, then slow down; the screenshot lands a frame or two after the stop, hence the 0.03
                s += f"""call (void)Cbuf_AddText("host_framerate 0.1\\n")
condition 1 !cls.demoplayback || cl.mtime[0] >= {t - 0.8:.3f}
continue
call (void)Cbuf_AddText("host_framerate 0.025\\n")
"""
            s += f"""condition 1 !cls.demoplayback || cl.mtime[0] >= {t - 0.03:.3f}
continue
if cls.demoplayback
printf "@@SHOT {idx} {sid} %f %f %f %f\\n", cl.mtime[0], cl.entities[cl.viewentity].origin[0], cl.entities[cl.viewentity].origin[1], cl.entities[cl.viewentity].origin[2]
call (void)Cbuf_AddText("screenshot png\\n")
end
"""
            prev = t
        s += f"""condition 1
ignore 1 6
continue
printf "@@DEMO {idx} end\\n"
"""
    s += 'call (void)Cbuf_AddText("quit\\n")\nignore 1 10\ncontinue\n'
    return s


def run_engine(script, basedir, gamedir, workdir, label, timeout=460):
    path = Path(workdir) / f"{label}.gdb"
    path.write_text(script)
    log = Path(workdir) / "drg-headless.log"
    env = dict(os.environ, DRG_LOG=str(log))  # not TMPDIR: the headless sway session does not start with it set
    if gamedir != "id1":
        env["DRG_ARGS"] = f"-game {gamedir}"
    if log.exists():
        log.unlink()
    try:
        subprocess.run(["bash", str(RUN_HEADLESS), str(path), str(basedir)], cwd=REPO, env=env, timeout=timeout, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except subprocess.TimeoutExpired:
        print(f"clips: the engine run '{label}' timed out", file=sys.stderr)
    text = log.read_text(errors="replace") if log.exists() else ""
    return text


NUM = r"(-?[0-9]+(?:\.[0-9]+)?(?:e[-+]?[0-9]+)?)"


def parse_trace(log):
    tracks, cur = {}, None
    for line in log.splitlines():
        m = re.search(r"@@DEMO (\d+) (begin|end)", line)
        if m:
            cur = int(m.group(1)) if m.group(2) == "begin" else None
            if cur is not None:
                tracks.setdefault(cur, [])
            continue
        m = re.search(r"@@T " + NUM + " " + NUM + " " + NUM + " " + NUM, line)
        if m and cur is not None:
            t, x, y, z = (float(g) for g in m.groups())
            tr = tracks[cur]
            if not tr or t > tr[-1][0]:
                tr.append((t, (x, y, z)))
    return tracks


def parse_shots(log):
    shots = []
    for line in log.splitlines():
        m = re.search(r"@@SHOT (\d+) (\d+) " + NUM + " " + NUM + " " + NUM + " " + NUM, line)
        if m:
            idx, sid = int(m.group(1)), int(m.group(2))
            t, x, y, z = (float(g) for g in m.groups()[2:])
            shots.append({"demo": idx, "sample": sid, "t": t, "pos": (x, y, z)})
    return shots


# --------------------------------------------------------------------------------------------
# Matching the demo clock to the mark
# --------------------------------------------------------------------------------------------

def dist(a, b):
    return math.sqrt(sum((a[i] - b[i]) ** 2 for i in range(3)))


class Track:
    def __init__(self, points):
        self.t = [p[0] for p in points]
        self.p = [p[1] for p in points]

    def at(self, t):
        i = bisect.bisect_left(self.t, t)
        if i <= 0:
            return self.p[0]
        if i >= len(self.t):
            return self.p[-1]
        t0, t1 = self.t[i - 1], self.t[i]
        f = 0.0 if t1 == t0 else (t - t0) / (t1 - t0)
        return tuple(self.p[i - 1][k] + (self.p[i][k] - self.p[i - 1][k]) * f for k in range(3))


# The fight starts a little over 3 s (the countdown) after the first server frame of the demo.
START_PRIOR = 3.4


def align(track, cell_pos, mark_t, mark_pos):
    """Returns (demo time of fight start, demo time of the mark, residual distance at the mark)."""
    tr = Track(track)
    first, last = tr.t[0], tr.t[-1]
    samples = [(k + 1.0, p, 1.0) for k, p in enumerate(cell_pos)] + [(mark_t, mark_pos, 3.0)]
    wsum = sum(w for _, _, w in samples)
    best, best_cost = None, 1e18
    c = first
    while c <= last:
        cost = sum(w * min(dist(tr.at(c + ts), p), 400.0) for ts, p, w in samples) / wsum + 5.0 * abs(c - (first + START_PRIOR))
        if cost < best_cost:
            best, best_cost = c, cost
        c += 0.05
    t0 = best
    # the mark's own position, within a second of where the clock offset says it is
    bt, bc = t0 + mark_t, 1e18
    T = t0 + mark_t - 1.0
    while T <= t0 + mark_t + 1.0:
        cost = dist(tr.at(T), mark_pos) + 15.0 * abs(T - (t0 + mark_t))
        if cost < bc:
            bt, bc = T, cost
        T += 0.01
    bt = min(max(bt, first), last - 0.05)
    return t0, bt, dist(tr.at(bt), mark_pos), best_cost


def offsets(n, before, after):
    """n offsets in seconds from -before to +after, one of them exactly 0."""
    n = max(1, n)
    if n == 1:
        return [0.0]
    step = (before + after) / (n - 1)
    offs = [-before + i * step for i in range(n)]
    nearest = min(range(n), key=lambda i: abs(offs[i]))
    offs[nearest] = 0.0
    return offs


# --------------------------------------------------------------------------------------------
# Images
# --------------------------------------------------------------------------------------------

def png_pixels(path):
    """(width, height, bytes per pixel, rows as bytearrays) of an 8-bit non-interlaced PNG."""
    data = Path(path).read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    pos, idat, w = 8, b"", None
    while pos < len(data):
        ln, typ = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if typ == b"IHDR":
            w, h, depth, ctype, _, _, interlace = struct.unpack(">IIBBBBB", body)
            if depth != 8 or interlace or ctype not in (0, 2, 4, 6):
                raise ValueError("unsupported PNG layout")
        elif typ == b"IDAT":
            idat += body
    bpp = {0: 1, 2: 3, 4: 2, 6: 4}[ctype]
    raw = zlib.decompress(idat)
    stride = w * bpp
    rows, prev = [], bytearray(stride)
    for y in range(h):
        base = y * (stride + 1)
        ft = raw[base]
        row = bytearray(raw[base + 1:base + 1 + stride])
        if ft == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 255
        elif ft == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 255
        elif ft == 3:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((left + prev[i]) >> 1)) & 255
        elif ft == 4:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                row[i] = (row[i] + pr) & 255
        rows.append(row)
        prev = row
    return w, h, bpp, rows


def image_stats(path):
    """Standard deviation of the luminance and the number of distinct coarse colours, from a sample."""
    w, h, bpp, rows = png_pixels(path)
    lum, colours = [], set()
    for y in range(0, h, 3):
        row = rows[y]
        for x in range(0, w, 3):
            i = x * bpp
            r, g, b = (row[i], row[i + 1], row[i + 2]) if bpp >= 3 else (row[i], row[i], row[i])
            lum.append(0.299 * r + 0.587 * g + 0.114 * b)
            colours.add((r >> 4, g >> 4, b >> 4))
    return {"width": w, "height": h, "stdev": round(statistics.pstdev(lum), 2), "mean": round(statistics.fmean(lum), 1), "colours": len(colours)}


def find_ffmpeg():
    exe = shutil.which("ffmpeg")
    if exe:
        return [exe]
    if shutil.which("nix"):
        try:
            if subprocess.run(["nix", "shell", "nixpkgs#ffmpeg", "-c", "ffmpeg", "-version"], capture_output=True, timeout=300).returncode == 0:
                return ["nix", "shell", "nixpkgs#ffmpeg", "-c", "ffmpeg"]
        except (OSError, subprocess.TimeoutExpired):
            pass
    return None


def ffmpeg_run(ff, args):
    r = subprocess.run(ff + ["-y", "-loglevel", "error"] + args, capture_output=True, text=True, timeout=600)
    return r.returncode == 0


# --------------------------------------------------------------------------------------------
# Main
# --------------------------------------------------------------------------------------------

def load_index(path):
    try:
        return json.loads(Path(path).read_text())
    except (OSError, ValueError):
        return {}


def mark_done(entry, out):
    return entry and entry.get("status") == "ok" and all((out / f).is_file() for f in [entry.get("still", "")] + entry.get("frames", []))


def main(argv):
    ap = argparse.ArgumentParser(description="Captures the moments players bookmarked in tasting-flight results.")
    ap.add_argument("files", nargs="+")
    ap.add_argument("-o", "--outdir", required=True)
    ap.add_argument("--basedir", help="the engine basedir (default: found from the demos, else the repo's run/)")
    ap.add_argument("--frames", type=int, default=13, help="frames per mark (default 13: every half second from 5 s before to 1 s after)")
    ap.add_argument("--before", type=float, default=5.0)
    ap.add_argument("--after", type=float, default=1.0)
    ap.add_argument("--wait", type=int, default=0, help="seconds to wait for another vkquake process to end (default: do not wait)")
    ap.add_argument("--redo", action="store_true", help="capture marks again even when their files exist")
    ap.add_argument("--no-video", action="store_true")
    ap.add_argument("--keep-png", action="store_true", help="keep the full-size PNG frames (default: JPEG when ffmpeg is available)")
    args = ap.parse_args(argv)

    out = Path(args.outdir).resolve()
    clips = out / "clips"
    clips.mkdir(parents=True, exist_ok=True)
    index_path = clips / "index.json"
    index = load_index(index_path)
    items = collect_marks(args.files)
    todo = []
    for it in items:
        if it["missing"]:
            index[it["key"]] = {"status": "no_demo", "note": it["missing"]}
        elif args.redo or not mark_done(index.get(it["key"]), out):
            todo.append(it)
    if todo:
        if not RUN_HEADLESS.is_file() or not (REPO / "build-drg" / "vkquake").is_file():
            for it in todo:
                index[it["key"]] = {"status": "failed", "note": "the engine is not built (nix develop -c ninja -C build-drg)"}
            todo = []
        elif not wait_for_engine(args.wait):
            print("clips: a vkquake process is running, so the owner may be playing; not starting another (use --wait SECONDS)", file=sys.stderr)
            for it in todo:
                if it["key"] not in index or index[it["key"]].get("status") != "ok":
                    index[it["key"]] = {"status": "failed", "note": "not captured: another engine was running"}
            todo = []
    ffmpeg = None if not todo else find_ffmpeg()
    offs = offsets(args.frames, args.before, args.after)
    zero = offs.index(0.0)

    groups = {}
    for it in todo:
        groups.setdefault((str(basedir_for(it, args.basedir)), it["gamedir"]), []).append(it)
    workdir = Path(tempfile.mkdtemp(prefix="flightclips-"))
    try:
        for (base, gamedir), group in groups.items():
            demos = []  # unique demos in this group
            for it in group:
                if it["demo"] not in demos:
                    demos.append(it["demo"])
            # the engine finds a demo by its path under the game directory
            staged = {}
            for dem in demos:
                gd = Path(base) / gamedir
                try:
                    dem.relative_to(gd / "flight")
                    staged[dem] = (dem.stem, None)
                except ValueError:
                    dest = gd / "flight" / dem.name
                    if not dest.exists():
                        (gd / "flight").mkdir(exist_ok=True)
                        shutil.copy2(dem, dest)
                        staged[dem] = (dem.stem, dest)
                    else:
                        staged[dem] = (dem.stem, None)
            names = {dem: staged[dem][0] for dem in demos}
            # 1. trace each demo's player position over the demo clock
            tracks = {}
            for lo in range(0, len(demos), 8):
                batch = list(enumerate(demos))[lo:lo + 8]
                log = run_engine(trace_script([(i, names[d]) for i, d in batch]), base, gamedir, workdir, "trace")
                for i, tr in parse_trace(log).items():
                    tracks[demos[i]] = tr
            # 2. find each mark in its trace, and plan the frames
            plans = {}
            plan_of = {}
            for it in group:
                tr = tracks.get(it["demo"])
                if not tr or len(tr) < 4:
                    index[it["key"]] = {"status": "failed", "note": "the demo could not be replayed (no player positions came back)"}
                    continue
                mk = it["mark"]
                t0, tm, resid, cost = align(tr, it["cell_end"].get("pos") or [], mk["t"], mk["pos"])
                first, last = tr[0][0], tr[-1][0]
                times = [min(max(tm + o, first + 0.2), last - 0.1) for o in offs]
                plan_of[it["key"]] = {"item": it, "t0": t0, "tm": tm, "resid": resid, "cost": cost, "times": times, "demo_len": last}
                for k, t in enumerate(times):
                    plans.setdefault(it["demo"], []).append((t, f"{it['key']}|{k}"))
            # 3. capture
            sample_ids = {}
            for dem, lst in plans.items():
                lst.sort()
            order = [d for d in demos if d in plans]
            shot_log = ""
            before = set(p.name for p in (Path(base) / gamedir).glob("vkQuake-*.png"))
            all_shots = []
            for lo in range(0, len(order), 4):
                batch = order[lo:lo + 4]
                cplans = []
                for i, dem in enumerate(batch):
                    samples = []
                    for t, sid in plans[dem]:
                        sample_ids[len(sample_ids)] = sid
                        samples.append((t, len(sample_ids) - 1))
                    cplans.append((i, names[dem], samples))
                log = run_engine(capture_script(cplans), base, gamedir, workdir, "capture")
                all_shots += parse_shots(log)
            after = sorted((p for p in (Path(base) / gamedir).glob("vkQuake-*.png") if p.name not in before), key=lambda p: re.sub(r"^.*?-(\d{8}-\d{6}-\d+)\.png$", r"\1", p.name))
            shot_files = {}
            if len(after) == len(all_shots):
                for sh, f in zip(all_shots, after):
                    shot_files[sample_ids[sh["sample"]]] = (f, sh)
            else:
                print(f"clips: {len(all_shots)} frames were taken but {len(after)} image files appeared; matching what can be matched in order", file=sys.stderr)
                for sh, f in zip(all_shots, after):
                    shot_files[sample_ids[sh["sample"]]] = (f, sh)
            # 4. assemble per mark
            for key, pl in plan_of.items():
                it = pl["item"]
                mdir = clips / key
                mdir.mkdir(exist_ok=True)
                got = []
                for k in range(len(offs)):
                    ent = shot_files.get(f"{key}|{k}")
                    if not ent:
                        got.append(None)
                        continue
                    dest = mdir / f"f{k:02d}.png"
                    shutil.move(str(ent[0]), dest)
                    got.append((dest, ent[1]))
                have = [g for g in got if g]
                entry = {"status": "failed", "offsets": offs, "demo": it["demo"].name, "demo_time_of_mark": round(pl["tm"], 2), "fight_start_in_demo": round(pl["t0"], 2),
                         "mark_t": it["mark"]["t"], "mark_pos": it["mark"]["pos"]}
                if not got[zero] or len(have) < max(2, len(offs) // 2):
                    entry["note"] = f"only {len(have)} of {len(offs)} frames could be captured (the demo may end before the mark)"
                    index[key] = entry
                    continue
                at_mark = got[zero][1]
                entry["replay_pos_at_mark"] = [round(v) for v in at_mark["pos"]]
                entry["position_error"] = round(dist(at_mark["pos"], it["mark"]["pos"]), 1)
                entry["position_ok"] = entry["position_error"] <= POS_TOLERANCE
                try:
                    st = image_stats(got[zero][0])
                    entry["image"] = st
                    entry["image_ok"] = st["stdev"] >= 5.0 and st["colours"] >= 16
                except (ValueError, zlib.error, OSError) as e:
                    entry["image"] = {"error": str(e)}
                    entry["image_ok"] = False
                frames = []
                if ffmpeg and not args.keep_png:
                    ok = True
                    for k, g in enumerate(got):
                        if g:
                            ok = ffmpeg_run(ffmpeg, ["-i", str(g[0]), "-q:v", "4", str(mdir / f"f{k:02d}.jpg")]) and ok
                    ext = "jpg" if ok else "png"
                else:
                    ext = "png"
                for k, g in enumerate(got):
                    if g:
                        frames.append(f"clips/{key}/f{k:02d}.{ext}")
                    else:
                        frames.append(None)
                if ext == "jpg":
                    for g in have:
                        g[0].unlink()
                entry["frames"] = [f for f in frames if f]
                entry["frame_files"] = frames
                still = mdir / f"still.{ext}"
                shutil.copy2(out / frames[zero], still)
                entry["still"] = f"clips/{key}/still.{ext}"
                if ffmpeg and not args.no_video and len(have) == len(offs):
                    rate = (len(offs) - 1) / (args.before + args.after) if len(offs) > 1 else 1
                    src = "jpg" if ext == "jpg" else "png"
                    if ffmpeg_run(ffmpeg, ["-framerate", f"{rate:.3f}", "-i", str(mdir / f"f%02d.{src}"), "-vf", "scale=640:-2", "-c:v", "libvpx-vp9", "-crf", "38", "-b:v", "0",
                                           "-pix_fmt", "yuv420p", str(mdir / "clip.webm")]):
                        entry["video"] = f"clips/{key}/clip.webm"
                entry["status"] = "ok" if entry["position_ok"] and entry["image_ok"] else "check"
                if not entry["position_ok"]:
                    entry["note"] = f"the replayed position at the mark is {entry['position_error']} units from the mark's pos"
                elif not entry["image_ok"]:
                    entry["note"] = "the frame at the mark looks blank"
                index[key] = entry
            for dem, (_, copied) in staged.items():
                if copied is not None and copied.exists():
                    copied.unlink()
    finally:
        shutil.rmtree(workdir, ignore_errors=True)
    index_path.write_text(json.dumps(index, indent=1))
    for it in items:
        e = index.get(it["key"], {})
        print(f"{it['key']}: {e.get('status')}" + (f", position error {e['position_error']} units, still {e['still']}" if e.get("still") else "") + (f" ({e['note']})" if e.get("note") else ""))
    return 0 if all(index.get(it["key"], {}).get("status") in ("ok", "no_demo") for it in items) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
