#!/usr/bin/env python3
"""Headless verification of Workshop Hub v2 (workhub) with the packed workhub.bsp and santa_mech.mdl.

    uv run python tests/workhub_probe.py [--mission-portal drill_medium]

A private basedir under /tmp has pak0, progs and the cave maps (every map of run/id1/maps), but no workhub.bsp, so the engine's
own vkquake.pak supplies the hub. The engine is driven through tests/run-headless.sh (headless sway, GPU) by a generated gdb
script that types console commands. Checks, each read back from the engine log:
  1  hub portals drill_easy, drill_medium, drill_hard and titan register; Santa mech docked at -2500 1300 -180 yaw -28;
     Agartha gate starts dormant (dark)
  2  the player spawns inside the cabin on the south rim (origin z ~984 = floor 960 + 24, on the ground)
  3  walking into the cabin button drives akira_lift smoothly along the 3D diagonal (origin y: 0 -> +1440, z: 0 -> -960)
  4  walking into the deck button recalls akira_lift smoothly back to (0, 0, 0)
  5  hub_unlock_titan prints "hub: Agartha gate AWAKENED (lit)"
  6  hub_portal drill_medium launches a random Survey/Vaults/Holdout cave on drgtall (never the Worm)
Run it through sayu-run --small. Prints PASS or FAIL with the reason.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mission-portal", default="drill_medium")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    base = Path(tempfile.mkdtemp(prefix="workhub-probe-"))
    (base / "id1/maps").mkdir(parents=True)
    run = REPO / "run/id1"
    (base / "id1/pak0.pak").symlink_to((run / "pak0.pak").resolve())
    (base / "id1/progs").symlink_to((run / "progs").resolve())
    for f in (run / "maps").glob("*.bsp"):
        if f.name != "workhub.bsp":
            (base / "id1/maps" / f.name).symlink_to(f.resolve())

    def cmd(text, frames):
        return ['call (void)Cbuf_AddText("%s\\n")' % text, "ignore 1 %d" % frames, "continue"]

    g = ["set pagination off", "set confirm off", "set debuginfod enabled off",
         "handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass",
         "break SCR_UpdateScreen", "run", "ignore 1 200", "continue"]
    g += cmd("echo PROBE-START; edict 1; edicts", 10)
    # Cabin button is at X=204..236, Y=-1968..-1936, Z=960..1012 (angle 90); walk north into it from Y=-2020
    g += cmd("echo PROBE-BUTTON; setpos 220 -2020 984 0 90 0; noclip; +forward", 40)
    g += cmd("-forward", 5)
    for i in range(28):  # allow 1.2s departure grace + full 1731 u diagonal ride
        g += cmd("echo PROBE-LIFT-%d; edicts" % i, 30)
    # Deck recall button is at X=212..244, Y=-232..-200, Z=0..52 (angle 270); walk south into it from Y=-140
    g += cmd("echo PROBE-DECKBUTTON; setpos 228 -140 24 0 270 0; noclip; +forward", 40)
    g += cmd("-forward", 5)
    for i in range(28):
        g += cmd("echo PROBE-LIFTBACK-%d; edicts" % i, 30)
    g += cmd("echo PROBE-UNLOCK; hub_unlock_titan", 20)
    g += cmd("echo PROBE-PORTAL; hub_portal %s" % a.mission_portal, 400)
    g += cmd("echo PROBE-END; condump; quit", 40)
    (base / "probe.gdb").write_text("\n".join(g) + "\n")
    log = base / "engine.log"
    env = dict(os.environ, DRG_MAP="workhub", DRG_LOG=str(log), DRG_ARGS="+terrain_hub workhub +coop 0")
    r = subprocess.run(["sayu-run", "--small", "--wait", "--", str(REPO / "tests/run-headless.sh"), str(base / "probe.gdb"), str(base)],
                       cwd=REPO, env=env, capture_output=True, text=True, timeout=900)
    sys.stdout.write(r.stdout[-300:] + r.stderr[-300:])
    text = log.read_text(errors="replace") if log.exists() else ""
    (base / "log.txt").write_text(text)
    print("logs:", base)
    sys.exit(check(text))


def origin(block):
    m = re.search(r"\norigin\s+'\s*(-?[\d.]+)\s+(-?[\d.]+)\s+(-?[\d.]+)", block)
    return tuple(float(x) for x in m.groups()) if m else (0.0, 0.0, 0.0)


def samples(text, prefix):
    """((lift x, lift y, lift z), player origin) at each PROBE-<prefix>-n marker."""
    out = []
    parts = re.split(r"\n(PROBE-[A-Z0-9-]+) \n", text)
    for i in range(1, len(parts) - 1, 2):
        if not parts[i].startswith("PROBE-" + prefix + "-"):
            continue
        lift, player = None, None
        blocks = re.split(r"\nEDICT\s+\d+:\n", parts[i + 1])
        for b in blocks[1:]:
            if "akira_lift" in b and ("func_wall" in b or "func_door" in b):
                lift = origin(b)
            if "classname      player" in b:
                player = origin(b)
        out.append((lift, player))
    return out


def check(text):
    def fail(msg):
        print("FAIL:", msg)
        return 1
    for p in ("drill_easy", "drill_medium", "drill_hard", "titan"):
        if not re.search(r"hub: portal %s at edict" % p, text):
            return fail("portal %s did not register" % p)
    if not re.search(r"hub: Santa mech docked at -2500 1300 -180 yaw -28", text):
        return fail("Santa mech not docked at -2500 1300 -180 yaw -28")
    if "hub: Agartha gate dormant (dark)" not in text:
        return fail("Agartha gate did not report dormant (dark)")
    print("ok 1: portals drill_easy, drill_medium, drill_hard, titan registered; Santa mech docked at -2500 1300 -180 yaw -28; Agartha gate dormant (dark)")

    start = text.split("PROBE-START", 1)[-1].split("PROBE-BUTTON", 1)[0]
    z = origin(start.split("classname      player")[0].rsplit("EDICT", 1)[-1])[2] if "classname      player" in start else None
    onground = "FL_ONGROUND" in start.split("flags", 1)[-1].split("\n", 1)[0] if "flags" in start else False
    if z is None or not (980 <= z <= 990) or not onground:
        return fail("spawn z %s onground %s (expected ~984 on floor 960)" % (z, onground))
    print("ok 2: spawn inside cabin on rim: origin z %.0f (floor %.0f), onground 1" % (z, z - 24))

    down = [s[0] for s in samples(text, "LIFT")]
    if not down or None in down:
        return fail("the lift edict (akira_lift) was not found in the dumps")
    ys = [p[1] for p in down]
    zs = [p[2] for p in down]
    print("lift (y,z) on descent:", " ".join("(%.0f,%.0f)" % (p[1], p[2]) for p in down))
    if max(ys) < 1439.0 or min(ys) > 1.0:
        return fail("lift y did not sweep 0 -> +1440 (got %.1f .. %.1f)" % (min(ys), max(ys)))
    if min(zs) > -959.0 or max(zs) > 1.0:
        return fail("lift z did not sweep 0 -> -960 (got %.1f .. %.1f)" % (min(zs), max(zs)))
    dys = [b - a for a, b in zip(ys, ys[1:])]
    dzs = [b - a for a, b in zip(zs, zs[1:])]
    moving_y = [d for d in dys if abs(d) > 0.01]
    moving_z = [d for d in dzs if abs(d) > 0.01]
    if any(d < -0.01 for d in dys) or not moving_y or max(abs(d) for d in moving_y) > 600:
        return fail("lift y was not a clean monotonic advance: steps %s" % dys)
    if any(d > 0.01 for d in dzs) or not moving_z or max(abs(d) for d in moving_z) > 600:
        return fail("lift z was not a clean monotonic descent: steps %s" % dzs)
    print("ok 3: cabin button drove akira_lift diagonally: y 0 -> %.0f, z 0 -> %.0f, monotonic" % (max(ys), min(zs)))

    up = [s[0] for s in samples(text, "LIFTBACK")]
    if not up or None in up:
        return fail("the lift edict (akira_lift) was not found during recall")
    print("lift (y,z) on recall:", " ".join("(%.0f,%.0f)" % (p[1], p[2]) for p in up))
    if abs(up[-1][1]) > 1.0 or abs(up[-1][2]) > 1.0:
        return fail("deck button did not recall lift to (0, 0, 0) (ended at %s)" % (up[-1],))
    print("ok 4: deck button recalled akira_lift cleanly to (%.0f, %.0f, %.0f)" % up[-1])

    if "hub: Agartha gate AWAKENED (lit)" not in text:
        return fail("hub_unlock_titan did not print 'hub: Agartha gate AWAKENED (lit)'")
    print("ok 5: hub_unlock_titan printed 'hub: Agartha gate AWAKENED (lit)'")

    m = re.search(r"hub: drill (\w+) -> ([A-Za-z ]+), skill (\d), director (\w+), shell (\w+)", text)
    n = re.search(r"hub: new (?:Karst cave|\w+ mission) on (\w+), seed (\d+)", text)
    if not m or not n or "Worm" in m.group(2) or m.group(5) != "drgtall":
        return fail("drill portal did not launch a drgtall mission (%s / %s)" % (m and m.group(0), n and n.group(0)))
    print("ok 6: %s; %s" % (m.group(0), n.group(0)))
    print("PASS")
    return 0


if __name__ == "__main__":
    main()
