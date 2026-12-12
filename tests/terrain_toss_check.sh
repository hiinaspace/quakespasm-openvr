#!/usr/bin/env bash
# Grenades stuck in the terrain: a dedicated server (no client, no GPU) loads the Karst glacier cave for each
# seed, throws test grenades (terrain_toss_test: no touch, no explosion) at the cave walls from random open spots
# near them, waits, and counts the ones that stopped inside the rock, in mid-air or held still with speed left.
# Each seed runs twice on the same cave and the same throws: terrain_toss_unstick 0 (the old trace and no safety
# net) and 1 (the default).
#   tests/terrain_toss_check.sh [n] [seeds...]      n grenades a run (default 300), seeds default 1 20
# Prints one "toss:" line per run and the totals. Needs run/id1/maps/drgbox.bsp and build-drg/vkquake.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
n="${1:-300}"; shift || true
seeds=("$@"); [ $# -eq 0 ] && seeds=(1 20)
T="$(mktemp -d "${TMPDIR:-/tmp}/terrain-toss.XXXX")"
mkdir -p "$T/base/id1/maps"
for f in "$repo"/run/id1/*.pak "$repo"/run/id1/progs; do ln -sfn "$(readlink -f "$f")" "$T/base/id1/$(basename "$f")"; done
for f in "$repo"/run/id1/maps/*.bsp; do ln -sfn "$(readlink -f "$f")" "$T/base/id1/maps/$(basename "$f")"; done
wait_for() { local i=0; while [ $i -lt $(( $3 * 5 )) ]; do [ "$(grep -a -c -E "$2" "$1" 2>/dev/null)" -ge "${4:-1}" ] && return 0; sleep 0.2; i=$((i + 1)); done; return 1; }
total0=0; total1=0; thrown0=0; thrown1=0
for seed in "${seeds[@]}"; do
	log="$T/seed$seed.log"; fifo="$T/seed$seed.in"; mkfifo "$fifo"
	( cd "$repo" && exec timeout 300 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/base" -dedicated 1 -port $((27990 + seed)) \
		+deathmatch 0 +coop 0 +skill 1 +terrain_karst 7 +terrain_karst_features 255 +terrain_seed "$seed" +terrain_director 0 +developer 0 \
		+map drgbox < "$fifo" > "$log" 2>&1 ) &
	pid=$!
	exec 3<> "$fifo"
	wait_for "$log" "^terrain: seed $seed," 120 || { echo "FAIL: seed $seed did not load"; kill $pid; continue; }
	sleep 3
	k=0
	for mode in 0 1; do
		k=$((k + 1))
		echo "terrain_toss_unstick $mode" >&3
		echo "terrain_toss_test spawn $n 7" >&3
		sleep 8
		echo "terrain_toss_test mark" >&3
		sleep 1.5
		echo "terrain_toss_test report" >&3
		wait_for "$log" "terrain_toss_test: [0-9]+ thrown" 20 $k || echo "FAIL: no report (seed $seed, unstick $mode)"
		line="$(grep -a -E 'terrain_toss_test: [0-9]+ thrown' "$log" | tail -1)"
		echo "toss: seed $seed unstick $mode: ${line#terrain_toss_test: }"
		s="$(echo "$line" | sed -E 's/.* stuck ([0-9]+) .*/\1/')"; th="$(echo "$line" | sed -E 's/.*: ([0-9]+) thrown.*/\1/')"
		if [ "$mode" = 0 ]; then total0=$((total0 + s)); thrown0=$((thrown0 + th)); else total1=$((total1 + s)); thrown1=$((thrown1 + th)); fi
		echo "terrain_toss_test clear" >&3
		sleep 0.5
	done
	echo "quit" >&3
	exec 3>&-
	wait $pid 2>/dev/null
done
echo "toss total: unstick 0 stuck $total0 of $thrown0; unstick 1 stuck $total1 of $thrown1 (logs $T)"
