#!/usr/bin/env bash
# Loopback check of the coop tasting flight: a dedicated coop server on 127.0.0.1 and two headless
# clients (each in its own window of one headless sway session, as tests/coop_hub_loopback.sh does).
#   tests/coop_flight_loopback.sh [port]        port defaults to 27961
# The built-in smoke flight (two pairs, 8 s caps) is started through the hub's flight portal
# (terrain_hub_flight smoke). The clients are scripted with cl_test_cmdfile. Gates, each machine-checked:
#   a  server on the hub; both clients on it
#   b  hub_portal flight_first starts a coop flight for two players
#   c  pair 1: A votes 1, B votes 2 (flight_vote), and one client bookmarks (flight_mark good); damage
#      and a kill are made from the server console; the vote closes by "all"
#   d  pair 2: only A votes; the vote closes by the timeout (flight_vote_timeout 8)
#   e  the flight finishes and both clients are on the hub map again, one "Connecting to" line each
#   f  tests/flight_check.py passes the server's file (2 players, differing votes, one timeout)
#   g  tools/flight/report.py builds a page from it and every link on it resolves
# Prints PASS or FAIL with the reason. Needs run/id1/maps/{workhub,drgarena,drgbox}.bsp, build-drg/vkquake,
# nix, sway and a GPU for the clients. Run it through local-job.
# Scratch goes to $HUB_TEST_DIR (default $TMPDIR, else /tmp) under coop-flight-loopback.XXXX; logs kept.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${1:-27961}"
T="$(mktemp -d "${HUB_TEST_DIR:-${TMPDIR:-/tmp}}/coop-flight-loopback.XXXX")"
srv="$T/server.log"
fifo="$T/server.in"
mkfifo "$fifo"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; [ -s "$T/clients.pids" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$T/clients.pids"; }
trap cleanup EXIT
fail() { echo "FAIL: $*"; echo "logs: $T"; exit 1; }
say() { echo "$*" > "$fifo"; }
# tell <A|B> <console line>: the client runs it (cl_test_cmdfile)
tell() { echo "$2" >> "$T/cmd$1.txt"; }
wait_for() { local n=0 limit=$(( $3 * 5 )); while [ $n -lt "$limit" ]; do
	[ "$(grep -a -c -E "$2" "$1" 2>/dev/null)" -ge "${4:-1}" ] && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
last() { grep -a -E "$2" "$1" | tail -1; }
mkbase() { mkdir -p "$1/id1/maps"; for f in "$repo"/run/id1/*.pak "$repo"/run/id1/progs; do ln -sfn "$(readlink -f "$f")" "$1/id1/$(basename "$f")"; done
	for f in "$repo"/run/id1/maps/*.bsp; do ln -sfn "$(readlink -f "$f")" "$1/id1/maps/$(basename "$f")"; done; }
cl() { last "$T/client$1.log" '^probe:' | sed -E 's/^probe: map (\S+) signon ([0-9-]+) client ([0-9a-f]+) ops ([0-9]+).*/\1 \2 \3 \4/' \
	| awk -v f="$2" 'BEGIN{i["map"]=1;i["signon"]=2;i["hash"]=3;i["ops"]=4}{print $(i[f])}'; }
on_hub() {
	local c n
	for c in $2; do
		n=0; while [ $n -lt 150 ]; do [ "$(cl $c map)" = workhub ] && [ "$(cl $c signon)" = 4 ] && break; sleep 0.2; n=$((n + 1)); done
		[ $n -lt 150 ] || fail "$1: client $c is not on the hub ($(cl $c map) signon $(cl $c signon))"
	done
}

: > "$T/cmdA.txt"; : > "$T/cmdB.txt"
mkbase "$T/server"
exec 3<> "$fifo"
( cd "$repo" && exec timeout 600 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/server" -dedicated 4 \
	-ip 127.0.0.1 -port "$port" +sys_ticrate .02 +deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub \
	+terrain_hub_flight smoke +flight_vote_timeout 8 +map workhub < "$fifo" > "$srv" 2>&1 ) &
pids+=($!)
wait_for "$srv" "hub: portal flight_first" 120 || fail "a: server did not reach the hub (or no flight_first portal)"

mkbase "$T/clientA"; mkbase "$T/clientB"
cat > "$T/clients.sh" <<J
#!/usr/bin/env bash
cd "$repo"
export SDL_VIDEODRIVER=wayland
unset DISPLAY
start() {
	timeout 500 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/client\$1" -novr -nosound -window \\
		-width 640 -height 360 +name "Player\$1" +cl_terrain_probe 1 +cl_test_cmdfile "$T/cmd\$1.txt" +connect 127.0.0.1:$port > "$T/client\$1.log" 2>&1 &
	echo \$! >> "$T/clients.pids"
}
start A; sleep 3; start B
wait
J
chmod +x "$T/clients.sh"
printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$T/clients.sh" > "$T/sway.conf"
( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
	timeout 550 sway --unsupported-gpu -c "$T/sway.conf" > "$T/sway.log" 2>&1 ) &
pids+=($!)
wait_for "$srv" "entered the game" 120 2 || fail "a: two clients did not join the hub"
on_hub a "A B"
echo "ok a: server and both clients are on the hub"

# b: start the flight through the portal
say "hub_portal flight_first"
wait_for "$srv" "flight: smoke, 4 fights in 2 pairs.*coop" 30 || fail "b: no coop flight started ($(last "$srv" 'flight:|hub:'))"
wait_for "$srv" "flight: player [0-9]+ \(PlayerA\) joined" 10 || fail "b: PlayerA is not in the flight"
wait_for "$srv" "flight: player [0-9]+ \(PlayerB\) joined" 10 || fail "b: PlayerB is not in the flight"
echo "ok b: coop flight started for two players"

# c: pair 1
wait_for "$srv" "flight: cell 1 of 4 loaded" 90 || fail "c: first cell never loaded"
sleep 3
for i in 1 2 3 4; do say "flight_debug_hurtme 5 0"; say "flight_debug_hurtme 5 1"; sleep 1; done
tell A "flight_mark good"
say "flight_debug_kill"
wait_for "$srv" "flight: vote open for s_arena \(2 players\)" 60 || fail "c: no vote for pair 1 ($(last "$srv" 'flight:'))"
sleep 1
tell A "flight_vote 1"; tell B "flight_vote 2"
wait_for "$srv" "flight: vote for s_arena closed \(all" 20 || fail "c: pair 1 vote did not close by all ($(last "$srv" 'flight: vote'))"
echo "ok c: pair 1 closed by all, votes 1 and 2"

# d: pair 2, only A votes
wait_for "$srv" "flight: vote open for s_cave \(2 players\)" 90 || fail "d: no vote for pair 2 ($(last "$srv" 'flight:'))"
sleep 1
tell A "flight_vote 1"
wait_for "$srv" "flight: vote for s_cave closed \(timeout" 30 || fail "d: pair 2 vote did not close by timeout ($(last "$srv" 'flight: vote'))"
echo "ok d: pair 2 closed by timeout with one voter"

# e: finish and return
wait_for "$srv" "flight: finished" 60 || fail "e: flight did not finish ($(last "$srv" 'flight:'))"
wait_for "$srv" "flight: back to workhub" 30 || fail "e: no return to workhub"
on_hub e "A B"
for c in A B; do
	[ "$(grep -a -c 'Connecting to' "$T/client$c.log")" = 1 ] || fail "e: client $c connected more than once"
done
echo "ok e: both clients are on workhub again, no reconnects"

# f: validate the file
res="$(last "$srv" 'flight: finished' | sed -E 's/.*Results: //')"
[ -s "$res" ] || fail "f: results file '$res' missing"
python3 -I "$repo/tests/flight_check.py" "$res" --min-players 2 --differ --expect-timeout || fail "f: flight_check rejected $res"
cp "$res" "$T/result.jsonl"
echo "ok f: $T/result.jsonl passes flight_check"

# g: report page
python3 -I "$repo/tools/flight/report.py" "$T/result.jsonl" -o "$T/report" > "$T/report.log" 2>&1 || fail "g: report.py failed ($(tail -3 "$T/report.log"))"
python3 -I - "$T/report" <<'PY' || fail "g: report has missing links"
import re, sys
from pathlib import Path
root = Path(sys.argv[1]); page = (root / "index.html").read_text(encoding="utf-8")
bad = []
for m in re.finditer(r'(?:href|src)="([^"#]+)', page):
    u = m.group(1)
    if re.match(r'[a-z]+:', u): bad.append(f"external {u}"); continue
    if not (root / u).exists(): bad.append(u)
if "PlayerA" not in page or "PlayerB" not in page: bad.append("page lacks both players")
print("missing:", bad) if bad else print("links ok")
sys.exit(1 if bad else 0)
PY
echo "ok g: report $T/report/index.html"
echo "PASS: coop flight with two players; logs in $T"
