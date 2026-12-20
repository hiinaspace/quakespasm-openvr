#!/usr/bin/env bash
# Run with job run --detach --gpu --limit 2m -- bash tests/escape_probe.sh
cd "$(dirname "$0")/.." || exit 1
set -eu
t=$(mktemp -d /tmp/utw-run.XXXXXX)
echo "Course log $t/log"
cat >"$t/play" <<PLAY
unset DISPLAY
export SDL_VIDEODRIVER=wayland
timeout 50 bash tests/play-escape.sh -nosound +cl_test_cmdfile "$t/cmd" +cl_terrain_probe 1 +developer 1 >"$t/log" 2>&1
swaymsg exit
PLAY
cat >"$t/drive" <<'DRIVE'
set -eu
cd "$1"
send() { echo "$1" >>cmd; sleep "${2:-.6}"; }
until grep -q 'signon 4' log 2>/dev/null; do sleep .2; done
send 'god; notarget; terrain_escape; terrain_probe; con_notifytime 0'
send "setpos 38 470 26 0 90 0; noclip; workshop_tool grapple"
send "+attack" .35
send "-attack"
for mode in original trial; do
    send "$mode; ledge"
    send 'terrain_probe; +forward; +jump' .65
    send 'terrain_probe; -forward; -jump'
    send "echo landed; terrain_probe" .25
    send 'pit' .5
    send 'viewpos; tracepos' .25
    send 'terrain_probe; +attack' .38
    send 'viewpos; entities; terrain_probe' .8
    send 'terrain_probe; -attack'
    send 'crowd'
    send 'terrain_probe; +forward'
    send 'terrain_probe; -forward'
done
# A 100-unit ball at x=900 gives a near face at x=800. Eye starts 1590 then 1610 away.
send 'terrain_fill_at 900 -350 46 100; setpos -790 -350 26 0 0 0; noclip'
send 'echo inside_range; +attack' .35
send 'entities; -attack'
send 'setpos -810 -350 26 0 0 0; noclip'
send 'echo outside_range; +attack' .35
send '-attack; terrain_probe'
send 'setpos 0 -650 130 -30 0 0; workshop_grapple_range 250'
send '+attack'
send 'terrain_probe; -attack; workshop_grapple_range 1600'
send 'ledge; terrain_fill_at 56 0 139 58'
send '+jump; +forward'
send 'terrain_probe; -jump; -forward'
send quit
DRIVE
printf 'output HEADLESS-1 resolution 1280x720\nexec bash %s/play\nexec timeout 45 bash %s/drive %s\n' "$t" "$t" "$t" >"$t/conf"
env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 timeout 60 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
awk '
/Host_Error|Unknown command|^terrain_probe: .* overlap 1/ {bad=1}
/^test command: original/ {trial=0}
/^test command: trial/ {trial=1}
/^escape: grapple hit monster/ {monster=1}
/^escape: grapple fire/ {fire=$NF}
/^escape: grapple first pull/ {if ($NF==fire && trial) instant=1}
/^escape: mantle ok .*glance/ {glance=1}
/^escape: crowd lane eased/ {lane=1}
/^inside_range/ {check=1}
/^outside_range/ {check=2}
/^escape: grapple hit world/ {if(check==1) inside=1; if(check==2) bad=1}
/^escape: grapple miss/ {if(check==2) outside=1}
/^test command: setpos 0 -650 130/ {check=0}
/^test command: ledge; terrain_fill_at/ {roof=1}
/^escape: mantle ok/ {if(roof) bad=1}
/^escape: mantle refused/ {if(roof) blocked=1}
/^landed/ {landing=1}
/^terrain_probe:/ {
    print
    if (landing && trial && $5>60 && $11==1) mantle=1
    if (landing && !trial && $5<35 && $11==1) baseline=1
    landing=0
    if (trial && $4 < -600 && $3>100 && $5>100) pit=1
    if (trial && $4 > 670 && $3>70) crowd=1
}
END {
    print "monster",monster,"instant",instant,"glance",glance,"landed",mantle,"lane",lane,"crowd",crowd,"pit",pit,"inside",inside,"outside",outside,"blocked",blocked
    exit (bad || !(baseline && monster && instant && glance && mantle && lane && crowd && pit && inside && outside && blocked))
}' "$t/log"
