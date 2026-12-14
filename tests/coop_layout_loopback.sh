#!/usr/bin/env bash
# Loopback check of the party-sized cave layout (docs/missions.md, "Layout"): a dedicated coop server on 127.0.0.1
# on the hub map and N headless clients (sway, as tests/coop_variants_loopback.sh). For each seed the variant's
# portal is taken with that seed forced through its server shortlist (terrain_hub_seeds_<variant>), and:
#   l  the server's "hub: layout" line names the expected layout and counts (actual = clients joined)
#   h  the server and every client print the same terrain hash
#   j  (LAYOUT_LATE=1) a late joiner connects to the running mission and builds the same hash; then two dig ops
#      (terrain_dig_at, at the first player) and every client, the late one included, still matches
# then hub_return. Prints one table row per seed and PASS or FAIL.
#   tests/coop_layout_loopback.sh [seed ...]           default seeds 1 8 20 42 80
# Environment: LAYOUT_PORT (26070), LAYOUT_CLIENTS (1-4, default 2), LAYOUT_PLAYERS (terrain_layout_players, default 0),
# LAYOUT_VARIANT (holdout or survey, default holdout), LAYOUT_EXPECT (crew or classic; default from the counts),
# LAYOUT_LATE (1: late joiner per seed), LAYOUT_ARGS (more server arguments), LAYOUT_TEST_DIR (scratch root).
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${LAYOUT_PORT:-26070}"
nclients="${LAYOUT_CLIENTS:-2}"
players="${LAYOUT_PLAYERS:-0}"
variant="${LAYOUT_VARIANT:-holdout}"
late="${LAYOUT_LATE:-0}"
seeds=("$@"); [ ${#seeds[@]} -eq 0 ] && seeds=(1 8 20 42 80)
case "$variant" in holdout) portal=holdout_new map=drgbig ;; survey) portal=karst_new map=drgbox ;; *) echo "LAYOUT_VARIANT: holdout or survey"; exit 2 ;; esac
effective=$players; [ "$effective" = 0 ] && effective=$nclients
expect_layout="${LAYOUT_EXPECT:-$([ "$effective" -ge 2 ] && echo crew || echo classic)}"
names=(A B C D)
T="$(mktemp -d "${LAYOUT_TEST_DIR:-${TMPDIR:-/tmp}}/coop-layout.XXXX")"
srv="$T/server.log"
fifo="$T/server.in"
mkfifo "$fifo"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; for f in "$T"/*.pids; do [ -s "$f" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$f"; done; }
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
settle() { # <label> <map> <client ...>: those clients in <map> with the server's hash; sets SH
	local label="$1" m="$2" n=0 ok sh c; shift 2
	while [ $n -lt 90 ]; do
		sh="$(server_hash)"; ok=1
		[ -n "$sh" ] && { [ "$m" = workhub ] || [ "$sh" != 0000000000000000 ]; } || ok=0
		for c in "$@"; do [ "$(cl "$c" map)" = "$m" ] && [ "$(cl "$c" signon)" = 4 ] && [ "$(cl "$c" hash)" = "$sh" ] || ok=0; done
		[ "$ok" = 1 ] && { SH="$sh"; return 0; }
		n=$((n + 1)); sleep 1
	done
	local got=""; for c in "$@"; do got="$got $c: $(cl "$c" map) $(cl "$c" hash);"; done
	fail "$label: hashes never matched (server '$sh';$got)"
}
start_clients() { # <script name> <client ...>: one headless sway running those clients
	local name="$1"; shift
	{
		echo '#!/usr/bin/env bash'
		echo "cd '$repo'"
		echo 'export SDL_VIDEODRIVER=wayland'
		echo 'unset DISPLAY'
		for c in "$@"; do
			echo "timeout 1400 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir '$T/client$c' -novr -nosound -window -width 480 -height 270 +name Player$c +cl_terrain_probe 1 +connect 127.0.0.1:$port > '$T/client$c.log' 2>&1 &"
			echo "echo \$! >> '$T/$name.pids'"
			echo 'sleep 3'
		done
		echo 'wait'
	} > "$T/$name.sh"
	chmod +x "$T/$name.sh"
	printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$T/$name.sh" > "$T/$name.sway.conf"
	( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
		timeout 1450 sway --unsupported-gpu -c "$T/$name.sway.conf" > "$T/$name.sway.log" 2>&1 ) &
	echo $! >> "$T/$name.sway.pids"
}
stop_clients() { local f; for f in "$T/$1.pids" "$T/$1.sway.pids"; do [ -s "$f" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$f"; rm -f "$f"; done; }

mkbase "$T/server"
exec 3<> "$fifo"
( cd "$repo" && exec timeout 1500 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/server" -dedicated 4 \
	-ip 127.0.0.1 -port "$port" +sys_ticrate .02 +deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub +terrain_hub_dwell 2 \
	+terrain_layout_players "$players" ${LAYOUT_ARGS:-} +map workhub < "$fifo" > "$srv" 2>&1 ) &
pids+=($!)
wait_for "$srv" "hub: portal $portal" 120 || fail "a: server did not reach the hub with a $portal portal"
initial=("${names[@]:0:$nclients}")
for c in "${initial[@]}" L; do mkbase "$T/client$c"; done
start_clients clients "${initial[@]}"
wait_for "$srv" "entered the game" 150 "$nclients" || fail "b: $nclients clients did not join the hub"
settle "b" workhub "${initial[@]}"
echo "ok b: ${initial[*]} on the hub; terrain_layout_players $players, $variant, expecting $expect_layout"
echo "seed | layout line | server hash | clients | late joiner | after 2 digs"
rows=0
for seed in "${seeds[@]}"; do
	say "terrain_hub_seeds_$variant $seed"
	before="$(count "$srv" '^hub: layout')"; tbefore="$(count "$srv" "^terrain: seed $seed,")"
	say "hub_portal $portal"
	wait_for "$srv" '^hub: layout' 30 $((before + 1)) || fail "$seed l: no layout line"
	LL="$(last "$srv" '^hub: layout')"
	echo "$LL" | grep -q "^hub: layout $expect_layout, players actual $nclients effective $effective " || fail "$seed l: expected $expect_layout, actual $nclients, effective $effective: '$LL'"
	wait_for "$srv" "^terrain: seed $seed," 90 $((tbefore + 1)) || fail "$seed h: no terrain line for seed $seed"
	GEN="$(last "$srv" "^terrain: seed $seed," | sed -E 's/.*generate ([0-9.]+) ms, hash ([0-9a-f]+).*/\2 (\1 ms)/')"
	settle "$seed h" "$map" "${initial[@]}"; H1="$SH"
	clients="$(for c in "${initial[@]}"; do printf '%s=%s ' "$c" "$(cl "$c" hash)"; done)"
	LATE="-" DIG="-"
	if [ "$late" = 1 ]; then
		: > "$T/clientL.log"
		start_clients late L
		settle "$seed j" "$map" "${initial[@]}" L
		LATE="L=$(cl L hash)"
		# settle above already required server, clients and the late joiner to agree; a join can add a terrain
		# op of its own (ops 21 -> 22 on seed 1), so compare the digs against the post-join hash, not the initial one
		[ "$(cl L hash)" = "$H1" ] || LATE="$LATE (join op: initial $H1)"
		H1="$SH"
		say "terrain_dig_at"; sleep 1; say "terrain_dig_at"; sleep 2
		settle "$seed j" "$map" "${initial[@]}" L
		[ "$SH" != "$H1" ] || fail "$seed j: the digs did not change the cave"
		DIG="$SH (ops A $(cl A ops) L $(cl L ops))"
		stop_clients late
		wait_for "$srv" "PlayerL left the game|Client PlayerL removed" 20 $(( $(count "$srv" "PlayerL left the game|Client PlayerL removed") + 1 )) || true
	fi
	echo "$seed | ${LL#hub: layout } | $GEN | $clients| $LATE | $DIG"
	rows=$((rows + 1))
	say "hub_return"
	settle "$seed r" workhub "${initial[@]}"
done
echo "PASS: $rows seeds, $variant, $nclients clients, terrain_layout_players $players ($expect_layout); logs in $T"
