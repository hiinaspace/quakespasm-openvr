#!/usr/bin/env python3
"""Headless stills of the lobby map from fixed camera positions.

    uv run --with pillow python tools/utw_art/lobby_stills.py --bsp DIR --out DIR [--views name=x,y,z,pitch,yaw ...]

DIR holds workhub.bsp (and .lit). A private basedir is made under /tmp (pak and progs linked from this
checkout's run/id1), the engine is driven through tests/run-headless.sh (headless sway, no visible window)
by a generated gdb script that sets the camera with `setpos` and takes `screenshot`s, and the PNGs are
copied to OUT/<name>.png. The camera Z is the player origin (eye is 22 above it); the spawn view is
0,-384,24 pitch 0 yaw 90 (north).
"""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]

DEFAULT_VIEWS = {
    "spawn": (0, -384, 24, 0, 90),
    "side": (-700, -200, 90, 0, 35),
    "reverse": (0, 420, 24, 0, 270),
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bsp", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--views", nargs="*", default=[])
    ap.add_argument("--map", default="workhub")
    ap.add_argument("--override", nargs="*", default=[], help="progs/NAME=FILE: put FILE in the private basedir as progs/NAME (shadows the pak's)")
    ap.add_argument("--pitch-fov", default="100")
    ap.add_argument("--noclip", action="store_true", help="fly to each view (default for all but spawn)")
    a = ap.parse_args()
    views = dict(DEFAULT_VIEWS) if not a.views else {}
    for v in a.views:
        n, vals = v.split("=")
        views[n] = tuple(float(x) for x in vals.split(","))
    base = Path("/tmp/utw-art/base-%d" % os.getpid())
    (base / "id1/maps").mkdir(parents=True)
    run = REPO / "run/id1"
    (base / "id1/pak0.pak").symlink_to((run / "pak0.pak").resolve())
    gamedir = "id1"
    if a.override:  # a Quake pak outranks loose files in the same gamedir, so shadowed files go in a second gamedir
        gamedir = "utwx"
        (base / "utwx/progs").mkdir(parents=True)
        for o in a.override:
            n, f = o.split("=")
            shutil.copy(f, base / "utwx/progs" / n)
    (base / "id1/progs").symlink_to((run / "progs").resolve())

    for f in Path(a.bsp).glob(a.map + ".*"):
        if f.suffix in (".bsp", ".lit"):
            shutil.copy(f, base / "id1/maps" / f.name)
    g = ["set pagination off", "set confirm off", "set debuginfod enabled off",
         "handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass",
         "break SCR_UpdateScreen", "run", "ignore 1 200", "continue",
         'call (void)Cbuf_AddText("god; viewsize 120; crosshair 0; con_notifytime 0; scr_centertime 0; terrain_hub_dwell 99999; r_drawviewmodel 0; fov 100\\n")',
         "ignore 1 20", "continue"]
    order = list(views)
    for name in order:
        x, y, z, pitch, yaw = views[name]
        g += ['call (void)Cbuf_AddText("noclip; setpos %g %g %g %g %g 0\\n")' % (x, y, z, pitch, yaw), "ignore 1 25", "continue",
              'call (void)Cbuf_AddText("screenshot\\n")', "ignore 1 12", "continue"]
    g += ['call (void)Cbuf_AddText("condump; quit\\n")', "ignore 1 30", "continue"]
    (base / "shots.gdb").write_text("\n".join(g) + "\n")
    env = dict(os.environ, DRG_MAP=a.map, DRG_ARGS=("-game " + gamedir) if a.override else "", DRG_LOG=str(base / "engine.log"))
    cmd = ["sayu-run", "--small", "--wait", "--", str(REPO / "tests/run-headless.sh"), str(base / "shots.gdb"), str(base)]
    r = subprocess.run(cmd, cwd=REPO, env=env, capture_output=True, text=True, timeout=600)
    sys.stdout.write(r.stdout[-600:] + r.stderr[-600:])
    shots = sorted((f for f in (base / gamedir).glob("*.png")), key=lambda f: f.stat().st_mtime_ns)
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    print(len(shots), "screenshots for", len(order), "views")
    for name, f in zip(order, shots):
        shutil.copy(f, out / (name + ".png"))
        print(name, "<-", f.name)
    print("engine log:", base / "engine.log")


if __name__ == "__main__":
    main()
