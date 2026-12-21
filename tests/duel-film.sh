#!/usr/bin/env bash
# Film the duel's set pieces headlessly: ceiling entrance, first exchange, forced win, freefall and credits.
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d /tmp/duel-film.XXXXXX)
echo "Logs and screenshots in $t"
mkdir "$t/id1"
ln -s "$PWD"/run/id1/{pak0.pak,maps,progs,gfx,textures} "$t/id1/"
cat >"$t/play" <<EOF
unset DISPLAY
export SDL_VIDEODRIVER=wayland
timeout 100 stdbuf -oL ./build-drg/vkquake -basedir "$t" -novr -window -width 1280 -height 720 -nosound \
    +con_notifytime 0 +cl_objective_debug 0 +terrain_escape 1 +mlook +v_centerspeed 0 +crosshair 0 +r_drawviewmodel 0 +viewsize 120 +cl_objective_line 0 +fov 104 +terrain_director 0 +duel_wait_beacons 0 \
    +cl_test_cmdfile "$t/cmd" +map giant_duel >"$t/log" 2>&1
swaymsg exit
EOF
cat >"$t/drive" <<'EOF'
set -eu
cd "$1"
send(){ echo "$1" >>cmd; sleep .35; }
waitfor(){
    for _ in {1..80}; do
        if grep -aq "$1" log; then return; fi
        if grep -aq "QUAKE ERROR" log; then break; fi
        sleep .2
    done
    send quit
    exit 1
}
waitfor 'duel: warning 0'
send 'setpos 0 -2930 1500 -8 90 0'
uv run --no-project python - <<'PY'
import subprocess,time
p=subprocess.Popen(['ffmpeg','-loglevel','error','-f','image2pipe','-framerate','20','-vcodec','ppm','-i','-','-threads','2','-c:v','libx264','-pix_fmt','yuv420p','-preset','veryfast','-crf','21','-movflags','+faststart','duel.mp4'],stdin=subprocess.PIPE)
start=time.monotonic()
for i in range(1170):
 time.sleep(max(0,start+i/20-time.monotonic()))
 cues={92:"setpos 0 -2930 1500 -12 90 0",400:"giant_defeat"}
 if i in cues:
  with open("cmd","a") as f: print(cues[i],file=f)
 subprocess.run(['grim','-t','ppm','-'],stdout=p.stdin,check=True)
p.stdin.close()
print('elapsed',time.monotonic()-start,p.wait())
PY
send quit
EOF
printf 'output HEADLESS-1 resolution 1280x720\nexec bash %s/play\nexec timeout 100 bash %s/drive %s >%s/drive.log 2>&1\n' "$t" "$t" "$t" "$t" >"$t/conf"
env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 timeout 110 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
tail -5 "$t/drive.log"
test -s "$t/duel.mp4"
grep -aE "^duel:|^rig:" "$t/log"
echo "PASS: $t/duel.mp4"
