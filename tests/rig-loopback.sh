#!/usr/bin/env bash
# nix develop -c bash tests/rig-loopback.sh [port] after building the rig BSP.
# Dedicated server, two native headless clients. Script the aim and fire buttons,
# never the objective state. One player rides, the other completes the line.
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d /tmp/utw-rig.XXXXXX)
echo "Logs and screenshots in $t"
export t port=${1:-27977} engine=$PWD/build-drg/vkquake
for who in server A B; do
    mkdir -p "$t/$who/id1"
    ln -s "$PWD"/run/id1/{pak0.pak,maps,progs} "$t/$who/id1/"
done
mkfifo "$t/in"
exec 3<>"$t/in"
timeout 95 stdbuf -oL "$engine" -basedir "$t/server" -dedicated 4 -ip 127.0.0.1 -port "$port" \
    +developer 1 +sys_ticrate .02 +deathmatch 0 +coop 1 +skill 1 +terrain_escape 1 +map giant_rig <"$t/in" >"$t/server.log" 2>&1 &
server=$!
trap 'echo quit >&3; wait "$server" || true' EXIT
cat >"$t/test" <<'EOF'
set -eu
unset DISPLAY
export SDL_VIDEODRIVER=wayland
trap 'swaymsg exit || true' EXIT
waitfor(){
    for _ in {1..100}; do
        if grep -aq "$2" "$t/$1.log"; then return; fi
        sleep .25
    done
    echo "Timeout: $1 $2"
    exit 1
}
send(){ echo "$2" >> "$t/$1.cmd"; sleep .35; }
for who in A B; do
    timeout 80 stdbuf -oL "$engine" -basedir "$t/$who" -novr -nosound -window -width 1280 -height 720 \
        +con_notifytime 0 +v_centerspeed 0 +mlook +name "Rider$who" +cl_test_cmdfile "$t/$who.cmd" +cl_terrain_probe 1 +cl_objective_debug 1 \
        +connect 127.0.0.1:$port >"$t/$who.log" 2>&1 &
    waitfor "$who" 'probe: map giant_rig signon 4'
done
send B 'setpos 1100 -1580 540 -11 90 0;noclip;impulse 71'
send A 'setpos 1190 -1150 540 -46 181 0;noclip;impulse 71'
sleep 2
echo 'giant_info' > "$t/in"
echo 'giant_aim 0 1' > "$t/in"
sleep .25
send A 'viewpos;+attack'
waitfor server 'rig: Hand caught'
send A '-attack'
echo 'giant_aim 1 2' > "$t/in"
sleep .25
send B 'viewpos;+attack'
waitfor server 'rig: Santa has the line'
send B '-attack;impulse 3'
send A 'setpos 1720 -1320 540 -24 155 0;noclip;impulse 3'
sleep 4
send A screenshot
send B 'setpos 1370 -704 548 0 315 0;noclip'
waitfor server 'rig: raid players 2 spawned 2'
for who in A B; do
    waitfor "$who" 'Titan down!'
    send "$who" quit
done
grep -aq 'rig: rider 1 seated' "$t/server.log"
grep -aq 'rig: operator 2 attached' "$t/server.log"
touch "$t/pass"
EOF
printf 'output HEADLESS-1 resolution 2560x720\nexec bash %s/test >%s/drive.log 2>&1\n' "$t" "$t" > "$t/conf"
env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 timeout 90 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
cat "$t/drive.log"
grep -a '^rig:' "$t/server.log"
[[ -f "$t/pass" && $(grep -ac '^rig: Hand caught' "$t/server.log") == 1 && $(grep -ac '^rig: Santa has' "$t/server.log") == 1 ]]
echo 'PASS: shared latch, scaled raid and both clients saw the fall'
