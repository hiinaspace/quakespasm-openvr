#!/usr/bin/env bash
# Recording cost of the telemetry (docs/telemetry.md): tests/director_mission.sh on one seed, in real time
# (DIRECTOR_SPEED 0, so a server frame is a real 40 Hz frame), once per setting, and the server's
# sv_framestats line (mean, p99 and worst frame including telemetry) of each run.
#   tests/telemetry_cost.sh [seed]        seed defaults to 1
# Settings: tel_record 0; tel_record 1 at tel_rate 20; tel_record 1 at tel_rate 0 (every server frame).
# Run it through local-job (three missions of about five minutes each with a GPU client).
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
seed="${1:-1}"
for setting in "+tel_record 0" "+tel_record 1 +tel_rate 20" "+tel_record 1 +tel_rate 0"; do
	out="$(DIRECTOR_SPEED=0 DIRECTOR_ARGS="$setting" "$repo/tests/director_mission.sh" "$seed" 2>&1)"
	echo "$setting: $(echo "$out" | grep -a 'sv_framestats:' | tail -1) | $(echo "$out" | grep -a -E '^(PASS|FAIL)' | tail -1)"
	dir="$(echo "$out" | grep -a -o 'logs:* /[^ ;]*' | tail -1 | sed 's/logs:* //')"
	[ -n "$dir" ] && find "$dir" -name 'server-*.mcap' -printf '  %p %s bytes\n' 2>/dev/null
done
