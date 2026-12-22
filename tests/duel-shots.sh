#!/usr/bin/env bash
# The Titan's beam, rockets and pods against a player who stands still, and ammunition that runs out.
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d /tmp/duel-shots.XXXXXX)
echo "Logs and screenshots in $t"
mkdir "$t/id1"
ln -s "$PWD"/run/id1/{pak0.pak,maps,progs,gfx,textures} "$t/id1/"
cat >"$t/play" <<EOF
unset DISPLAY
export SDL_VIDEODRIVER=wayland
timeout 110 stdbuf -oL ./build-drg/vkquake -basedir "$t" -novr -window -width 960 -height 540 -nosound \
    +con_notifytime 0 +terrain_escape 1 +mlook +v_centerspeed 0 +fov 100 +terrain_director 0 +duel_wait_beacons 1 +developer 1 \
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
send("duel_damage 0;noclip")  # it only counts inside stand()
kinds = ("beam", "salvo", "pods")
def stand(x, y, z, kind, what):
    """Health lost to one attack, standing still."""
    start = len(log())
    if not until(f"warning {kind}", 34, start): return None
    # The aim is locked now: only the pods will follow.
    send(f"duel_damage 1;give h 100;setpos {x} {y} {z} 0 90 0;noclip", 0.2)
    if not until(f"fire {kind}", 5, start): return None
    time.sleep(6.5 if kind == 2 else 3)
    health = info()[3]
    send("duel_damage 0", 0.1)
    seen = {w: len(re.findall(w, log()[start:])) for w in ("pod broke on player", "pod broke on func_wall", "rocket broke")}
    print(f"     {kinds[kind]}, {what}: health {health:.0f}, {seen}", flush=True)
    return 100 - health
open_ = (0, -2830, 1350)
send(f"setpos {open_[0]} {open_[1]} {open_[2]} 0 90 0;noclip", 0.3)
lost = [stand(*open_, k, "in the open") for k in range(3)]
for k in range(3): check(lost[k] is not None and 20 <= lost[k] < 100, f"the {kinds[k]} hurt a player in the open without killing him: {lost[k]}")
stand(-1210, -2560, 601, 1, "behind a pillar")
start = len(log())
if until("fire 2", 34, start):
    send(f"give h 200;setpos {open_[0]} {open_[1]} {open_[2]} 0 90 0;noclip", 0.8)
    send("impulse 8", 0.4)
    send("+attack", 0)
    for _ in range(80):
        send("giant_aim 50", 0.1)
        if "pod shot down" in log()[start:]: break
    send("-attack")
check("pod shot down" in log()[start:], "a pod can be shot down")
# Ammunition is finite now.
time.sleep(1)
send("impulse 7", 0.5)
send("+attack", 5)
send("-attack")
check(info()[4] < 22, f"rockets run down: {info()[4]:.0f} left")
if not bad: (root / "pass").touch()
send("screenshot")
send("quit")  # ends the compositor, and this script with it
EOF
printf 'output HEADLESS-1 resolution 960x540\nexec bash %s/play\nexec sh -c "timeout 105 uv run --no-project python %s/drive.py %s >%s/drive.log 2>&1"\n' "$t" "$t" "$t" "$t" >"$t/conf"
env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 timeout 112 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
cat "$t/drive.log"
[[ -f "$t/pass" ]]
echo 'PASS: the shots hurt, and rockets run out'
