#!/usr/bin/env bash
# Loopback check of the hub's mission variants (docs/missions.md): a dedicated coop server on 127.0.0.1 on the
# hub map with terrain_hub_boss_after 2, and two headless clients (sway, as tests/coop_hub_loopback.sh).
#   tests/coop_variants_loopback.sh [port] [variant ...]     port 27964, variants vaults holdout worm
# For each variant, in one server session, checked from the logs:
#   p  hub_portal <variant>_new takes both clients to the variant's shell map; client and server cave hashes match
#   o  the objective runs through its own mechanics, driven by test commands:
#        vaults   the warded guardian survives director_kill; director_kill target0 drops the key; mission_goto key
#                 picks it up (the return ambush arms); director_goto target1 brings the key to the ward, which
#                 breaks and releases the ambush; director_kill target1; director_goto beacon completes it
#        holdout  mission_goto drill starts the hold (mission_hold_time 30 here) and grows the ice
#                 traps; mission_trap shoots one down (hashes compared after it lands); the hold runs its three stages
#                 and ends by its timer; director_goto beacon completes it
#        worm     the worm spawns; worm_kill; mission_goto beacon (the drop point) completes it
#      and the hashes still match after it
#   r  both clients are back on the hub (cave freed, one "Connecting to" each) and the hub counted the mission;
#      after the second one the Titan is unlocked
# Prints PASS or FAIL. Scratch in $HUB_TEST_DIR (default $TMPDIR, else /tmp) under coop-variants.XXXX.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${1:-27964}"
shift || true
variants=("$@"); [ ${#variants[@]} -eq 0 ] && variants=(vaults holdout)
T="$(mktemp -d "${HUB_TEST_DIR:-${TMPDIR:-/tmp}}/coop-variants.XXXX")"
srv="$T/server.log"
fifo="$T/server.in"
mkfifo "$fifo"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; [ -s "$T/clients.pids" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$T/clients.pids"; }
trap cleanup EXIT
fail() { echo "FAIL: $*"; echo "logs: $T"; exit 1; }
say() { echo "$*" > "$fifo"; }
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
settle() { # <label> <map>: both clients in <map> with the server's hash; sets SH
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
		[ $n -lt 200 ] || fail "$1: client $c is not on the hub with the cave freed ($(cl $c map) signon $(cl $c signon) hash $(cl $c hash))"
	done
}
expect() { # <label> <regex> <seconds> [count]
	wait_for "$srv" "$2" "$3" "${4:-1}" || fail "$1: no '$2' in the server log ($(last "$srv" 'mission:'))"; }

mkbase "$T/server"
exec 3<> "$fifo"
( cd "$repo" && exec timeout 1500 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/server" -dedicated 4 \
	-ip 127.0.0.1 -port "$port" +sys_ticrate .02 +deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub +terrain_hub_dwell 2 \
	+terrain_expedition "${EXPEDITION:-0}" +terrain_hub_boss_after 2 +mission_hold_time 30 ${VARIANT_ARGS:-} +map workhub < "$fifo" > "$srv" 2>&1 ) &
pids+=($!)
wait_for "$srv" "hub: portal drill_medium" 120 || fail "a: server did not reach the hub"
for v in drill_easy drill_medium drill_hard titan; do grep -a -q "hub: portal ${v}" "$srv" || fail "a: the hub map has no ${v} portal"; done
echo "ok a: the hub has the drill_easy, drill_medium, drill_hard and titan portals"

mkbase "$T/clientA"; mkbase "$T/clientB"
cat > "$T/clients.sh" <<J
#!/usr/bin/env bash
cd "$repo"
export SDL_VIDEODRIVER=wayland
unset DISPLAY
start() {
	timeout 1400 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/client\$1" -novr -nosound -window \\
		-width 640 -height 360 +name "Player\$1" +cl_terrain_probe 1 +cl_test_cmdfile "$T/cmd\$1" +connect 127.0.0.1:$port > "$T/client\$1.log" 2>&1 &
	echo \$! >> "$T/clients.pids"
}
start A; sleep 3; start B
wait
J
chmod +x "$T/clients.sh"
printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$T/clients.sh" > "$T/sway.conf"
( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
	timeout 1450 sway --unsupported-gpu -c "$T/sway.conf" > "$T/sway.log" 2>&1 ) &
pids+=($!)
wait_for "$srv" "entered the game" 120 2 || fail "b: two clients did not join the hub"
on_hub "b"
echo "ok b: clients A and B are on the hub"

done_missions=0
for v in "${variants[@]}"; do
	case "$v" in vaults) map=drgbox; if [[ ${EXPEDITION:-0} == 1 ]]; then map=drgbig; [[ " ${VARIANT_ARGS:-} " == *" +terrain_macro 1 "* ]] && map=drgtall; fi ;; holdout|worm) map=drgbig ;; *) fail "unknown variant $v" ;; esac
	before="$(count "$srv" "hub: new ${v}_new mission")"; starts="$(count "$srv" "mission: $v start")"
	t0=$(date +%s.%N)
	say "hub_portal ${v}_new"
	expect "$v p" "hub: new ${v}_new mission on $map" 30 $((before + 1))
	SEED="$(last "$srv" "hub: new ${v}_new mission" | sed -E 's/.*seed ([0-9]+).*/\1/')"
	expect "$v p" "^terrain: seed $SEED," 90
	GEN="$(last "$srv" "^terrain: seed $SEED," | sed -E 's/.*generate ([0-9.]+) ms.*/\1/')"
	settle "$v p" "$map"; H1="$SH"
	t1=$(date +%s.%N)
	echo "ok $v p: seed $SEED on $map, hash $H1 on the server and both clients (generate $GEN ms; portal to both clients matching $(awk -v a="$t0" -v b="$t1" 'BEGIN{printf "%.1f", b-a}') s)"
	expect "$v o" "mission: $v start" 40 $((starts + 1))
	# Optional macro-cave check (DIG_PROBE=1, EXPEDITION=1 +terrain_macro 1): the .bsp kit stands on the server and on both clients, and a live
	# terrain_dig_at op reaches both clients with matching hashes.
	if [[ ${DIG_PROBE:-0} == 1 && $v == vaults ]]; then
		kit="$(last "$srv" '^Terrain kit: spawned [0-9]+' | sed -E 's/.*spawned ([0-9]+).*/\1/')"
		[ "${kit:-0}" -ge 10 ] || fail "$v kit: the server stood ${kit:-0} kit modules"
		for c in A B; do echo "entities" >> "$T/cmd$c"; done
		for c in A B; do wait_for "$T/client$c.log" 'maps/kit/kit_[a-z_]*\.bsp' 10 || fail "$v kit: client $c has no kit entity"; done
		echo "ok $v kit: $kit kit modules on the server, both clients list kit models"
		ops0="$(cl A ops)"
		say "terrain_dig_at"
		n=0; while [ $n -lt 50 ]; do [ "$(cl A ops)" -gt "$ops0" ] && [ "$(cl B ops)" -gt "$ops0" ] && break; sleep 0.2; n=$((n + 1)); done
		[ $n -lt 50 ] || fail "$v dig: the op did not reach both clients (ops A $(cl A ops) B $(cl B ops), before $ops0)"
		settle "$v dig" "$map"
		echo "ok $v dig: a live terrain_dig_at reached both clients (ops $ops0 -> $(cl A ops)), hash $SH matches the server"
	fi
	# Optional escape check: the server and both clients must see one held grapple.
	if [[ ${ESCAPE_PROBE:-0} == 1 && $v == vaults ]]; then
		say "developer 1"
		say "terrain_escape 1"
		echo "workshop_tool grapple; +attack" >> "$T/cmdA"
		sleep 1
		for c in A B; do echo "entities" >> "$T/cmd$c"; done
		expect "$v hook" "escape: grapple first pull" 4
		anchor=
		for c in A B; do
			wait_for "$T/client$c.log" 'progs/(workshop/starhook|hook)\.mdl:' 4 || fail "missing grapple on $c"
			got=$(last "$T/client$c.log" 'progs/(workshop/starhook|hook)\.mdl:' | cut -d'(' -f2 | cut -d')' -f1)
			[[ -n $got && ( -z $anchor || $anchor == "$got" ) ]] || fail "grapple anchors differ: $anchor vs $got"
			anchor=$got
		done
		echo "ok $v: both clients see hook at $anchor"
		echo "-attack; workshop_tool off" >> "$T/cmdA"
	fi
	case "$v" in
	vaults)
		if [[ ${EXPEDITION:-0} == 1 && ${SKIP_CACHE:-0} == 0 ]]; then
			say "mission_goto cache"
			expect "$v cache" "mission: vaults cache_found" 10
			say "hub_loadout"
			expect "$v cache" "hub_loadout: .*lightning" 10 2
		fi
		say "director_kill target1"; sleep 1; say "mission_status"; sleep 1
		last "$srv" '^mission: vaults key' | grep -q "ward on" || fail "vaults o: the warded guardian did not hold ($(last "$srv" '^mission: vaults key'))"
		echo "ok $v o1: the warded death knight survives director_kill ($(last "$srv" '^mission: vaults key'))"
		say "director_kill target0"
		expect "$v o" "mission: vaults key_dropped guardian" 20
		sleep 2; say "mission_goto key"
		expect "$v o" "mission: vaults key_taken PlayerA" 20
		echo "ok $v o2: the ogre guardian dropped the key and PlayerA took it"
		if [[ ${EXPEDITION:-0} == 1 ]]; then
			say "mission_goto pump"
			expect "$v charge" "mission: vaults key_charged" 10
		fi
		say "director_goto target1"
		expect "$v o" "mission: vaults ward_broken PlayerA" 20
		expect "$v o" "mission: vaults return_ambush" 50
		echo "ok $v o3: the key broke the ward and released the return ambush ($(last "$srv" 'mission: vaults return_ambush'))"
		sleep 3; say "director_kill target1"; sleep 2
		say "director_goto beacon"
		expect "$v o" "Karst Survey complete" 30
		;;
	holdout)
		say "director_test 1" # the director tops up the players' health: they stand still through the waves
		say "mission_goto drill"
		expect "$v o" "mission: holdout hold_started PlayerA" 20
		expect "$v o" "mission: holdout hold_stage 1 of 3" 5
		if wait_for "$srv" "mission: holdout ice_traps" 3; then
			say "mission_trap"
			expect "$v o" "mission: holdout ice_trap_dropped 1 of" 10
			sleep 6 # the piece falls and freezes back in (a stamp op)
			say "mission_goto drill" # if the ice knocked PlayerA away from the drill
			settle "$v o" "$map"
			echo "ok $v o: $(last "$srv" 'mission: holdout ice_traps' | sed 's/.*ice_traps //'); a shot dropped one, hashes still match ($SH)"
		else
			echo "   holdout: no ice trap fitted over this drill"
		fi
		expect "$v o" "mission: holdout hold_stage 3 of 3" 60
		expect "$v o" "mission: holdout hold_done timer" 60
		echo "ok $v o: the drill started, ran three stages and finished by its timer ($(grep -a -c 'mission: holdout hold_st' "$srv") stage/stall lines)"
		say "director_status"; sleep 1
		echo "   director: $(last "$srv" 'director: live')"
		say "director_goto beacon"
		expect "$v o" "Karst Survey complete" 30
		;;
	worm)
		expect "$v o" "mission: worm worm_seen" 30
		sleep 4; say "mission_status"; sleep 1
		echo "   $(last "$srv" '^mission: worm worm ')"
		say "worm_kill"
		expect "$v o" "mission: worm worm_done The worm is dead" 10
		say "mission_goto beacon"
		expect "$v o" "Mission complete in" 20
		;;
	esac
	settle "$v o" "$map"
	echo "ok $v o: objective done and extracted, hashes still match ($SH, ops A $(cl A ops) B $(cl B ops))"
	done_missions=$((done_missions + 1))
	expect "$v r" "hub: mission $done_missions complete" 30
	expect "$v r" "hub: back to workhub" 60 "$done_missions"
	on_hub "$v r"
	for c in A B; do [ "$(grep -a -c 'Connecting to' "$T/client$c.log")" = 1 ] || fail "$v r: client $c connected more than once"; done
	echo "ok $v r: both back on the hub, no reconnects ($(last "$srv" 'hub: mission [0-9]+ complete'))"
done
if [ "$done_missions" -ge 2 ]; then
	say "hub_portal titan"; sleep 2
	grep -a -q "hub: Glacier Titan unlocked" "$srv" || fail "t: the Titan portal stayed locked after $done_missions missions ($(last "$srv" 'hub:.*Titan'))"
	echo "ok t: after $done_missions variant missions the Titan portal opens"
fi
echo "PASS: variants ${variants[*]}; logs in $T"
