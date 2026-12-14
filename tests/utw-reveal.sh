#!/usr/bin/env bash
# Scoreboard reveal (r_coop_objective_reveal): headless desktop client on Drill Holdout seed 8, same pose with scores
# closed then held: the drill's gold diamond in front, through rock, as an edge bearing, then the extraction's mint
# triangle after holdout_finish. Stills land in $OUT (default /tmp/utw-reveal). Port 26010-26019 (default 26012).
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT:-/tmp/utw-reveal}"; PORT="${PORT:-26012}"; H="$OUT/home"
rm -rf "$OUT"; mkdir -p "$OUT/shots"; : > "$OUT/cmd.txt"
"$repo/tests/utw-try.sh" holdout 8 --client headless --calm --quiet-client --port "$PORT" --home "$H" \
	--ccvar "cl_test_cmdfile=$OUT/cmd.txt" --seconds 150 > "$OUT/run.log" 2>&1 &
run=$!
trap 'kill $run 2>/dev/null; wait $run 2>/dev/null' EXIT
for _ in $(seq 60); do grep -q READY "$OUT/run.log" && break; sleep 1; done
grep -q READY "$OUT/run.log" || { echo "utw-reveal: the run never got ready ($OUT/run.log)"; exit 2; }
cli="$H/cli/id1"
send() { echo "$1" >> "$OUT/cmd.txt"; sleep "${2:-0.7}"; }
pair() { # name pose
	send "-showscores" 0.5; send "$2" 1.8; send screenshot 1.5; send "+showscores" 1.5; send screenshot 1.5; send "-showscores" 0.5
	set -- "$1" $(ls -tr "$cli"/*.png | tail -2)
	cp "$2" "$OUT/shots/$1_closed.png"; cp "$3" "$OUT/shots/$1_open.png"
}
send god; send "con_notifytime 0"; send "scr_centertime 0"
pair fg "setpos 1339 -879 -16 0 180 0"
pair walls "setpos -996 103 -30 0 -23.7 0"
pair above "setpos 1239 -879 -250 -50 0 0"
pair edge "setpos 1339 -879 -16 0 90 0"
echo holdout_finish > "$H/server.in"; sleep 3
pair extract "setpos -996 103 -30 10 42.4 0"
pair extract_near "setpos 377 1200 -300 10 90 0"
cd "$repo" && uv run --quiet --with pillow python tests/utw_reveal_check.py "$OUT/shots" fg walls above edge extract:mint extract_near:mint
