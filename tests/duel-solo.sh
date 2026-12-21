#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d /tmp/duel-solo.XXXXXX)
echo "Logs and screenshots in $t"
mkdir "$t/id1"
ln -s "$PWD"/run/id1/{pak0.pak,maps,progs,gfx} "$t/id1/"
cat >"$t/play" <<EOF
unset DISPLAY
export SDL_VIDEODRIVER=wayland
timeout 85 stdbuf -oL ./build-drg/vkquake -basedir "$t" -novr -window -width 1440 -height 810 -nosound \
    +con_notifytime 0 +cl_objective_debug 0 +terrain_escape 1 +mlook +v_centerspeed 0 +crosshair 1 +fov 100 +terrain_director 1 \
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
        sleep .2
    done
    send quit
    exit 1
}
shoot(){
    send "setpos $2 $3 $4 0 90 0;noclip;impulse 3"
    send "giant_aim $1"
    send screenshot
    send '+attack'
    waitfor "socket $1 broken"
    send '-attack'
}
waitfor 'visual fire 0'
send god
send "developer 1;setpos 0 -2810 1350 0 270 0;noclip;impulse 71"
send "+attack"
waitfor "grapple hit world"
send "-attack"
sleep 1
send 'developer 0'
waitfor 'crack the armour'
sleep 3
send 'screenshot'
sleep .62
send screenshot
waitfor 'exposed knees'
send 'screenshot'
shoot 0 -1500 -1650 612
shoot 1 -1500 1650 612
send 'host_timescale 4'
waitfor 'exposed arms'
send 'host_timescale 1;setpos 0 -2810 1350 -4 90 0'
send screenshot
shoot 2 -1960 -1830 1350
shoot 3 -1960 1830 1350
send 'host_timescale 4'
waitfor 'Santa stalled'
waitfor "duel: visual fire 2"
waitfor "duel: visual fire 1"
send 'host_timescale 1;setpos 1010 -2350 980 17 25 0'
send screenshot
send 'setpos 1952 -1820 615 0 180 0;noclip'
waitfor 'repaired 0'
waitfor 'exposed back'
sleep 1
shoot 4 -2550 -1980 2086
waitfor 'Santa wins'
waitfor 'floor rupture'
sleep 4
send 'screenshot'
send quit
EOF
printf 'output HEADLESS-1 resolution 1440x810\nexec bash %s/play\nexec timeout 75 bash %s/drive %s\n' "$t" "$t" "$t" >"$t/conf"
env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 timeout 90 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
grep -aE '^rig:|^duel:' "$t/log"
grep -aq "escape: grapple first pull" "$t/log"
[[ $(grep -ac "^duel: socket .* broken" "$t/log") == 5 ]]
grep -aq 'Santa wins' "$t/log"
grep -aq 'raid players 1 spawned 1' "$t/log"
for variant in 0 1 2; do
    grep -aq "^duel: visual fire $variant" "$t/log"
    grep -aq "^duel: orbit $((20*variant)) variant $variant" "$t/log"
done
echo 'PASS: three ranged previews, three strikes, two steps, five sockets, stall, repair, raid, collapse and BSP grapple'
