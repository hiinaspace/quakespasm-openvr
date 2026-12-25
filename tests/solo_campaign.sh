#!/usr/bin/env bash
# Plays the single-player campaign headlessly the way a player starts it: the engine with -game utw and nothing
# else, New Game picked in the menu with key presses, two missions, a save, a fresh start of the engine that loads
# it, the boss, a death in the boss fight, the victory, the whole credits and the way back to the workshop.
#   tests/solo_campaign.sh [install folder]     a standalone folder (Packaging/utw/make-standalone.sh, plus id1/pak0.pak);
#                                               default: this checkout's build and run/id1
# Missions are finished with console commands; nobody fights. Screenshots and logs stay in the printed folder.
set -euo pipefail
cd "$(dirname "$0")/.."
repo=$PWD
t=$(mktemp -d "${UTW_TEST_DIR:-/tmp}/solo-campaign.XXXXXX")
echo "Logs and screenshots in $t"
if [[ $# -ge 1 ]]; then
	cp -rs "$(realpath "$1")" "$t/game"
	run="${UTW_RUN:-} $t/game/quakespasm-openvr"
else
	mkdir -p "$t/game/id1" "$t/game/utw"
	ln -s "$(realpath run/id1/pak0.pak)" "$t/game/id1/"
	for f in maps progs gfx textures; do ln -s "$(realpath run/id1/$f)" "$t/game/utw/"; done
	cp Packaging/utw/game/* "$t/game/utw/"
	run="$repo/build-drg/vkquake"
fi
cat >"$t/play" <<EOF
cd "$t/game"
unset DISPLAY
export SDL_VIDEODRIVER=wayland
for n in 1 2; do
    : >"$t/cmd\$n"
    timeout 240 stdbuf -oL $run -basedir "$t/game" -game utw -novr -window -width 1280 -height 720 -nosound \
        +cl_test_cmdfile "$t/cmd\$n" >"$t/log\$n" 2>&1
    echo "exit \$?" >>"$t/log\$n"
done
swaymsg exit
EOF
cat >"$t/drive" <<'EOF'
set -eu
cd "$1"
n=1
send(){ echo "$1" >>cmd$n; sleep .5; }
count(){ grep -ac -- "$1" log$n 2>/dev/null || true; }
waitfor(){ # text, how many times it must be in the log, seconds
    for ((i = 0; i < ${3:-60} * 5; i++)); do
        if [[ $(count "$1") -ge ${2:-1} ]]; then return; fi
        if grep -aqE "QUAKE ERROR|Host_Error|^exit " log$n 2>/dev/null; then break; fi
        sleep .2
    done
    echo "FAIL: no \"$1\" x${2:-1} in log$n"; tail -15 log$n; send quit; n=2; sleep 2; send quit; exit 1
}
press(){ wtype -s 400 -P "$1" -s 150 -p "$1" -s 200; sleep .8; } # a compositor needs a moment to take the new keyboard
shot(){ grim "$1.png"; }
sleep 7; shot menu
press Return; shot menu-single; press Return
waitfor 'hub: portal drill_easy'
sleep 5; shot hub
send 'god'
for m in 1 2; do
    send 'hub_portal drill_easy'
    waitfor 'hub: this level was entered from the hub' $m
    sleep 9; shot "cave$m"
    send 'save incave'
    waitfor "Can't save during a mission" $m
    send 'karst_finish'
    waitfor "hub: mission $m complete"
    waitfor 'hub: back to workhub' $m
    waitfor 'hub: portal drill_easy' $((m + 1))
    sleep 4
done
send 'save s0' # the first slot of the Load menu
sleep 3
send quit
waitfor '^exit ' 1 150
n=2
sleep 7
press Return; press Down; press Return; shot menu-load; press Return
waitfor 'hub: portal drill_easy'
sleep 5; shot loaded
send 'hub_portal titan'
waitfor 'hub: Glacier Titan unlocked'
waitfor 'hub: this level was entered from the hub'
sleep 6
send 'kill'
sleep 4
press space; press Return
waitfor 'hub: this level was entered from the hub' 2 25
waitfor 'Light beacons: 0/3' 2 # commands sent while the level loads are lost, and the monsters are quick
send 'god' # the kill below queues a restart only for a living player
waitfor 'godmode ON'
sleep 3
# Down at the last blow, with the restart that a death queues still pending: still sees the credits.
dead=$(count 'already dead'); printf 'kill\ngiant_defeat\n' >>cmd$n; sleep .5
waitfor 'gets up for the fall'
if [[ $(count 'already dead') -gt $dead ]]; then echo 'FAIL: dead before the last blow, nothing tested'; send quit; exit 1; fi
waitfor 'duel: floor rupture'
date +%s.%N >fall
for ((s = 0; s < 110; s++)); do
    shot "$(printf credits%03d "$s")"
    if [[ $(count 'hub: back to workhub') -ge 1 ]]; then break; fi
    sleep .9
done
date +%s.%N >back
waitfor 'hub: portal drill_easy' 2
sleep 5; shot home
echo "credits: $(echo "$(cat back) $(cat fall)" | awk '{printf "%.0f", $1 - $2}') seconds from the fall to the way back"
echo PASS
send quit
EOF
printf 'output HEADLESS-1 resolution 1280x720\nexec bash %s/play\nexec timeout 460 bash %s/drive %s >%s/drive.log 2>&1\n' "$t" "$t" "$t" "$t" >"$t/conf"
env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 timeout 480 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1 || true
cat "$t/drive.log"
grep -aqx PASS "$t/drive.log"
