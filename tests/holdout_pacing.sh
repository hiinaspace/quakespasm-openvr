#!/usr/bin/env bash
# Drill holdout pacing check (docs/missions.md): runs tests/director_mission.sh in holdout mode per seed and per
# terrain_holdout_pacing value, then tests/holdout_pacing_check.py on each telemetry file.
#   tests/holdout_pacing.sh "8 80 1" "0 1"      seeds, then pacing values (defaults: 8 80 1 and 0 1)
# Environment: as director_mission.sh (DIRECTOR_PORT, DIRECTOR_SPEED, ...); HOLD_OUT is where the logs go
# (default a fresh /tmp directory). Prints the checker's lines and, last, a table of the logs' places.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
seeds=(${1:-8 80 1}); modes=(${2:-0 1})
export DIRECTOR_PORT="${DIRECTOR_PORT:-26080}"
out="${HOLD_OUT:-$(mktemp -d /tmp/holdout-pacing.XXXX)}"
status=0
for seed in "${seeds[@]}"; do
	for mode in "${modes[@]}"; do
		d="$out/s$seed-p$mode"; mkdir -p "$d"
		DIRECTOR_MISSION=holdout DIRECTOR_TEST_DIR="$d" DIRECTOR_ARGS="+terrain_holdout_pacing $mode ${DIRECTOR_ARGS:-}" \
			"$repo/tests/director_mission.sh" "$seed" > "$d/run.log" 2>&1
		file="$(ls -t "$d"/director-mission.*/base-"$seed"/id1/flight/director-*.jsonl 2>/dev/null | head -1)"
		if [ -z "$file" ]; then echo "seed $seed pacing $mode: no telemetry (see $d/run.log)"; status=1; continue; fi
		expect=paced; [ "$mode" = 0 ] && expect=legacy
		python3 -I "$repo/tests/holdout_pacing_check.py" "$file" --label "seed $seed pacing $mode" --expect "$expect" || status=1
		echo "seed $seed pacing $mode: telemetry $file"
	done
done
exit $status
