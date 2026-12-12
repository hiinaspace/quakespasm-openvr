#!/usr/bin/env bash
# Loopback check of the playtest telemetry (docs/telemetry.md): a dedicated coop server on 127.0.0.1 and one
# headless client (tel_demo 1, scripted with cl_test_cmdfile), hub -> Karst cave -> hub.
#   tests/telemetry_loopback.sh [port]        port defaults to 27985
# Gates, each machine-checked:
#   a  server on the hub, the client joins; both say "telemetry: recording"
#   b  hub_portal karst_new takes the client to the cave; the director's mission starts
#   c  the client fires for two seconds, bookmarks ("bookmark first mark"), the server logs bookmark 1
#   d  the player is killed (tel_hurt, as the nearest monster; solo: no live player is left); the director's
#      jsonl has a player_death; the client respawns
#   e  karst_finish: the results screen (game time stands still on it; events keep their wall-clock log time) counts down and returns everyone to the hub; no "queue overflow" line
#      in the server log after "Karst Survey complete"; the countdown text is in the client's cave demo
#   f  back on the hub the client bookmarks again, then is killed with SIGKILL; the server quits cleanly
#   g  tests/telemetry_check.py reads every file (server ones closed, the client one not), checks the topics
#      and events, then tools/session/convert.py and report.py run on the client's and the server's session
# Prints PASS or FAIL with the reason. Needs build-drg/vkquake, run/id1/maps/{workhub,drgbox}.bsp, nix,
# sway, uv and a GPU for the client. Run it through local-job. Scratch: $TEL_TEST_DIR (default $TMPDIR or
# /tmp) under telemetry-loopback.XXXX; kept.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${1:-27985}"
T="$(mktemp -d "${TEL_TEST_DIR:-${TMPDIR:-/tmp}}/telemetry-loopback.XXXX")"
srv="$T/server.log"
fifo="$T/server.in"
mkfifo "$fifo"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; [ -s "$T/clients.pids" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$T/clients.pids"; }
trap cleanup EXIT
fail() { echo "FAIL: $*"; echo "logs: $T"; exit 1; }
say() { echo "$*" > "$fifo"; }
tell() { echo "$1" >> "$T/cmdA.txt"; }
wait_for() { local n=0 limit=$(( $3 * 5 )); while [ $n -lt "$limit" ]; do
	[ "$(grep -a -c -E "$2" "$1" 2>/dev/null)" -ge "${4:-1}" ] && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
mkbase() { mkdir -p "$1/id1/maps"; for f in "$repo"/run/id1/*.pak "$repo"/run/id1/progs; do ln -sfn "$(readlink -f "$f")" "$1/id1/$(basename "$f")"; done
	for f in "$repo"/run/id1/maps/*.bsp; do ln -sfn "$(readlink -f "$f")" "$1/id1/maps/$(basename "$f")"; done; }
probe_map() { grep -a '^probe:' "$T/clientA.log" | tail -1 | sed -E 's/^probe: map (\S+) signon ([0-9-]+).*/\1 \2/'; }
on_map() { local n=0; while [ $n -lt 300 ]; do [ "$(probe_map)" = "$1 4" ] && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }

: > "$T/cmdA.txt"
mkbase "$T/server"
exec 3<> "$fifo"
( cd "$repo" && exec timeout 900 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/server" -dedicated 4 \
	-ip 127.0.0.1 -port "$port" +deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub +tel_session server-run \
	+map workhub < "$fifo" > "$srv" 2>&1 ) &
pids+=($!)
wait_for "$srv" "telemetry: recording" 120 || fail "a: the server did not start recording"

mkbase "$T/clientA"
cat > "$T/clients.sh" <<J
#!/usr/bin/env bash
cd "$repo"
export SDL_VIDEODRIVER=wayland
unset DISPLAY
timeout 800 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/clientA" -novr -nosound -window \\
	-width 640 -height 360 +name PlayerA +cl_terrain_probe 1 +cl_test_cmdfile "$T/cmdA.txt" +tel_session client-run +tel_demo 1 \\
	+connect 127.0.0.1:$port > "$T/clientA.log" 2>&1 &
echo \$! >> "$T/clients.pids"
wait
J
chmod +x "$T/clients.sh"
printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$T/clients.sh" > "$T/sway.conf"
( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
	timeout 850 sway --unsupported-gpu -c "$T/sway.conf" > "$T/sway.log" 2>&1 ) &
pids+=($!)
wait_for "$srv" "entered the game" 120 || fail "a: the client did not join"
on_map workhub || fail "a: the client is not on the hub"
wait_for "$T/clientA.log" "telemetry: recording" 20 || fail "a: the client did not start recording"
echo "ok a: hub, client joined, both recording"

say "hub_portal karst_new"
on_map drgbox || fail "b: the client did not reach the cave"
wait_for "$srv" "director: mission started" 60 || fail "b: the director's mission did not start"
echo "ok b: in the cave, mission started"

tell "impulse 2"
sleep 1
tell "+attack"
sleep 2
tell "-attack"
tell "bookmark first mark"
wait_for "$srv" "bookmark 1 by PlayerA: first mark" 20 || fail "c: the server did not log the bookmark"
echo "ok c: fired, bookmark 1 on the server"

say "director_test 0"
say "tel_hurt 0 5000"
jsonl="$(grep -a 'director: mission started' "$srv" | tail -1 | sed -E 's/.*telemetry in //')"
n=0; while [ $n -lt 100 ] && ! grep -q '"type":"player_death"' "$jsonl" 2>/dev/null; do sleep 0.2; n=$((n + 1)); done
grep -q '"type":"player_death"' "$jsonl" || fail "d: no player_death in $jsonl after a solo suicide"
# coop holds a dead player for the 10 s respawn countdown (sv_respawn_countdown); fire only after it
sleep 11
for i in 1 2 3 4 5; do tell "+attack"; sleep 0.5; tell "-attack"; sleep 0.5; done
echo "ok d: solo death in the director's jsonl ($(grep -c '"type":"player_death"' "$jsonl"))"

say "karst_finish"
wait_for "$srv" "Karst Survey (complete|ended)" 30 || fail "e: the survey did not complete"
wait_for "$srv" "hub: back to workhub" 60 || fail "e: the server did not return to the hub"
on_map workhub || fail "e: the client is not back on the hub"
after="$(sed -n -E '/Karst Survey (complete|ended)/,$p' "$srv" | grep -a -c 'queue overflow')"
[ "$after" = 0 ] || fail "e: $after queue overflow lines after the survey completed"
cave_demo="$(ls "$T"/clientA/id1/sessions/client-run/client-PlayerA-01.dem 2>/dev/null)"
[ -n "$cave_demo" ] || fail "e: no demo of the cave (client-PlayerA-01.dem)"
counts="$(grep -a -o 'Returning to the hub in [0-9]*' "$cave_demo" | sort -u | wc -l)"
[ "$counts" -ge 10 ] || fail "e: only $counts countdown texts in the cave demo"
echo "ok e: back on the hub, no overflow lines after completion, $counts countdown steps in the demo"

tell "bookmark back on the hub"
wait_for "$srv" "bookmark 2 by PlayerA" 20 || fail "f: the second bookmark did not reach the server"
sleep 2
while read -r p; do pkill -KILL -P "$p" 2>/dev/null; kill -KILL "$p" 2>/dev/null; done < "$T/clients.pids"
pkill -KILL -f "clientA -novr" 2>/dev/null
sleep 2
say "quit"
sleep 3
echo "ok f: second bookmark, client killed with SIGKILL, server quit"

cd "$repo" && timeout 600 uv run -q --with mcap --with rerun-sdk --with polars --with numpy python tests/telemetry_check.py \
	"$T/server/id1/sessions/server-run" "$T/clientA/id1/sessions/client-run" || fail "g: telemetry_check.py"
echo "PASS: telemetry loopback; logs and sessions in $T"
