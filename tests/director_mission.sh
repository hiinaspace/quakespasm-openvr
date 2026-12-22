#!/usr/bin/env bash
# Gate test for the spawn director (docs/director.md): a dedicated server on 127.0.0.1 and one headless
# client (as tests/coop_hub_loopback.sh does it), a Karst recipe 7 cave per seed. A player topped up to
# 1000 health is walked along the mission: start, the first survey target, the second, the beacon. At
# each stop the nearby director monsters are "killed" now and then (director_kill), the targets by
# director_kill target0|1, and the beacon is walked to. Then tests/director_check.py reads the
# telemetry file the server wrote and checks it.
#   tests/director_mission.sh [seed ...]       default seeds: 1 20 53
# Environment: DIRECTOR_PORT (default 27970), DIRECTOR_TEST_DIR (scratch, default $TMPDIR or /tmp),
# DIRECTOR_SPEED (host_framerate for a faster than real time server, default 0.05; 0 is real time),
# DIRECTOR_LEVEL (default hard: the check wants three cycles and a swarm at 180 s, which normal is now too restful for),
# DIRECTOR_ARGS (more engine arguments for the server, e.g. "+terrain_director_swarm 0"),
# DIRECTOR_CLIENT_ARGS (more for the client, e.g. "+tel_demo 1"),
# DIRECTOR_MISSION (a hub mission variant, docs/missions.md: vaults runs recipe 6 on drgbox and takes the key after the
# first target; holdout runs recipe 7 on drgbig, where both targets are the drill and the walk holds it).
# Prints PASS or FAIL per seed and the numbers the gate wants.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${DIRECTOR_PORT:-27970}"
seeds=("$@"); [ ${#seeds[@]} -eq 0 ] && seeds=(1 20 53)
T="$(mktemp -d "${DIRECTOR_TEST_DIR:-${TMPDIR:-/tmp}}/director-mission.XXXX")"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; [ -s "$T/clients.pids" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$T/clients.pids"; }
trap cleanup EXIT
fail() { echo "FAIL: $*"; echo "logs: $T"; exit 1; }
wait_for() { local n=0 limit=$(( $3 * 5 )); while [ $n -lt "$limit" ]; do
	[ "$(grep -a -c -E "$2" "$1" 2>/dev/null)" -ge "${4:-1}" ] && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
mkbase() { mkdir -p "$1/id1/maps"; for f in "$repo"/run/id1/*.pak "$repo"/run/id1/progs; do ln -sfn "$(readlink -f "$f")" "$1/id1/$(basename "$f")"; done
	for f in "$repo"/run/id1/maps/*.bsp; do ln -sfn "$(readlink -f "$f")" "$1/id1/maps/$(basename "$f")"; done; }
speed="${DIRECTOR_SPEED:-0.05}"
mission="${DIRECTOR_MISSION:-}"
recipe=7; map=drgbox; mission_args=()
case "$mission" in
	"") ;;
	vaults) recipe=6; mission_args=(+mission_next vaults) ;;
	holdout) map=drgbig; mission_args=(+mission_next holdout) ;;
	*) echo "DIRECTOR_MISSION: vaults or holdout"; exit 2 ;;
esac
fast=(); [ "$speed" != 0 ] && fast=(+host_framerate "$speed" +sys_ticrate .008)

run_seed() {
	local seed="$1"
	local srv="$T/server-$seed.log" fifo="$T/server-$seed.in" base="$T/base-$seed" cl="$T/client-$seed.log"
	mkfifo "$fifo"
	say() { echo "$*" > "$fifo"; }
	# game seconds into the mission, from the server's own clock
	gt() { local before; before="$(grep -a -c 'director: mission time' "$srv")"; say director_status
		wait_for "$srv" 'director: mission time' 8 $((before + 1)) || { echo 0; return; }
		grep -a 'director: mission time' "$srv" | tail -1 | sed -E 's/.*time ([0-9.]+) s.*/\1/'; }
	# until_game <seconds> [kills per round]: keeps the nearest arrivals being killed until the game clock passes
	until_game() { local want="$1" k="${2:-3}" now n=0
		while [ $n -lt 600 ]; do now="$(gt)"; [ "$(awk -v a="$now" -v b="$want" 'BEGIN{print (a>=b)}')" = 1 ] && return 0
			say "director_kill $k"; sleep 1; n=$((n + 1)); done; return 1; }
	mkbase "$base"
	exec 3<> "$fifo"
	( cd "$repo" && exec timeout 1500 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$base" -dedicated 4 \
		-ip 127.0.0.1 -port "$port" "${fast[@]}" +deathmatch 0 +coop 1 +skill 1 +terrain_director_difficulty "${DIRECTOR_LEVEL:-hard}" +terrain_karst "$recipe" +terrain_seed "$seed" \
		+terrain_karst_finale 0 +terrain_jetpack 0 +terrain_vault 0 ${DIRECTOR_ARGS:-} "${mission_args[@]}" +map "$map" < "$fifo" > "$srv" 2>&1 ) &
	pids+=($!)
	wait_for "$srv" "^terrain: seed $seed," 120 || fail "seed $seed: the server did not generate the cave"
	wait_for "$srv" "director: armed" 20 || fail "seed $seed: the director did not arm"
	mkbase "$T/clientbase-$seed"
	cat > "$T/client-$seed.sh" <<J
#!/usr/bin/env bash
cd "$repo"
export SDL_VIDEODRIVER=wayland
unset DISPLAY
timeout 1400 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/clientbase-$seed" -novr -nosound -window \\
	-width 640 -height 360 +name Tester ${DIRECTOR_CLIENT_ARGS:-} +connect 127.0.0.1:$port > "$cl" 2>&1 &
echo \$! >> "$T/clients.pids"
wait
J
	chmod +x "$T/client-$seed.sh"
	printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$T/client-$seed.sh" > "$T/sway-$seed.conf"
	( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
		timeout 1450 sway --unsupported-gpu -c "$T/sway-$seed.conf" > "$T/sway-$seed.log" 2>&1 ) &
	pids+=($!)
	wait_for "$srv" "entered the game" 120 || fail "seed $seed: the client did not join"
	wait_for "$srv" "director: mission started" 30 || fail "seed $seed: the mission never started"
	say "director_test 1"
	# walks the player along the objective field (director_walk), fighting what arrives on the way and at each objective
	walk_to() { local want="$1" n=0 before noroute; noroute="$(grep -a -c 'director_walk: no route' "$srv")"; before="$(grep -a -c 'director_walk: at objective' "$srv")"
		say "director_walk ${WALK_SPEED:-240}"
		while [ $n -lt 400 ]; do
			[ "$(grep -a -c 'director_walk: at objective' "$srv")" -gt "$before" ] && return 0
			[ "$(grep -a -c 'director_walk: no route' "$srv")" -gt "$noroute" ] && { echo "seed $seed: no route to objective $want, jumping"; return 1; }
			say "director_kill 3"; sleep 1; n=$((n + 1)); done; return 1; }
	until_game 25 3 || fail "seed $seed: the game clock did not reach 25 s"
	if [ "$mission" = holdout ]; then
		# the drill: walk there (it starts within 200 units), then hold the area, killing arrivals, until its timer ends
		walk_to 0 || say "mission_goto drill"
		wait_for "$srv" "mission: holdout hold_started" 20 || { say "mission_goto drill"; wait_for "$srv" "mission: holdout hold_started" 10; } ||
			fail "seed $seed: the drill did not start"
		n=0; until grep -a -q "mission: holdout hold_done" "$srv" || [ $n -ge 400 ]; do say "director_kill 3"; sleep 1; n=$((n + 1)); done
		grep -a -q "mission: holdout hold_done" "$srv" || fail "seed $seed: the hold did not finish"
		echo "seed $seed: $(grep -a -c 'mission: holdout hold_stage' "$srv") hold stages, $(grep -a -c 'mission: holdout hold_stalled' "$srv") stalls, $(grep -a 'mission: holdout' "$srv" | tail -1)"
	else
	walk_to 0 || say "director_goto target0" # no walking route (the grid has no jetpack): jump the last way
	now="$(gt)"; until_game "$(awk -v a="$now" 'BEGIN{print a + 25}')" 3
	say "director_kill target0"; [ "$mission" = vaults ] && { sleep 1; say "mission_key"; } # the key to the warded second target
	now="$(gt)"; until_game "$(awk -v a="$now" 'BEGIN{print a + 8}')" 3
	walk_to 1 || say "director_goto target1" # no walking route (the grid has no jetpack): jump the last way
	now="$(gt)"; until_game "$(awk -v a="$now" 'BEGIN{print a + 25}')" 3
	say "director_kill target1"; now="$(gt)"; until_game "$(awk -v a="$now" 'BEGIN{print a + 8}')" 3
	[ "$mission" = vaults ] && echo "seed $seed: $(grep -a 'mission: vaults' "$srv" | grep -v 'key not' | sed 's/mission: vaults //' | tr '\n' ';')"
	fi
	until_game "${HOLD_UNTIL:-235}" 3
	walk_to 2 || echo "seed $seed: the walk to the beacon gave up"
	grep -a -q "Karst Survey complete" "$srv" || say "director_goto beacon"
	wait_for "$srv" "Karst Survey complete" 60 || fail "seed $seed: the mission did not complete"
	wait_for "$srv" "director: mission ended" 30 || fail "seed $seed: no footer"
	local file; file="$(grep -a 'director: mission started' "$srv" | sed -E 's/.*telemetry in //')"
	grep -a "Karst Survey complete" "$srv" | head -1
	say "sv_framestats"; sleep 1 # mean, p99 and worst server frame of the run (docs/telemetry.md)
	grep -a "sv_framestats:" "$srv" | tail -1
	say "quit"; sleep 2
	python3 -I "$repo/tests/director_check.py" "$file" --label "seed $seed" || { echo "FAIL: seed $seed (check above); logs $T"; return 1; }
	for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; pids=()
	[ -s "$T/clients.pids" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$T/clients.pids"; : > "$T/clients.pids"
	exec 3>&-
	sleep 3
	return 0
}
status=0
for s in "${seeds[@]}"; do run_seed "$s" || status=1; done
[ $status = 0 ] && echo "PASS: director mission, seeds ${seeds[*]}; logs $T" || echo "FAIL: logs $T"
exit $status
