#!/usr/bin/env bash
# Loopback check of the coop hub: a dedicated server on 127.0.0.1 and headless clients (each in its
# own window inside one headless sway session, the way tests/run-headless.sh does it).
#   tests/coop_hub_loopback.sh [port]        port defaults to 27960
# Steps, each checked from the logs (the clients print a "probe:" line a second, cl_terrain_probe 1):
#   a  the dedicated server starts on the hub map (portals found, no cave)
#   b  two clients join over 127.0.0.1 and are on the hub with signon complete
#   c  hub_portal karst_new takes both to drgbox; each client's terrain hash equals the server's
#   d  after terrain_dig_at / terrain_fill_at the three hashes still match and have changed
#   e  a third client that joins the running cave gets the same hash
#   f  karst_finish; after the dwell all three are on the hub again, the client cave is freed
#      (hash 0), and nobody reconnected (one "Connecting to" line per client)
#   g  a second karst_new has a different seed and the hashes match again
# Prints PASS or FAIL with the reason. Needs run/id1/maps/{workhub,drgbox}.bsp, build-drg/vkquake, nix,
# sway and a GPU for the clients.
# Scratch (logs, clients' base directories) goes to $HUB_TEST_DIR (default $TMPDIR, else /tmp) under
# coop-hub-loopback.XXXX; the logs are kept. Each instance gets its own basedir of symlinks into run/.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${1:-27960}"
T="$(mktemp -d "${HUB_TEST_DIR:-${TMPDIR:-/tmp}}/coop-hub-loopback.XXXX")"
srv="$T/server.log"
fifo="$T/server.in"
mkfifo "$fifo"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; [ -s "$T/clients.pids" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$T/clients.pids"; }
trap cleanup EXIT
fail() { echo "FAIL: $*"; echo "logs: $T"; exit 1; }
say() { echo "$*" > "$fifo"; }
# wait_for <file> <extended regex> <seconds> [count]  -> succeeds once the regex has matched count lines
wait_for() { local n=0 limit=$(( $3 * 5 )); while [ $n -lt "$limit" ]; do
	[ "$(grep -a -c -E "$2" "$1" 2>/dev/null)" -ge "${4:-1}" ] && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
last() { grep -a -E "$2" "$1" | tail -1; }
# the engine ignores -userdir here, so every instance gets its own basedir of symlinks into run/
mkbase() { mkdir -p "$1/id1/maps"; for f in "$repo"/run/id1/*.pak "$repo"/run/id1/progs; do ln -sfn "$(readlink -f "$f")" "$1/id1/$(basename "$f")"; done
	for f in "$repo"/run/id1/maps/*.bsp; do ln -sfn "$(readlink -f "$f")" "$1/id1/maps/$(basename "$f")"; done; }

# cl <client> <field>: the field of that client's latest probe line: map, signon, hash, ops
cl() { last "$T/client$1.log" '^probe:' | sed -E 's/^probe: map (\S+) signon ([0-9-]+) client ([0-9a-f]+) ops ([0-9]+).*/\1 \2 \3 \4/' \
	| awk -v f="$2" 'BEGIN{i["map"]=1;i["signon"]=2;i["hash"]=3;i["ops"]=4}{print $(i[f])}'; }
# server_hash: asks the server and prints its cave hash (0 with no cave)
server_hash() { local before; before="$(grep -a -c 'terrain_hash: server' "$srv")"; say "terrain_hash"
	wait_for "$srv" 'terrain_hash: server' 5 $((before + 1)) || return 1
	last "$srv" 'terrain_hash: server' | sed -E 's/.*server ([0-9a-f]+).*/\1/'; }
# settle <label> <clients> [a hash the result must differ from]: waits until every listed client is in a
# cave with the server's hash; sets SH
settle() {
	local label="$1" clients="$2" other="${3:-}" n=0 ok sh c
	while [ $n -lt 45 ]; do
		sh="$(server_hash)"; ok=1
		[ -n "$sh" ] && [ "$sh" != 0000000000000000 ] && [ "$sh" != "$other" ] || ok=0
		for c in $clients; do
			[ "$(cl $c map)" = drgbox ] && [ "$(cl $c hash)" = "$sh" ] || ok=0
		done
		[ "$ok" = 1 ] && { SH="$sh"; return 0; }
		n=$((n + 1)); sleep 1
	done
	fail "$label: hashes never matched (server '$sh'; $(for c in $clients; do echo -n "$c: $(cl $c map) $(cl $c hash); "; done))"
}
on_hub() { # <label> <clients>: all on workhub, signon complete, no cave
	local c n
	for c in $2; do
		n=0; while [ $n -lt 150 ]; do [ "$(cl $c map)" = workhub ] && [ "$(cl $c signon)" = 4 ] && [ "$(cl $c hash)" = 0000000000000000 ] && break; sleep 0.2; n=$((n + 1)); done
		[ $n -lt 150 ] || fail "$1: client $c is not on the hub with the cave freed ($(cl $c map) signon $(cl $c signon) hash $(cl $c hash))"
	done
}
portal() { # <label> <expected number of 'new Karst cave' lines so far>: sets SEED
	say "hub_portal karst_new"
	wait_for "$srv" "hub: new Karst cave" 30 "$2" || fail "$1: the portal did nothing"
	SEED="$(last "$srv" 'hub: new Karst cave' | sed -E 's/.*seed ([0-9]+).*/\1/')"
	[ -n "$SEED" ] && [ "$SEED" != "$LASTSEED" ] || fail "$1: seed '$SEED' repeats the previous one '$LASTSEED'"
	wait_for "$srv" "^terrain: seed $SEED," 90 || fail "$1: the server did not generate seed $SEED"
}

mkbase "$T/server"
exec 3<> "$fifo"   # keeps the fifo open so the server never sees end of input
( cd "$repo" && exec timeout 900 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/server" -dedicated 4 \
	-ip 127.0.0.1 -port "$port" +sys_ticrate .02 +deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub \
	+terrain_hub_dwell 2 +map workhub < "$fifo" > "$srv" 2>&1 ) &
pids+=($!)
# a: the server is on the hub
wait_for "$srv" "hub: portal karst_new" 120 || fail "a: server did not reach the hub (or the hub map has no karst_new portal)"
grep -a -q "hub: portal flight_first" "$srv" || fail "a: hub has no flight_first portal"
grep -a -q "^terrain: seed" "$srv" && fail "a: the hub map got a cave"
echo "ok a: dedicated server is on the hub map"

mkbase "$T/clientA"; mkbase "$T/clientB"; mkbase "$T/clientC"
cat > "$T/clients.sh" <<J
#!/usr/bin/env bash
cd "$repo"
export SDL_VIDEODRIVER=wayland
unset DISPLAY
start() {
	timeout 800 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/client\$1" -novr -nosound -window \\
		-width 640 -height 360 +name "Player\$1" +cl_terrain_probe 1 +connect 127.0.0.1:$port > "$T/client\$1.log" 2>&1 &
	echo \$! >> "$T/clients.pids"
}
start A; sleep 3; start B
while [ ! -e "$T/start_c" ]; do sleep 0.5; done
start C
wait
J
chmod +x "$T/clients.sh"
printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$T/clients.sh" > "$T/sway.conf"
( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
	timeout 850 sway --unsupported-gpu -c "$T/sway.conf" > "$T/sway.log" 2>&1 ) &
pids+=($!)

# b: two clients on the hub
wait_for "$srv" "entered the game" 120 2 || fail "b: two clients did not join the hub"
on_hub "b" "A B"
echo "ok b: clients A and B are on the hub (signon 4, no cave)"

# c: the portal
LASTSEED=0
portal "c" 1; S1="$SEED"; LASTSEED="$S1"
settle "c" "A B"; H1="$SH"
echo "ok c: seed $S1, both clients in drgbox, hash $H1 on the server and both clients"

# d: digs
say "terrain_dig_at 120"; sleep 1; say "terrain_fill_at 90"; sleep 1; say "terrain_dig_at 150"
wait_for "$srv" "terrain: (dig|fill) at .* changed [1-9]" 20 3 || fail "d: the digs changed nothing ($(grep -a 'terrain: \(dig\|fill\)' "$srv" | tr '\n' ';'))"
settle "d" "A B" "$H1"; H2="$SH"
echo "ok d: after dig, fill, dig the hash is $H2 on the server and both clients (ops: A $(cl A ops), B $(cl B ops))"

# e: a client that joins the running, dug cave
touch "$T/start_c"
wait_for "$srv" "entered the game" 120 3 || fail "e: the third client did not join"
settle "e" "A B C" ""; [ "$SH" = "$H2" ] || fail "e: the hash moved from $H2 to $SH"
echo "ok e: late client C has hash $SH after $(cl C ops) ops (A $(cl A ops), B $(cl B ops))"

# e2: the director spawns monsters in the hub-launched cave while the clients are in it, and the hashes still match
n=0; DS=0
while [ $n -lt 40 ]; do
	say "director_status"; sleep 3
	DS="$(last "$srv" 'director: live' | sed -E 's/.*spawned//' | awk '{s=0; for (i=2;i<=NF;i+=2) s+=$i; print s}')"
	[ "${DS:-0}" -gt 0 ] && break
	n=$((n + 1))
done
[ "${DS:-0}" -gt 0 ] || fail "e2: the director spawned nothing in the cave ($(last "$srv" 'director:'))"
settle "e2" "A B C" ""; [ "$SH" = "$H2" ] || fail "e2: the hash moved from $H2 to $SH once the director spawned"
echo "ok e2: the director spawned $DS monsters in the cave with three clients, hashes still $SH ($(last "$srv" 'director: live'))"

# f: finish
say "karst_finish"
wait_for "$srv" "hub: back to workhub" 90 || fail "f: no return to the hub after karst_finish ($(last "$srv" 'hub:'))"
on_hub "f" "A B C"
for c in A B C; do
	[ "$(grep -a -c 'Connecting to' "$T/client$c.log")" = 1 ] || fail "f: client $c connected more than once"
done
echo "ok f: all three back on the hub, cave freed (hash 0), no reconnects ($(last "$srv" 'hub: returning'))"

# g: again
portal "g" 2; S2="$SEED"
[ "$S1" != "$S2" ] || fail "g: second run reused seed $S1"
settle "g" "A B C" "$H2"; H3="$SH"
echo "ok g: seed $S2, hash $H3 on the server and all three clients"
echo "PASS: hub, cave (seed $S1), digs, late join, hub, cave (seed $S2); logs in $T"
