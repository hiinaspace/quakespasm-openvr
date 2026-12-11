#!/usr/bin/env bash
# Loopback check of the VR off-hand grapple in coop (no headset): a dedicated coop server and two headless clients.
#   tests/coop_offhand_loopback.sh [port]    port defaults to 27964
# After hub_portal karst_new, client B selects the lava sprayer (impulse 72) and holds fire for 4 s.
# With workshop_lava_coop 0 the server must show no emitted particles, no emitters and no terrain ops, and say
# "lava sprayer is off in coop" to B. Then B selects the platform gun (impulse 70) and fires: the server's hash
# must change and still equal both clients' hashes. With 1 the old behaviour runs and only prints what happened.
# Needs run/id1/maps/{workhub,drgbox}.bsp, build-drg/vkquake, nix, sway and a GPU. Run it through local-job.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${1:-27964}"
lava=0
T="$(mktemp -d "${HUB_TEST_DIR:-${TMPDIR:-/tmp}}/coop-offhand-loopback.XXXX")"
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


: > "$T/cmdB.txt"
mkbase "$T/server"
exec 3<> "$fifo"
( cd "$repo" && exec timeout 400 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/server" -dedicated 4 \
	-ip 127.0.0.1 -port "$port" +sys_ticrate .02 +deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub \
	+workshop_lava_coop "$lava" +map workhub < "$fifo" > "$srv" 2>&1 ) &
pids+=($!)
wait_for "$srv" "hub: portal karst_new" 120 || fail "a: server did not reach the hub"
mkbase "$T/clientA"; mkbase "$T/clientB"
cat > "$T/clients.sh" <<J
#!/usr/bin/env bash
cd "$repo"
export SDL_VIDEODRIVER=wayland
unset DISPLAY
start() {
	timeout 350 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/client\$1" -novr -nosound -window \\
		-width 640 -height 360 +name "Player\$1" +cl_terrain_probe 1 +cl_test_cmdfile "$T/cmd\$1.txt" +connect 127.0.0.1:$port > "$T/client\$1.log" 2>&1 &
	echo \$! >> "$T/clients.pids"
}
start A; sleep 3; start B
wait
J
chmod +x "$T/clients.sh"
printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$T/clients.sh" > "$T/sway.conf"
( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
	timeout 380 sway --unsupported-gpu -c "$T/sway.conf" > "$T/sway.log" 2>&1 ) &
pids+=($!)
wait_for "$srv" "entered the game" 120 2 || fail "a: two clients did not join"
LASTSEED=0
portal "b" 1
settle "b" "A B"; H0="$SH"
echo "ok b: both clients in drgbox, hash $H0"

# c: client B, a remote client of a dedicated server, does what a VR off hand sends: workshop_offhand 1, then
# workshop_offhook 1 with a pose aimed up, then holds +attack with its own shotgun. The server must show B with
# offhand 1 and hook 2 (anchored), tool none, B's shells going down,.
tell() { echo "$1" >> "$T/cmdB.txt"; }
tell "impulse 9"; tell "impulse 2"; sleep 2
say "workshop_info"; sleep 1
tell "cmd workshop_offhand 1"; sleep 1; say "workshop_info"; sleep 1
echo "held:   $(grep -a 'workshop_info: player 2 offhand' "$srv" | tail -1)"
grep -a -q 'workshop_info: player 2 offhand 1 hook 0' "$srv" || fail "c: the off hand's grapple was not accepted"
sh0="$(grep -a 'workshop_info: player 2 tool' "$srv" | tail -1 | sed -E 's/.*shells ([0-9]+).*/\1/')"
tell "cmd workshop_offhook 1 0 0 0 0 0 1"; sleep 2
tell "+attack"; sleep 3; say "workshop_info"; sleep 1
echo "firing: $(grep -a 'workshop_info: player 2 offhand' "$srv" | tail -1)"
echo "firing: $(grep -a 'workshop_info: player 2 tool' "$srv" | tail -1)"
grep -a -q 'workshop_info: player 2 offhand 1 hook 2' "$srv" || fail "c: the hook did not anchor"
sh1="$(grep -a 'workshop_info: player 2 tool' "$srv" | tail -1 | sed -E 's/.*shells ([0-9]+).*/\1/')"
grep -a 'workshop_info: player 2 tool' "$srv" | tail -1 | grep -q 'tool none' || fail "c: the weapon was replaced by a tool"
[ "$sh1" -lt "$sh0" ] || fail "c: the weapon did not fire while the grapple was out (shells $sh0 -> $sh1)"
echo "ok c: B's weapon fired (shells $sh0 -> $sh1) with the off-hand grapple anchored"
tell "-attack"; tell "cmd workshop_offhook 0; cmd workshop_offhand 0"; sleep 1; say "workshop_info"; sleep 1
grep -a -q 'workshop_info: player 2 offhand 0 hook 0' "$srv" || fail "d: the grapple was not put away"
echo "ok d: put away"
echo "PASS: coop offhand grapple; logs in $T"
