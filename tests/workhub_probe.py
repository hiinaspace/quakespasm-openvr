#!/usr/bin/env python3
"""Headless verification of the Workshop hub (workhub) with the packed workhub.bsp and santa_mech.mdl.

    uv run python tests/workhub_probe.py [--mission-portal drill_medium]

A private basedir under /tmp has pak0, progs and the cave maps (every map of run/id1/maps), but no workhub.bsp, so the engine's
own vkquake.pak supplies the hub. The engine is driven through tests/run-headless.sh (headless sway, GPU) by a generated gdb
script that types console commands. Checks, each read back from the engine log:
  1  hub portals drill_easy, drill_medium, drill_hard and titan register and the Santa mech is docked
  2  the player spawns on the south rim (origin z 504 = floor 480 + 24, on the ground)
  3  touching the rim lift button lowers akira_lift smoothly: origin z falls from 0 to -480 in steps with no jump
  4  touching the deck button brings it back to 0
  5  hub_portal drill_medium launches a random Survey/Vaults/Holdout cave (never the Worm) at skill 1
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
    # a button is SOLID_BSP: it fires when the player walks into it (a stationary player never touches it)
    g += cmd("echo PROBE-BUTTON; setpos 176 -800 504 0 90 0; noclip; +forward", 40)
    g += cmd("-forward", 5)
    for i in range(14):                                             # the lift rides down for ~5 s at speed 96
        g += cmd("echo PROBE-LIFT-%d; edicts" % i, 30)
    g += cmd("echo PROBE-DECKBUTTON; setpos 176 -380 24 0 270 0; noclip; +forward", 40)  # the deck console, walking south into it
    g += cmd("-forward", 5)
    for i in range(14):
        g += cmd("echo PROBE-LIFTBACK-%d; edicts" % i, 30)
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
    return tuple(float(x) for x in m.groups()) if m else (0.0, 0.0, 0.0)  # the dump omits zero fields


def samples(text, prefix):
    """(lift z, player origin) at each PROBE-<prefix>-n marker."""
    out = []
    parts = re.split(r"\n(PROBE-[A-Z0-9-]+) \n", text)
    for i in range(1, len(parts) - 1, 2):
        if not parts[i].startswith("PROBE-" + prefix + "-"):
            continue
        lift, player = None, None
        blocks = re.split(r"\nEDICT\s+\d+:\n", parts[i + 1])
        for b in blocks[1:]:
            if "akira_lift" in b and "func_door" in b:
                lift = origin(b)[2]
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
    if not re.search(r"hub: Santa mech docked at -720 80 0 yaw -25", text):
        return fail("Santa mech not docked")
    print("ok 1: hub: portal drill_easy, drill_medium, drill_hard, titan registered; hub: Santa mech docked at -720 80 0 yaw -25")
    start = text.split("PROBE-START", 1)[-1].split("PROBE-BUTTON", 1)[0]
    z = origin(start.split("classname      player")[0].rsplit("EDICT", 1)[-1])[2] if "classname      player" in start else None
    onground = "FL_ONGROUND" in start.split("flags", 1)[-1].split("\n", 1)[0] if "flags" in start else False
    if z is None or not (500 <= z <= 510) or not onground:
        return fail("spawn z %s onground %s" % (z, onground))
    print("ok 2: spawn on the rim: origin z %.0f (floor %.0f), onground 1" % (z, z - 24))
    down = [s[0] for s in samples(text, "LIFT")]
    if not down or None in down:
        return fail("the lift edict (akira_lift) was not found in the dumps")
    print("lift z on the way down:", " ".join("%.0f" % v for v in down))
    steps = [b - a for a, b in zip(down, down[1:])]
    if min(down) > -479.5 or max(down) > 0.5:
        return fail("the lift did not reach z -480 (top of the platform at z 0)")
    moving = [d for d in steps if abs(d) > 0.01]
    if any(d > 0.01 for d in steps) or not moving or max(abs(d) for d in moving) > 260:
        return fail("the lift's z was not a clean descent: steps %s" % steps)
    print("ok 3: the rim button lowered akira_lift from z 0 to z %.0f (platform top 480 -> %.0f), monotonic, largest step %.0f in one 30-frame sample"
          % (min(down), 480 + min(down), max(abs(d) for d in moving)))
    up = [s[0] for s in samples(text, "LIFTBACK")]
    print("lift z back up:", " ".join("%.0f" % v for v in up))
    if not up or None in up or max(up) < -0.5 or up[-1] < -0.5:
        return fail("the deck button did not recall the lift to z 0")
    print("ok 4: the deck button recalled the lift to z %.0f" % up[-1])
    m = re.search(r"hub: drill (\w+) -> ([A-Za-z ]+), skill (\d), director (\w+), shell (\w+)", text)
    n = re.search(r"hub: new (?:Karst cave|\w+ mission) on (\w+), seed (\d+)", text)  # a Survey prints the first form
    if not m or not n or "Worm" in m.group(2):
        return fail("the drill portal did not launch a cave mission (%s / %s)" % (m and m.group(0), n and n.group(0)))
    print("ok 5: %s; %s" % (m.group(0), n.group(0)))
    print("PASS")
    return 0


if __name__ == "__main__":
    main()
