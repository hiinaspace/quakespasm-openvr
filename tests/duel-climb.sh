#!/usr/bin/env bash
# The grapple in the duel arena: every step between levels must end standing on the higher one, and a real
# hook on Santa must hold a player close enough to repair him.
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d /tmp/duel-climb.XXXXXX)
echo "Logs and screenshots in $t"
mkdir "$t/id1"
ln -s "$PWD"/run/id1/{pak0.pak,maps,progs,gfx,textures} "$t/id1/"
cat >"$t/play" <<EOF
unset DISPLAY
export SDL_VIDEODRIVER=wayland
timeout 80 stdbuf -oL ./build-drg/vkquake -basedir "$t" -novr -window -width 960 -height 540 -nosound \
    +con_notifytime 0 +terrain_escape 1 +mlook +v_centerspeed 0 +fov 100 +terrain_director 0 +duel_wait_beacons 0 +developer 1 \
    +cl_test_cmdfile "$t/cmd" +map giant_duel >"$t/log" 2>&1
swaymsg exit
EOF
cat >"$t/drive.py" <<'EOF'
import re, sys, time
from math import atan2, cos, degrees, hypot, pi, sin
from pathlib import Path

root = Path(sys.argv[1])
def log(): return (root / "log").read_text(errors="replace")
def send(text, wait=0.3):
    with open(root / "cmd", "a") as f: print(text, file=f)
    time.sleep(wait)
def until(pattern, limit, start=0):
    end = time.time() + limit
    while time.time() < end:
        if re.search(pattern, log()[start:]): return True
        time.sleep(0.1)
    return False
def at(r, i, z): return r * cos(i * pi / 12), r * sin(i * pi / 12), z

climbs = [
    ("pit to gallery", at(2020, 14.5, 25), at(2236, 14.5, 545), 576),
    ("gallery to half step", at(2500, 2.5, 601), at(2806, 2.5, 915), 948),
    ("gallery to terrace", at(2450, 4.5, 601), at(2756, 4.5, 1285), 1320),
    ("gallery to terrace, hook under it", at(2600, 4.5, 601), at(2880, 4.5, 1248), 1320),
    ("terrace to top ring", at(2820, 12.5, 1345), at(2936, 12.5, 2020), 2056),
    ("half step to top ring", at(2850, 2.5, 973), at(2936, 2.5, 2020), 2056),
    ("top ring to chained platform", at(3000, 9.5, 2081), at(2560, 8.5, 2400), 2420),
    ("chained platform to altar platform", at(2500, 17.5, 1725), at(258, 17.5, 2042), 2056),
]
if not until("QUAKE ERROR|8 weak points", 25) or "QUAKE ERROR" in log(): sys.exit("The engine did not reach the map: see log")
time.sleep(1)
send("god;impulse 71")
bad = 0
for name, a, b, floor in climbs:
    dx, dy, dz = b[0] - a[0], b[1] - a[1], b[2] - a[2] - 22
    send(f"setpos {a[0]:.0f} {a[1]:.0f} {a[2]:.0f} {-degrees(atan2(dz, hypot(dx, dy))):.1f} {degrees(atan2(dy, dx)):.1f} 0;noclip", 0.4)
    start, began = len(log()), time.time()
    send("+attack", 0)
    over = until("grapple: over the lip", 4.5, start)
    took = time.time() - began
    send("-attack", 0.5)
    mark = len(log())
    send("viewpos", 0.3)
    z = re.search(r"\(\s*\S+\s+\S+\s+(-?\d+)", log()[mark:])
    stands = z and abs(float(z[1]) - floor - 24) < 40
    bad += not (over and stands)
    print(f"{'ok  ' if over and stands else 'FAIL'} {name}: over {over} in {took:.1f}s, z {z and z[1]} for floor {floor}", flush=True)
send("host_timescale 4")
if not until("duel: Santa stalled", 25): sys.exit("Santa never stalled")
send("host_timescale 1", 0.1)
start = len(log())
fixed = False
for _ in range(3):
    send("setpos -100 2500 601 0 270 0;noclip;giant_aim 11", 0.1)
    send("giant_aim 11", 0.1)
    send("+attack", 0)
    fixed = until("duel: repaired 1", 4.8, start)
    send("screenshot;-attack", 0.3)
    if fixed: break
hook = re.findall(r"grapple[^\n]*", log()[start:])
print("ok   repair on a real hook" if fixed else f"FAIL repair: {hook[-3:]}", flush=True)
if fixed and not bad: (root / "pass").touch()
send("quit")  # ends the compositor, and this script with it
EOF
printf 'output HEADLESS-1 resolution 960x540\nexec bash %s/play\nexec sh -c "timeout 78 uv run --no-project python %s/drive.py %s >%s/drive.log 2>&1"\n' "$t" "$t" "$t" "$t" >"$t/conf"
env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 timeout 85 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
cat "$t/drive.log"
[[ -f "$t/pass" ]]
echo 'PASS: every level can be climbed by grapple, and a hook on Santa repairs him'
