#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d /tmp/duel-solo.XXXXXX)
echo "Logs and screenshots in $t"
mkdir "$t/id1"
ln -s "$PWD"/run/id1/{pak0.pak,maps,progs,gfx,textures} "$t/id1/"
cat >"$t/play" <<EOF
unset DISPLAY
export SDL_VIDEODRIVER=wayland
timeout 130 stdbuf -oL ./build-drg/vkquake -basedir "$t" -novr -window -width 1440 -height 810 -nosound \
    +con_notifytime 0 +cl_objective_debug 0 +terrain_escape 1 +mlook +v_centerspeed 0 +crosshair 1 +scr_showfps 1 +fov 100 +terrain_director 1 \
    +cl_test_cmdfile "$t/cmd" +map giant_duel >"$t/log" 2>&1
swaymsg exit
EOF
cat >"$t/drive" <<'EOF'
set -eu
cd "$1"
send(){ echo "$1" >>cmd; sleep .35; }
waitfor(){
    for _ in {1..130}; do
        if grep -aq "$1" log; then return; fi
        if grep -aq "QUAKE ERROR" log; then break; fi
        sleep .2
    done
    send quit
    exit 1
}
waitfor 'giant: .* 8 weak points'
send god
send 'developer 1;duel_trace 1'
# From the pit, hook the lower gallery's edge and end up standing on it.
send 'setpos 0 -1950 40 -45 270 0;noclip;impulse 71'
sleep 1
send '+attack'
waitfor 'grapple: over the lip'
send '-attack'
sleep .6
send 'viewpos'
send screenshot
for i in 0 1 2; do
    send "giant_goto beacon $i"
    waitfor "beacon $i lit"
    send screenshot
done
waitfor 'crack the armour'
send 'giant_goto item 1'
waitfor 'took item 1'
waitfor 'exposed knees'
shoot(){
    send "setpos $2 $3 $4 0 90 0;impulse 7"
    send "giant_aim $1"
    send screenshot
    send '+attack'
    waitfor "socket $1 broken"
    send '-attack'
}
send 'noclip;duel_health .1'
shoot 0 -1500 -1650 612
shoot 1 -1500 1650 612
send 'host_timescale 4'
waitfor "broke Santa's chainsaw"
waitfor 'quad up'
send 'host_timescale 1;giant_goto item 21'
waitfor 'took item 21'
send 'host_timescale 4;setpos 0 -2810 1350 0 90 0'
waitfor 'Santa stalled'
send 'host_timescale 1;giant_goto item 22'
waitfor 'took item 22'
send 'setpos 0 -2700 1350 0 90 0;giant_aim 10'
send screenshot
for i in 1 3 0 2; do
    send "giant_goto repair $i"
    if grep -aq "duel: repaired" log; then break; fi
    sleep 1.8
done
waitfor 'duel: repaired'
send screenshot
# Leave the raid behind on the terrace: it should be taken away.
send 'noclip;setpos 0 2700 610 0 90 0'
sleep 8
send screenshot
waitfor 'duel: cull'
send 'giant_defeat'
waitfor 'Santa wins'
waitfor 'floor rupture'
sleep 4
send screenshot
send quit
EOF
printf 'output HEADLESS-1 resolution 1440x810\nexec bash %s/play\nexec timeout 125 bash %s/drive %s\n' "$t" "$t" "$t" >"$t/conf"
env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 timeout 133 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
grep -aE '^rig:|^duel:|^grapple: over|^giant:' "$t/log"
[[ $(grep -ac "^duel: socket .* broken" "$t/log") -ge 2 ]]
[[ $(grep -ac "grapple: over the lip" "$t/log") -ge 1 ]]
grep -aq 'raid players 1 tier 0 spawned' "$t/log"
grep -aq "duel: cleared" "$t/log"
grep -aq "^duel: orbit 0 variant 0" "$t/log"
grep -aq "^duel: orbit 20 variant 1" "$t/log"
echo 'PASS: ledge climbs, beacons, pickup, sockets, quad, stall, pentagram, repair on Santa, raid, cleanup and collapse'
