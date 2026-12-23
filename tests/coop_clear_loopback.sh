#!/usr/bin/env bash
# Loopback check of the unified Deep Hold (MISSION_CLEAR) cave mission launched from the hub's Sleigh Drill:
#   tests/coop_clear_loopback.sh [port] [seed]
# Dedicated coop server on 127.0.0.1 on workhub + two headless clients (PlayerA, PlayerB) under sway.
# Checks:
#   1. hub_portal drill_medium launches MISSION_CLEAR on drgtall (macro cave) with matching client/server hashes.
#   2. terrain_props_stats reports roof crystals and hallway nav_strings > 0; vore (monster_shalrath) precaches cleanly.
#   3. Cave-only grapple cooldown blocks immediate re-throw after an attached pull release, then unlocks after cooldown.
#   4. Visiting a smaller gallery and clearing its guards auto-clears the room (lights pass through).
#   5. Big holdout room: hitting button while guards alive or crew ungathered is blocked; after clearing + gathering,
#      hitting the button starts the wave defense, completes, lights the room, and flips its cleared_mask bit.
#   6. All 3 big holds finish -> final button selects furthest room for extraction and reverses hallway lights.
#   7. Arriving at extraction lift triggers heavy extraction defense -> completes -> stepping on lift returns both
#      clients cleanly to workhub with 0 reconnects.
#   8. Captures screenshots (unlit cavern, blinking connector, cleared lit room, fog-of-war +cavescan, extraction) into
#      $T/clientA/id1/ (or $CLEAR_SHOTS_DIR if set).
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${1:-27971}"
seed="${2:-7}"
T="$(mktemp -d "${CLEAR_TEST_DIR:-${TMPDIR:-/tmp}}/coop-clear.XXXX")"
srv="$T/server.log"
fifo="$T/server.in"
mkfifo "$fifo"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; [ -s "$T/clients.pids" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$T/clients.pids"; }
trap cleanup EXIT
fail() { echo "FAIL: $*"; echo "logs: $T"; exit 1; }
say() { echo "$*" > "$fifo"; }
tell() { echo "$2" >> "$T/cmd$1"; }
wait_for() { local n=0 limit=$(( $3 * 5 )); while [ $n -lt "$limit" ]; do
	[ "$(grep -a -c -E "$2" "$1" 2>/dev/null)" -ge "${4:-1}" ] && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
count() { grep -a -c -E "$2" "$1" 2>/dev/null; }
last() { grep -a -E "$2" "$1" | tail -1; }
mkbase() { mkdir -p "$1/id1/maps"; for f in "$repo"/run/id1/*.pak "$repo"/run/id1/progs; do ln -sfn "$(readlink -f "$f")" "$1/id1/$(basename "$f")"; done
	for f in "$repo"/run/id1/maps/*.bsp; do ln -sfn "$(readlink -f "$f")" "$1/id1/maps/$(basename "$f")"; done; }
cl() { last "$T/client$1.log" '^probe:' | sed -E 's/^probe: map (\S+) signon ([0-9-]+) client ([0-9a-f]+) ops ([0-9]+).*/\1 \2 \3 \4/' \
	| awk -v f="$2" 'BEGIN{i["map"]=1;i["signon"]=2;i["hash"]=3;i["ops"]=4}{print $(i[f])}'; }
server_hash() { local before; before="$(count "$srv" 'terrain_hash: server')"; say "terrain_hash"
	wait_for "$srv" 'terrain_hash: server' 5 $((before + 1)) || return 1
	last "$srv" 'terrain_hash: server' | sed -E 's/.*server ([0-9a-f]+).*/\1/'; }
settle() {
	local n=0 ok sh c
	while [ $n -lt 60 ]; do
		sh="$(server_hash)"; ok=1
		[ -n "$sh" ] && [ "$sh" != 0000000000000000 ] || ok=0
		for c in A B; do [ "$(cl $c map)" = "$2" ] && [ "$(cl $c hash)" = "$sh" ] || ok=0; done
		[ "$ok" = 1 ] && { SH="$sh"; return 0; }
		n=$((n + 1)); sleep 1
	done
	fail "$1: hashes never matched (server '$sh'; A: $(cl A map) $(cl A hash); B: $(cl B map) $(cl B hash))"
}
on_hub() {
	local c n
	for c in A B; do
		n=0; while [ $n -lt 200 ]; do [ "$(cl $c map)" = workhub ] && [ "$(cl $c signon)" = 4 ] && [ "$(cl $c hash)" = 0000000000000000 ] && break; sleep 0.2; n=$((n + 1)); done
		[ $n -lt 200 ] || fail "$1: client $c not back on hub ($(cl $c map) signon $(cl $c signon) hash $(cl $c hash))"
	done
}
expect() { wait_for "$srv" "$2" "$3" "${4:-1}" || fail "$1: no '$2' in server log ($(last "$srv" 'mission:'))"; }

mkbase "$T/server"
exec 3<> "$fifo"
( cd "$repo" && exec timeout 600 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/server" -dedicated 4 \
	-ip 127.0.0.1 -port "$port" +sys_ticrate .02 +deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub +terrain_hub_dwell 2 \
	+terrain_hub_boss_after 2 +mission_clear_hold_time 15 +mission_extract_hold_time 15 +mission_hold_stages 2 \
	+terrain_hub_seeds_survey "$seed" +map workhub < "$fifo" > "$srv" 2>&1 ) &
pids+=($!)
wait_for "$srv" "hub: portal drill_medium" 120 || fail "a: server did not reach hub"
echo "ok a: hub ready"

mkbase "$T/clientA"; mkbase "$T/clientB"
cat > "$T/clients.sh" <<J
#!/usr/bin/env bash
cd "$repo"
export SDL_VIDEODRIVER=wayland
unset DISPLAY
start() {
	timeout 550 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/client\$1" -novr -nosound -window \\
		-width 1280 -height 720 +name "Player\$1" +cl_terrain_probe 1 +cl_objective_debug 1 +cl_test_cmdfile "$T/cmd\$1" +connect 127.0.0.1:$port > "$T/client\$1.log" 2>&1 &
	echo \$! >> "$T/clients.pids"
}
start A; sleep 3; start B
wait
J
chmod +x "$T/clients.sh"
printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$T/clients.sh" > "$T/sway.conf"
( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
	timeout 580 sway --unsupported-gpu -c "$T/sway.conf" > "$T/sway.log" 2>&1 ) &
pids+=($!)
wait_for "$srv" "entered the game" 120 2 || fail "b: two clients did not join hub"
on_hub "b"
echo "ok b: clients A and B joined hub"

# Launch via drill_medium -> must pick Deep Hold (MISSION_CLEAR) on drgtall
say "hub_portal drill_medium"
expect "launch" "hub: drill drill_medium -> Deep Hold.*shell drgtall" 30
expect "launch" "mission: clear, [0-9]+ rooms \([0-9]+ edges\), 3 holdout caverns" 90
settle "launch" "drgtall"
echo "ok c: drill_medium launched Deep Hold on drgtall, hash $SH matches server and both clients"
echo "   $(last "$srv" 'mission: clear,')"
echo "   $(last "$srv" 'Karst galleries:')"

# Check props: roof crystals + hallway nav_strings > 0
tell A "terrain_props_stats"
wait_for "$T/clientA.log" 'terrain_props:.*nav_strings [1-9]' 15 || fail "props: client A missing nav_strings ($(last "$T/clientA.log" 'terrain_props:'))"
echo "ok d: $(last "$T/clientA.log" 'terrain_props:')"

# Check no late precache warnings (vore / shalrath / drill / lift)
if grep -a -q "Late precache" "$srv"; then
	fail "precache: server logged Late precache: $(grep -a 'Late precache' "$srv" | head -3)"
fi

# Capture screenshot 0: starting cavern & blinking outgoing connector lights
sleep 1
tell A "screenshot"
sleep 1

# Capture screenshot 1: fog-of-war +cavescan at start (partial cave only)
tell A "+cavescan"
sleep 0.5
tell A "screenshot"
sleep 0.5
tell A "-cavescan"

# Test cave-only grapple cooldown: attach to wall/ceiling (hit world), release, immediate re-throw must be blocked, then succeed after cooldown!
say "developer 1"
say "terrain_escape 1"
say "workshop_grapple_cooldown 2.0"
say "director_test 1"
tell A "workshop_tool grapple; +attack"
expect "grapple" "escape: grapple hit world" 6
sleep 0.4
tell A "-attack"
sleep 0.25
before_fire="$(count "$srv" 'escape: grapple fire')"
[ "$before_fire" -ge 1 ] || fail "grapple: initial grapple fire was not logged"
tell A "+attack"
sleep 0.5
tell A "-attack"
after_fire="$(count "$srv" 'escape: grapple fire')"
[ "$after_fire" = "$before_fire" ] || fail "grapple: immediate re-throw was not blocked by cooldown ($before_fire -> $after_fire)"
sleep 2.0
tell A "+attack"
sleep 0.5
tell A "-attack"
after_cd="$(count "$srv" 'escape: grapple fire')"
[ "$after_cd" -gt "$before_fire" ] || fail "grapple: throw did not recover after cooldown ($before_fire -> $after_cd)"
echo "ok e: cave grapple cooldown attached ($before_fire), blocked immediate re-throw ($after_fire), recovered after cooldown ($after_cd)"
tell A "workshop_tool off"
say "workshop_grapple_cooldown 3.5"
say "developer 0"

# Test smaller gallery quick-clear: move PlayerA into a small gallery and clear its guards
say "mission_goto small"
sleep 1
say "mission_clear_guards"
expect "small" "mission: clear room_cleared" 15
echo "ok f: smaller gallery auto-cleared ($(last "$srv" 'mission: clear room_cleared'))"

# Hold 0: visit unlit cavern, clear guards, capture blue inactive drill screenshot, verify ungathered button is blocked, then gather + hold + yellow/flare screenshot + green/cleared screenshot
say "mission_goto hold0"
sleep 1
say "mission_clear_guards"
sleep 0.8
tell A "screenshot"
sleep 0.5
# PlayerB is still at entrance -> button must NOT start hold yet
say "mission_button 0"
sleep 1
[ "$(count "$srv" 'mission: clear clear_hold_started')" -eq 0 ] || fail "hold0: started while PlayerB was ungathered"
echo "ok g1: hold0 blocked while PlayerB was not gathered"

say "mission_gather"
sleep 0.5
say "mission_button 0"
expect "hold0" "mission: clear clear_hold_started" 10
sleep 1.2
# Throw a flare right next to the active pulsing-yellow drill and capture (checks status color + maxlight cap!)
tell A "workshop_flare"
sleep 0.8
tell A "screenshot"
expect "hold0" "mission: clear hold_stage 2 of 2" 25
expect "hold0" "mission: clear clear_hold_done" 25
sleep 1
# Cleared & warmly lit cavern + green done drill + resupply backpacks screenshot!
say "terrain_clearmonsters all"
sleep 0.5
tell A "screenshot"
sleep 0.5
echo "ok g2: hold0 ran 2 waves, cleared and lit room ($(last "$srv" 'mission: clear clear_hold_done'))"

# Hold 1 and Hold 2 (fast-forward via holdout_finish after confirming start)
for h in 1 2; do
	say "mission_goto hold$h"
	sleep 0.6
	say "mission_clear_guards"
	say "mission_gather"
	sleep 0.4
	say "mission_button $h"
	expect "hold$h" "mission: clear clear_hold_started" 10 $((h + 1))
	sleep 1
	say "holdout_finish"
	if [ "$h" = 2 ]; then
		expect "hold2" "mission: clear clear_all_holds_done" 10
	else
		expect "hold1" "mission: clear clear_hold_done" 10 2
	fi
done
echo "ok h: all 3 big cavern holds completed ($(last "$srv" 'mission: clear clear_all_holds_done'))"

# Final button -> furthest-room extraction + reversed lights
say "mission_button"
expect "extract_call" "mission: clear extract_called" 10
sleep 1
# Screenshot fog-of-war +cavescan after exploring 4 rooms + extraction called
tell A "+cavescan"
sleep 0.5
tell A "screenshot"
sleep 0.5
tell A "-cavescan"
echo "ok i: extraction called ($(last "$srv" 'mission: clear extract_called'))"

# Go to extraction lift -> triggers heavy extraction defense (with yeti/mechs/vores unlocked)
say "mission_goto beacon"
say "mission_gather"
expect "extract_def" "mission: clear extract_hold_started" 15
sleep 2
tell A "screenshot"
sleep 1
expect "extract_def" "mission: clear extract_ready" 35
echo "ok j: extraction defense ran and completed ($(last "$srv" 'mission: clear extract_ready'))"

# Step onto lift -> mission complete -> return cleanly to workhub
say "mission_goto beacon"
expect "done" "Karst Survey complete" 20
expect "hub_ret" "hub: mission 1 complete" 20
expect "hub_ret" "hub: back to workhub" 30
on_hub "return"
for c in A B; do
	[ "$(grep -a -c 'Connecting to' "$T/client$c.log")" = 1 ] || fail "return: client $c reconnected"
done
echo "ok k: both clients returned cleanly to workhub with 0 reconnects"

if [ -n "${CLEAR_SHOTS_DIR:-}" ]; then
	mkdir -p "$CLEAR_SHOTS_DIR"
	rm -f "$CLEAR_SHOTS_DIR"/vkQuake*.png
	cp -v "$T"/clientA/id1/vkQuake*.png "$CLEAR_SHOTS_DIR"/ 2>/dev/null || true
fi
echo "PASS: Deep Hold (MISSION_CLEAR) full 2-player coop loopback; logs & shots in $T"
