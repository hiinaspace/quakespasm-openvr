#!/usr/bin/env bash
# Loopback check of the hub's start loadout (terrain_hub_loadout, sv_hub.c): a dedicated coop server on
# 127.0.0.1 and two headless clients in one headless sway session, as tests/coop_hub_loopback.sh.
#   tests/coop_loadout_loopback.sh [port]        port defaults to 27963
# Steps, each checked from the server's hub_loadout lines:
#   a  the server is on the hub; A and B join
#   b  on the hub A is given the rocket launcher and 30 rockets (what used to leak into the next cave)
#   c  hub_portal karst_new: both start mission 1 with exactly the start loadout (axe, shotgun, 25 shells)
#   d  in the mission A is given the grenade launcher, is killed (tel_hurt) and respawns: the launcher is kept
#   e  karst_finish, back on the hub (A may still hold the launcher there)
#   f  a second karst_new: both start mission 2 with exactly the start loadout again; the workshop tools are
#      there (workshop_info lists the platform gun's clip and the flares)
# Prints PASS or FAIL with the reason. Run it through local-job. Logs go to $HUB_TEST_DIR (default $TMPDIR, else
# /tmp) under coop-loadout-loopback.XXXX.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${1:-27963}"
T="$(mktemp -d "${HUB_TEST_DIR:-${TMPDIR:-/tmp}}/coop-loadout-loopback.XXXX")"
srv="$T/server.log"
fifo="$T/server.in"
mkfifo "$fifo"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; [ -s "$T/clients.pids" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$T/clients.pids"; }
trap cleanup EXIT
fail() { echo "FAIL: $*"; echo "logs: $T"; exit 1; }
say() { echo "$*" > "$fifo"; }
tell() { echo "$2" >> "$T/cmd$1.txt"; }
wait_for() { local n=0 limit=$(( $3 * 5 )); while [ $n -lt "$limit" ]; do
	[ "$(grep -a -c -E "$2" "$1" 2>/dev/null)" -ge "${4:-1}" ] && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
last() { grep -a -E "$2" "$1" | tail -1; }
mkbase() { mkdir -p "$1/id1/maps"; for f in "$repo"/run/id1/*.pak "$repo"/run/id1/progs; do ln -sfn "$(readlink -f "$f")" "$1/id1/$(basename "$f")"; done
	for f in "$repo"/run/id1/maps/*.bsp; do ln -sfn "$(readlink -f "$f")" "$1/id1/maps/$(basename "$f")"; done; }
cl() { last "$T/client$1.log" '^probe:' | sed -E 's/^probe: map (\S+) signon ([0-9-]+) client ([0-9a-f]+) ops ([0-9]+).*/\1 \2 \3 \4/' \
	| awk -v f="$2" 'BEGIN{i["map"]=1;i["signon"]=2;i["hash"]=3;i["ops"]=4}{print $(i[f])}'; }
on_map() { # <label> <map>: both clients on it with signon 4
	local c n
	for c in A B; do
		n=0; while [ $n -lt 300 ]; do [ "$(cl $c map)" = "$2" ] && [ "$(cl $c signon)" = 4 ] && break; sleep 0.2; n=$((n + 1)); done
		[ $n -lt 300 ] || fail "$1: client $c is not on $2 ($(cl $c map) signon $(cl $c signon))"
	done
}
# loadout <player>: that player's latest hub_loadout line (asks the server first)
loadout() { local before; before="$(grep -a -c "hub_loadout: map .* player $1 " "$srv")"; say "hub_loadout"
	wait_for "$srv" "hub_loadout: map .* player $1 " 5 $((before + 1)) || return 1
	last "$srv" "hub_loadout: map .* player $1 "; }
START='weapons axe,shotgun weapon 1 shells 25 nails 0 rockets 0 cells 0 health 100'
start_loadout() { # <label>: both players hold exactly the start loadout on drgbox
	local p line
	for p in 1 2; do
		line="$(loadout $p)"
		case "$line" in *"map drgbox player $p $START") ;; *) fail "$1: player $p is not on the start loadout: '$line'" ;; esac
	done
	echo "  $(loadout 1)"; echo "  $(loadout 2)"
}

mkbase "$T/server"
exec 3<> "$fifo"
( cd "$repo" && exec timeout 700 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/server" -dedicated 4 \
	-ip 127.0.0.1 -port "$port" +sys_ticrate .02 +deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub \
	+terrain_hub_dwell 2 +map workhub < "$fifo" > "$srv" 2>&1 ) &
pids+=($!)
wait_for "$srv" "hub: portal karst_new" 120 || fail "a: server did not reach the hub"
mkbase "$T/clientA"; mkbase "$T/clientB"; : > "$T/cmdA.txt"; : > "$T/cmdB.txt"
cat > "$T/clients.sh" <<J
#!/usr/bin/env bash
cd "$repo"
export SDL_VIDEODRIVER=wayland
unset DISPLAY
start() {
	timeout 650 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/client\$1" -novr -nosound -window \\
		-width 640 -height 360 +name "Player\$1" +cl_terrain_probe 1 +cl_test_cmdfile "$T/cmd\$1.txt" +connect 127.0.0.1:$port > "$T/client\$1.log" 2>&1 &
	echo \$! >> "$T/clients.pids"
}
start A; sleep 3; start B
wait
J
chmod +x "$T/clients.sh"
printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$T/clients.sh" > "$T/sway.conf"
( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
	timeout 680 sway --unsupported-gpu -c "$T/sway.conf" > "$T/sway.log" 2>&1 ) &
pids+=($!)
wait_for "$srv" "entered the game" 120 2 || fail "a: two clients did not join the hub"
on_map a workhub
echo "ok a: server on the hub, A and B joined"

tell A "give 7"; tell A "give r 30"
n=0; while [ $n -lt 20 ]; do case "$(loadout 1)" in *rocketlauncher*) break ;; esac; sleep 0.5; n=$((n + 1)); done
case "$(loadout 1)" in *"map workhub"*rocketlauncher*"rockets 30"*) ;; *) fail "b: give did not reach the server: '$(loadout 1)'" ;; esac
echo "ok b: on the hub A holds $(loadout 1 | sed -E 's/.*(weapons \S+).*/\1/')"

say "hub_portal karst_new"
wait_for "$srv" "hub: start loadout for the new level" 30 1 || fail "c: no start loadout applied ($(last "$srv" 'hub:'))"
on_map c drgbox
wait_for "$srv" "director: mission started" 90 1 || true
start_loadout c
echo "ok c: mission 1 (seed $(last "$srv" 'hub: new Karst cave' | sed -E 's/.*seed ([0-9]+).*/\1/')) starts both on the start loadout"

tell A "give 6"; tell A "give r 10"
n=0; while [ $n -lt 20 ]; do case "$(loadout 1)" in *grenadelauncher*) break ;; esac; sleep 0.5; n=$((n + 1)); done
case "$(loadout 1)" in *grenadelauncher*) ;; *) fail "d: give 6 did not reach the server" ;; esac
say "director_test 0"
say "tel_hurt 0 5000"
n=0; while [ $n -lt 25 ]; do case "$(loadout 1)" in *"health "-*|*"health 0") break ;; esac; sleep 0.4; n=$((n + 1)); done
echo "  dead: $(loadout 1)"
sleep 11
for i in 1 2 3 4 5 6; do tell A "+attack"; sleep 0.5; tell A "-attack"; sleep 0.5; done
n=0; while [ $n -lt 20 ]; do case "$(loadout 1)" in *"health "[1-9]*) break ;; esac; sleep 0.5; n=$((n + 1)); done
line="$(loadout 1)"
case "$line" in *"health "[1-9]*) ;; *) fail "d: A did not respawn: '$line'" ;; esac
case "$line" in *grenadelauncher*) ;; *) fail "d: the grenade launcher picked up in the mission was lost on respawn: '$line'" ;; esac
echo "ok d: after a death in the mission A keeps the grenade launcher: $line"

say "karst_finish"
wait_for "$srv" "hub: back to workhub" 90 || fail "e: no return to the hub ($(last "$srv" 'hub:'))"
on_map e workhub
echo "ok e: back on the hub: $(loadout 1)"

say "hub_portal karst_new"
wait_for "$srv" "hub: start loadout for the new level" 30 2 || fail "f: no start loadout applied the second time"
on_map f drgbox
wait_for "$srv" "director: mission started" 90 2 || true
start_loadout f
say "workshop_info"
wait_for "$srv" "workshop_info: player 1 " 10 || fail "f: no workshop_info"
w="$(last "$srv" 'workshop_info: player 1 ')"
case "$w" in *"clip "[1-9]*"flares "[1-9]*) ;; *) fail "f: the workshop tools are missing: '$w'" ;; esac
echo "ok f: mission 2 (seed $(last "$srv" 'hub: new Karst cave' | sed -E 's/.*seed ([0-9]+).*/\1/')) starts both on the start loadout; tools: $w"
echo "PASS: hub loadout leak blocked, mission weapon kept through a death, second mission on the start loadout; logs in $T"
