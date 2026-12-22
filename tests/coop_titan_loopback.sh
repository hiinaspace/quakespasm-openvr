#!/usr/bin/env bash
# Loopback check of the hub, two Karst missions and the Glacier Titan (docs/coop.md, "The Titan"): a
# dedicated server on 127.0.0.1 and two headless clients, each in its own window of one headless sway.
#   tests/coop_titan_loopback.sh [port]        port defaults to 27962
# Steps, each checked from the logs (the clients print a "probe:" line a second, cl_terrain_probe 1):
#   a  the server starts on the hub (terrain_hub_boss_after 2); b  both clients join and sit on the hub
#   c  hub_portal titan while locked: refused, the message names 2 remaining, nobody leaves the hub
#   d  mission 1: karst_new, hashes match in the cave, karst_finish, both back on the hub, count 1
#   e  mission 2: the same, count 2, Titan unlocked
#   f  hub_portal titan: both clients arrive on giant_duel, or giant_glacier without its files (no cave, no reconnect)
#   g  giant_defeat: after the dwell both clients are back on the hub without reconnecting, count reset
#   h  hub_portal titan is refused again, 2 remaining
# Prints PASS or FAIL with the reason. Needs run/id1/maps/{workhub,drgbox}.bsp, build-drg/vkquake, nix,
# sway and a GPU for the clients; run it through local-job. Logs are kept in $HUB_TEST_DIR (default /tmp).
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${1:-27962}"
T="$(mktemp -d "${HUB_TEST_DIR:-${TMPDIR:-/tmp}}/coop-titan-loopback.XXXX")"
srv="$T/server.log"
fifo="$T/server.in"
mkfifo "$fifo"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; [ -s "$T/clients.pids" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$T/clients.pids"; }
trap cleanup EXIT
# the last fight: the duel when it is generated (tests/build-duel.sh), else the Glacier Titan
finale=giant_glacier; [ -f "$repo/run/id1/maps/giant_duel.bsp" ] && finale=giant_duel
fail() { echo "FAIL: $*"; echo "logs: $T"; exit 1; }
say() { echo "$*" > "$fifo"; }
# wait_for <file> <extended regex> <seconds> [count]  -> succeeds once the regex has matched count lines
wait_for() { local n=0 limit=$(( $3 * 5 )); while [ $n -lt "$limit" ]; do
	[ "$(grep -a -c -E "$2" "$1" 2>/dev/null)" -ge "${4:-1}" ] && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
last() { grep -a -E "$2" "$1" | tail -1; }
# the engine ignores -userdir here, so every instance gets its own basedir of symlinks into run/
mkbase() { mkdir -p "$1/id1/maps"; for f in "$repo"/run/id1/*.pak "$repo"/run/id1/{progs,gfx,textures}; do ln -sfn "$(readlink -f "$f")" "$1/id1/$(basename "$f")"; done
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
	+terrain_hub_dwell 2 +terrain_hub_boss_after 2 +map workhub < "$fifo" > "$srv" 2>&1 ) &
pids+=($!)
# a: the server is on the hub
wait_for "$srv" "hub: portal karst_new" 120 || fail "a: server did not reach the hub (or the hub map has no karst_new portal)"
grep -a -q "hub: portal flight_first" "$srv" || fail "a: hub has no flight_first portal"
grep -a -q "^terrain: seed" "$srv" && fail "a: the hub map got a cave"
echo "ok a: dedicated server is on the hub map"

mkbase "$T/clientA"; mkbase "$T/clientB"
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

on_map() { # <label> <map> <clients>: all on that map, signon complete
	local c n
	for c in $3; do
		n=0; while [ $n -lt 300 ]; do [ "$(cl $c map)" = "$2" ] && [ "$(cl $c signon)" = 4 ] && break; sleep 0.2; n=$((n + 1)); done
		[ $n -lt 300 ] || fail "$1: client $c is not on $2 with signon 4 ($(cl $c map) signon $(cl $c signon))"
	done
}
mission() { # <n>: karst_new, check the hashes, karst_finish, back on the hub
	portal "mission $1" "$1"; LASTSEED="$SEED"
	settle "mission $1" "A B" "$PREVH"; PREVH="$SH"
	echo "ok mission $1: seed $SEED, both clients in drgbox, hash $SH on the server and both clients"
	say "karst_finish"
	wait_for "$srv" "hub: back to workhub" 90 "$1" || fail "mission $1: no return to the hub ($(last "$srv" 'hub:'))"
	on_hub "mission $1" "A B"
	wait_for "$srv" "hub: mission $1 complete" 5 || fail "mission $1 was not counted"
	echo "ok mission $1: both back on the hub ($(last "$srv" 'hub: mission'))"
}

# c: locked
say "hub_portal titan"
wait_for "$srv" "hub: the Glacier Titan is locked.* 2 remaining" 10 || fail "c: the locked Titan portal did not refuse ($(last "$srv" 'hub:'))"
sleep 2
on_hub "c" "A B"
echo "ok c: locked portal refused: $(last "$srv" 'hub: the Glacier Titan is locked')"

LASTSEED=0; PREVH=""
mission 1
mission 2
wait_for "$srv" "hub: mission 2 complete, 0 remaining" 5 || fail "e: Titan not unlocked after two missions"

# f: the Titan
say "hub_portal titan"
wait_for "$srv" "hub: Glacier Titan unlocked, going to $finale" 20 || fail "f: the unlocked portal did nothing ($(last "$srv" 'hub:'))"
wait_for "$srv" "^giant: .* weak points" 60 || fail "f: the server did not build the Titan"
on_map "f" $finale "A B"
for c in A B; do
	[ "$(cl $c hash)" = 0000000000000000 ] || fail "f: client $c has a cave hash on the Titan map"
done
echo "ok f: both clients on $finale ($(last "$srv" '^giant: .* weak points'))"

# g: defeat
sleep 3
say "giant_defeat"
wait_for "$srv" "Glacier Titan defeated$" 30 || fail "g: the Titan was not defeated ($(last "$srv" 'giant'))"
wait_for "$srv" "hub: back to workhub" 90 3 || fail "g: no return to the hub after the Titan ($(last "$srv" 'hub:'))"
on_hub "g" "A B"
for c in A B; do
	[ "$(grep -a -c 'Connecting to' "$T/client$c.log")" = 1 ] || fail "g: client $c connected more than once"
done
wait_for "$srv" "hub: Glacier Titan defeated, the mission count is back to 0" 5 || fail "g: count not reset"
echo "ok g: Titan defeated, both back on the hub, no reconnects ($(last "$srv" 'hub: Glacier Titan defeated'))"

# h: locked again
say "hub_portal titan"
wait_for "$srv" "hub: the Glacier Titan is locked.* 2 remaining" 10 2 || fail "h: the Titan portal is not locked again"
sleep 2
on_hub "h" "A B"
echo "ok h: locked again: $(last "$srv" 'hub: the Glacier Titan is locked')"
echo "PASS: hub, 2 missions, Titan, hub, locked again; logs in $T"
