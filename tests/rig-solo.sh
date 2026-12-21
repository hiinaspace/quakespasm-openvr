#!/usr/bin/env bash
# One real grapple round trip, deliberately late. Accelerate missed strikes,
# then verify the seated line survives a stall and the green pad recovers it.
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d /tmp/rig-solo.XXXXXX)
echo "Logs and screenshots in $t"
mkdir "$t/id1"
ln -s "$PWD"/run/id1/{pak0.pak,maps,progs} "$t/id1/"
cat >"$t/play" <<EOF
unset DISPLAY
export SDL_VIDEODRIVER=wayland
timeout 85 stdbuf -oL ./build-drg/vkquake -basedir "$t" -novr -window -width 1440 -height 810 -nosound \
    +con_notifytime 0 +terrain_escape 1 +mlook +v_centerspeed 0 +crosshair 1 +terrain_director 0 \
    +cl_test_cmdfile "$t/cmd" +map giant_rig >"$t/log" 2>&1
swaymsg exit
EOF
cat >"$t/drive" <<'EOF'
set -eu
cd "$1"
send(){ echo "$1" >>cmd; sleep .35; }
until grep -aq 'Santa: Hook' log; do sleep .25; done
sleep 3
send 'impulse 71;giant_aim 0'
send screenshot
send '+attack'
until grep -aq 'rig: Hand caught' log; do sleep .2; done
sleep 1
send 'host_timescale 4'
until grep -aq 'rig: Drill stalled' log; do sleep .2; done
send 'host_timescale 1;giant_info;giant_aim 1'
send screenshot
echo '-attack' >>cmd
sleep .35
send '+attack'
sleep 2
send '-attack;giant_info;impulse 3'
send 'setpos 1790 -1320 540 -24 155 0;noclip'
sleep 2
send 'giant_info;screenshot'
send 'setpos 1376 -704 548 -15 160 0;noclip'
sleep 4
send 'giant_info;screenshot'
send 'host_timescale 3'
until grep -aq 'rig: Santa: Timber' log; do sleep .25; done
sleep 1
send quit
EOF
printf 'output HEADLESS-1 resolution 1440x810\nexec bash %s/play\nexec timeout 75 bash %s/drive %s\n' "$t" "$t" "$t" >"$t/conf"
env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 timeout 90 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
grep -a '^rig:' "$t/log"
grep -aq 'rig: phase 2 drill 0 ' "$t/log"
[[ $(grep -ac 'rig: phase 3 drill 0 ' "$t/log") == 2 ]]
grep -aq 'rig: drill repaired to half' "$t/log"
grep -aq 'rig: Santa: Timber' "$t/log"
echo 'PASS: catch, stall, return hook, repair and fall'
