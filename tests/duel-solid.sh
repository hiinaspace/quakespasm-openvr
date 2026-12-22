#!/usr/bin/env bash
# The mechs as solid bodies: players stand on heads and shoulders, ride along through a turn, are pushed out when
# they start inside, and never end up inside from a hook.
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d /tmp/duel-solid.XXXXXX)
echo "Logs and screenshots in $t"
mkdir "$t/id1"
ln -s "$PWD"/run/id1/{pak0.pak,maps,progs,gfx,textures} "$t/id1/"
cat >"$t/play" <<EOF
unset DISPLAY
export SDL_VIDEODRIVER=wayland
timeout 110 stdbuf -oL ./build-drg/vkquake -basedir "$t" -novr -window -width 960 -height 540 -nosound \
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
def info():
    """Position, depth inside a mech, what the player stands on, health, rockets."""
    start = len(log())
    send("giant_info", 0.05)
    until(r"rockets -?\d+\n", 3, start)
    m = re.search(r"player 1 at (\S+) (\S+) (\S+), (\S+) inside, on (no mech|Titan|Santa) (\d+), health (\S+), rockets (\S+)", log()[start:])
    return [float(v) for v in m.groups()[:3]], float(m[4]), m[5], float(m[7]), float(m[8])

bad = 0
def check(ok, text):
    global bad
    bad += not ok
    print(("ok   " if ok else "FAIL ") + text, flush=True)

if not until("QUAKE ERROR|8 weak points", 25) or "QUAKE ERROR" in log(): sys.exit("The engine did not reach the map: see log")
time.sleep(1)
send("god;duel_damage 0;duel_open 40;noclip;impulse 71")
if not until("crack the armour", 25): sys.exit("Santa never came")
send("noclip", 0.5)
spots = [("the Titan's head", -1440, 0, 3300), ("his left shoulder", -1300, 760, 2700), ("his right shoulder", -1300, -760, 2700),
         ("Santa's head", 1400, 60, 3400), ("Santa's left shoulder", 1420, -760, 2600), ("Santa's right shoulder", 1420, 760, 2600)]
for name, x, y, z in spots:
    for _ in range(3):  # an arm may be swinging just then
        send(f"setpos {x} {y} {z} 0 90 0;noclip", 1.2)
        at_, depth, on, *_ = info()
        if on != "no mech": break
    check(on != "no mech" and depth < 2 and at_[2] > 1800, f"stands on {name}: {at_}, on {on}, {depth} inside")
for name, x, y, z in (("the Titan", -1440, 0, 2100), ("Santa", 1440, 0, 1500), ("Santa's helmet", 1300, 0, 2100)):
    send(f"setpos {x} {y} {z} 0 90 0;noclip", 0.8)
    at_, depth, *_ = info()
    check(depth < 2, f"pushed out of {name}: {at_}, {depth} inside")
# Hooks from all round, onto both bodies, let go at the end of the line.
start = len(log())
deepest = 0
kept = 0
for k in range(12):
    a = k * pi / 6 + 0.2
    x, y, z = 2380 * cos(a), 2380 * sin(a), 640 if k % 2 else 1700
    body = -1440 if k % 4 < 2 else 1440
    tx, ty, tz = body, 0, (1500, 2350, 1900)[k % 3]
    pitch, yaw = -degrees(atan2(tz - z - 22, hypot(tx - x, ty - y))), degrees(atan2(ty - y, tx - x))
    send(f"setpos {x:.0f} {y:.0f} {z} {pitch:.1f} {yaw:.1f} 0;noclip;+attack", 1.7)
    d1 = info()
    send("-attack", 0.35)
    d2 = info()
    deepest = max(deepest, d1[1], d2[1])
    kept += d2[0][2] > d1[0][2] - 60
check(deepest < 3, f"12 hooks on the bodies: at most {deepest} inside")
check(kept >= 10, f"height kept after letting go in {kept} of 12")
# A turn of the mechs with a rider: Santa steps 20 degrees round the arena.
send("duel_open 5")
if not until("orbit 20", 1):
    send(f"setpos 1440 0 3400 0 90 0;noclip;host_timescale 2", 0.6)
    before = info()
    turned = until("orbit 20", 40)
    send("host_timescale 1")
    after = info()
    moved = hypot(after[0][0] - before[0][0], after[0][1] - before[0][1])
    check(turned and after[2] == "Santa" and moved > 300, f"rides Santa through a turn: moved {moved:.0f}, on {after[2]}")
else:
    check(False, "the first turn came before the rider was up")
if not bad: (root / "pass").touch()
send("screenshot")
send("quit")  # ends the compositor, and this script with it
EOF
printf 'output HEADLESS-1 resolution 960x540\nexec bash %s/play\nexec sh -c "timeout 105 uv run --no-project python %s/drive.py %s >%s/drive.log 2>&1"\n' "$t" "$t" "$t" "$t" >"$t/conf"
env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 timeout 112 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
cat "$t/drive.log"
[[ -f "$t/pass" ]]
echo 'PASS: the mechs are solid and carry their riders'
