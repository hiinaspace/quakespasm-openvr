#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d /tmp/utw-duel.XXXXXX)
echo "Logs and screenshots in $t"
export t port=${1:-27978} engine=$PWD/build-drg/vkquake
for who in server A B; do
    mkdir -p "$t/$who/id1"
    ln -s "$PWD"/run/id1/{pak0.pak,maps,progs,gfx,textures} "$t/$who/id1/"
done
mkfifo "$t/in"
exec 3<>"$t/in"
timeout 115 stdbuf -oL "$engine" -basedir "$t/server" -dedicated 4 -ip 127.0.0.1 -port "$port" \
    +developer 1 +sys_ticrate .02 +deathmatch 0 +coop 1 +skill 1 +terrain_escape 1 +duel_wait_beacons 0 +duel_health .1 +map giant_duel <"$t/in" >"$t/server.log" 2>&1 &
server=$!
trap 'echo quit >&3; wait "$server" || true' EXIT
cat >"$t/test" <<'EOF'
set -eu
unset DISPLAY
export SDL_VIDEODRIVER=wayland
trap 'swaymsg exit || true' EXIT
waitfor(){
    for _ in {1..160}; do
        if grep -aq "$2" "$t/$1.log"; then return; fi
        sleep .25
    done
    echo "Timeout: $1 $2"
    exit 1
}
send(){ echo "$2" >> "$t/$1.cmd"; sleep .35; }
for who in A B; do
    timeout 105 stdbuf -oL "$engine" -basedir "$t/$who" -novr -nosound -window -width 1280 -height 720 \
        +con_notifytime 0 +v_centerspeed 0 +mlook +name "Rider$who" +cl_test_cmdfile "$t/$who.cmd" +cl_terrain_probe 1 +cl_objective_debug 1 \
        +connect 127.0.0.1:$port >"$t/$who.log" 2>&1 &
    waitfor "$who" 'probe: map giant_duel signon 4'
done
for who in A B; do send "$who" god; done
waitfor server 'exposed knees'
for who in A B; do
    send "$who" screenshot
done
waitfor server 'raid players 2 tier'
waitfor server '2 players, sockets x0.17'
send A 'setpos -1500 -1650 612 0 90 0;noclip;impulse 7'
send B 'setpos -1500 1650 612 0 270 0;noclip;impulse 7'
echo 'giant_aim 0 1' > "$t/in"
echo 'giant_aim 1 2' > "$t/in"
sleep .25
send A '+attack'
send B '+attack'
waitfor server 'socket 0 broken'
waitfor server 'socket 1 broken'
send A '-attack'
send B '-attack'
waitfor A 'Next: arms'
waitfor B 'Next: arms'
waitfor server "broke Santa's chainsaw"
send A noclip
for _ in {1..12}; do # Santa keeps moving: stay with the cross
    echo 'giant_goto repair 1 1' > "$t/in"
    sleep .4
done
waitfor server 'repaired 1'
echo 'giant_defeat' > "$t/in"
for who in A B; do
    waitfor "$who" 'Santa wins'
done
waitfor server 'floor rupture'
sleep 5
for who in A B; do
    send "$who" screenshot
    send "$who" quit
done
touch "$t/pass"
EOF
printf 'output HEADLESS-1 resolution 2560x720\nexec bash %s/test >%s/drive.log 2>&1\n' "$t" "$t" > "$t/conf"
env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 timeout 110 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
cat "$t/drive.log"
grep -aE '^rig:|^duel:' "$t/server.log"
[[ -f "$t/pass" ]]
echo 'PASS: two real shooters, raid, shared repair on Santa and forced finale into freefall'
