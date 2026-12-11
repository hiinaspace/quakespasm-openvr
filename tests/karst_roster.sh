#!/usr/bin/env bash
# Start clearing and roster check: for each seed, a dedicated recipe 7 cave (no client needed), then
# director_roster lists every monster's class, path distance from the player start, straight distance, sight
# from the start and whether it is awake, with totals. Fails when a monster_army exists, one is inside
# terrain_start_clear, or the start can see or has awake monsters.
#   tests/karst_roster.sh [seed ...]        default 1 20 53
# ROSTER_ARGS adds engine arguments, e.g. "+terrain_roster_grunts 1 +terrain_start_clear 0" for the old roster
# (then the check only prints). Needs run/ and build-drg like the other headless tests.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
seeds=("$@"); [ ${#seeds[@]} -eq 0 ] && seeds=(1 20 53)
T="$(mktemp -d "${TMPDIR:-/tmp}/karst-roster.XXXX")"
port="${ROSTER_PORT:-27980}"
status=0
for seed in "${seeds[@]}"; do
	base="$T/base-$seed"; mkdir -p "$base/id1/maps"
	for f in "$repo"/run/id1/*.pak "$repo"/run/id1/progs; do ln -sfn "$(readlink -f "$f")" "$base/id1/$(basename "$f")"; done
	for f in "$repo"/run/id1/maps/*.bsp; do ln -sfn "$(readlink -f "$f")" "$base/id1/maps/$(basename "$f")"; done
	fifo="$T/in-$seed"; mkfifo "$fifo"; exec 3<> "$fifo"; log="$T/server-$seed.log"
	( cd "$repo" && exec timeout 200 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$base" -dedicated 2 -ip 127.0.0.1 -port "$port" \
		+deathmatch 0 +coop 1 +skill 1 +terrain_karst 7 +terrain_seed "$seed" +terrain_karst_finale 0 ${ROSTER_ARGS:-} +map drgbox < "$fifo" > "$log" 2>&1 ) &
	pid=$!
	n=0; while [ $n -lt 300 ] && ! grep -aq "^terrain: seed $seed," "$log"; do sleep 0.5; n=$((n + 1)); done
	sleep 6; echo "director_roster" > "$fifo"; sleep 2; echo "quit" > "$fifo"; sleep 1; kill $pid 2>/dev/null; exec 3>&-
	echo "== seed $seed"
	grep -a "director_roster:" "$log" | sed -E 's/^director_roster: //' | awk '/^total/{print "TOTALS " $0; next}{c[$1]++; print}' | sed -n '1,200p'
	line="$(grep -a 'director_roster: total' "$log" | tail -1)"
	[ -n "$line" ] || { echo "FAIL: seed $seed printed no roster"; status=1; continue; }
	army="$(echo "$line" | sed -E 's/.* army ([0-9]+) .*/\1/')"; inside="$(echo "$line" | sed -E 's/.*inside_clear\([0-9.]+\) ([0-9]+).*/\1/')"
	seen="$(echo "$line" | sed -E 's/.*seen_from_start ([0-9]+).*/\1/')"; awake="$(echo "$line" | sed -E 's/.* awake ([0-9]+).*/\1/')"
	if [ -z "${ROSTER_ARGS:-}" ] && { [ "$army" != 0 ] || [ "$inside" != 0 ] || [ "$seen" != 0 ] || [ "$awake" != 0 ]; }; then echo "FAIL: seed $seed: army $army inside $inside seen $seen awake $awake"; status=1; fi
done
[ $status = 0 ] && echo "PASS: karst roster, seeds ${seeds[*]}; logs $T" || echo "FAIL: logs $T"
exit $status
