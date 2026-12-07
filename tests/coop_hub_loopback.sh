#!/usr/bin/env bash
# UNTESTED. Loopback check of the coop hub: a dedicated server on 127.0.0.1 and two headless clients
# (each in its own window inside one headless sway session, the way tests/run-headless.sh does it).
#   tests/coop_hub_loopback.sh [port]        port defaults to 27960
# Steps: both clients join the hub; hub_portal karst_new (what touching the cave portal does) sends
# both to a cave; each client's terrain_clhash must equal the server's; karst_finish ends the
# Survey; both must be back on the hub after terrain_hub_dwell; a second karst_new must use a
# different seed and again give matching hashes. Prints PASS or FAIL with the reason.
# Needs: run/id1/maps/{workhub,drgbox}.bsp, build-drg/vkquake, nix, sway, a GPU for the clients.
# Scratch (logs, userdirs) goes to $TMPDIR/coop-hub-loopback.XXXX; the logs are kept.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${1:-27960}"
T="$(mktemp -d "${TMPDIR:-/tmp}/coop-hub-loopback.XXXX")"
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

exec 3<> "$fifo"   # keeps the fifo open so the server never sees end of input
( cd "$repo" && exec timeout 600 nix develop -c ./build-drg/vkquake -basedir "$repo/run" -userdir "$T/server" -dedicated 4 \
	-ip 127.0.0.1 -port "$port" +sys_ticrate .02 +deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub \
	+terrain_hub_dwell 2 +map workhub < "$fifo" > "$srv" 2>&1 ) &
pids+=($!)
wait_for "$srv" "hub: portal karst_new" 90 || fail "server did not reach the hub (or the hub map has no karst_new portal)"
grep -a -q "hub: portal flight_first" "$srv" || fail "hub has no flight_first portal"
grep -a -q "^terrain: seed" "$srv" && fail "the hub map got a cave"

# two clients; each prints its terrain hash and current map about once a second
for c in A B; do
	mkdir -p "$T/client$c/id1"
	{
		printf 'alias probe_wait "'; for _ in $(seq 40); do printf 'wait;'; done; echo '"'
		echo 'alias probe_loop "probe_wait;echo PROBE;terrain_clhash;map;probe_loop"'
		echo 'probe_loop'
	} > "$T/client$c/id1/probe.cfg"
done
cat > "$T/clients.sh" <<J
#!/usr/bin/env bash
cd "$repo"
export SDL_VIDEODRIVER=wayland
unset DISPLAY
for c in A B; do
	timeout 500 nix develop -c ./build-drg/vkquake -basedir "$repo/run" -userdir "$T/client\$c" -novr -nosound -window \\
		-width 640 -height 360 +name "Player\$c" +exec probe.cfg +connect 127.0.0.1:$port > "$T/client\$c.log" 2>&1 &
	echo \$! >> "$T/clients.pids"
	sleep 3
done
wait
J
chmod +x "$T/clients.sh"
printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$T/clients.sh" > "$T/sway.conf"
( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
	timeout 560 sway --unsupported-gpu -c "$T/sway.conf" > "$T/sway.log" 2>&1 ) &
pids+=($!)

wait_for "$srv" "entered the game" 120 2 || fail "two clients did not join the hub"
for c in A B; do wait_for "$T/client$c.log" "workhub" 30 || fail "client $c is not on the hub"; done

# check_run <label> <previous seed or empty>: sets SEED
check_run() {
	say "hub_portal karst_new"
	wait_for "$srv" "hub: new Karst cave" 30 "$2" || fail "$1: the portal did nothing"
	SEED="$(last "$srv" 'hub: new Karst cave' | sed -E 's/.*seed ([0-9]+).*/\1/')"
	[ -n "$SEED" ] && [ "$SEED" != "$PREV" ] || fail "$1: seed '$SEED' repeats the previous one '$PREV'"
	wait_for "$srv" "^terrain: seed $SEED," 60 || fail "$1: the server did not generate seed $SEED"
	local ok=0 n=0
	while [ $n -lt 60 ]; do
		say "terrain_clhash"; sleep 1
		sh="$(last "$srv" 'terrain_clhash: client' | sed -E 's/.*server ([0-9a-f]+).*/\1/')"
		ops="$(last "$srv" 'terrain_clhash: client' | sed -E 's/.*ops ([0-9]+).*/\1/')"
		ok=1
		for c in A B; do
			line="$(last "$T/client$c.log" 'terrain_clhash: client')"
			ch="$(echo "$line" | sed -E 's/.*client ([0-9a-f]+) ops.*/\1/')"
			[ -n "$sh" ] && [ "$sh" != 0000000000000000 ] && [ "$ch" = "$sh" ] || ok=0
		done
		[ "$ok" = 1 ] && break
		n=$((n + 1))
	done
	[ "$ok" = 1 ] || fail "$1: a client's terrain hash never matched the server's ($sh)"
	for c in A B; do last "$T/client$c.log" 'Current map' | grep -q drgbox || fail "$1: client $c is not on the cave map"; done
	echo "ok: $1 seed $SEED hash $sh"
}
PREV=""
check_run "first cave" 1; S1="$SEED"; PREV="$S1"
say "karst_finish"
wait_for "$srv" "hub: back to workhub" 60 || fail "no return to the hub after karst_finish"
for c in A B; do
	n=0; while [ $n -lt 150 ]; do last "$T/client$c.log" 'Current map' | grep -q workhub && break; sleep 0.2; n=$((n + 1)); done
	[ $n -lt 150 ] || fail "client $c did not return to the hub"
done
echo "ok: both clients back on the hub"
check_run "second cave" 2; S2="$SEED"
[ "$S1" != "$S2" ] || fail "second run reused seed $S1"
echo "PASS: hub, cave (seed $S1), hub, cave (seed $S2); logs in $T"
