#!/usr/bin/env bash
# Loopback check of the objective snapshot (Quake/objective.h, docs/missions.md "Objective snapshot") and the
# Vault/Drill rule fixes: a dedicated coop server on 127.0.0.1 and two headless clients (sway, as
# tests/coop_variants_loopback.sh), each driven through its own cl_test_cmdfile. Every step is checked on the
# CLIENTS' logs ("mission_obj: received ...", printed with cl_objective_debug 1), not only on what the server sent.
#   tests/coop_objective_loopback.sh [port] [vault seed] [holdout seed]     defaults 26030, 71, 8
#   h  hub: both clients get kind 1 (hub) phase 1 (pick a portal)
#   s  Karst Survey (recipe 7, seed 42): both targets, the survivor, the beacon, complete; then recipe 3 (seed 5)
#      still gets both targets
#   v  Vault Run on the given seed: guardian, key on the ground, carried (carrier slot), the carrier dies before
#      the ward breaks (the key drops, clients see it on the ground), retaken, the ward breaks (ward down), the
#      carrier dies after it (no drop, no retake, clients stay on "ward down"), the return ambush still comes;
#      client B disconnects and rejoins and gets "ward down" again
#   d  Drill Holdout: the hold starts, B leaves and joins again mid-hold and gets "running" with the countdown; the hold
#      stalls (mission_hold_radius 1, so the seconds stand still): clients get "stalled" and the DRILL STALLED
#      centerprint; it resumes; holdout_finish gives extraction
#   m  map reset: changelevel to the hub: a new generation, kind hub, no probe line on the hub with a cave phase
#   t  Titan: changelevel giant_glacier: knees 0/2, giant_break 0 -> 1/2, giant_break 1 -> lift, giant_defeat -> fallen
# Prints PASS or FAIL. Scratch in $HUB_TEST_DIR (default $TMPDIR, else /tmp) under coop-objective.XXXX.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${1:-26030}"
vseed="${2:-71}"
hseed="${3:-8}"
T="$(mktemp -d "${HUB_TEST_DIR:-${TMPDIR:-/tmp}}/coop-objective.XXXX")"
srv="$T/server.log"
fifo="$T/server.in"
mkfifo "$fifo"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; [ -s "$T/clients.pids" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$T/clients.pids"; }
trap cleanup EXIT
fail() { echo "FAIL: $*"; echo "logs: $T"; exit 1; }
say() { echo "$*" > "$fifo"; sleep 0.3; } # the dedicated console takes one line per read
tell() { echo "$2" >> "$T/cmd$1.txt"; }
wait_for() { local n=0 limit=$(( $3 * 5 )); while [ $n -lt "$limit" ]; do
	[ "$(grep -a -c -E "$2" "$1" 2>/dev/null)" -ge "${4:-1}" ] && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
count() { grep -a -c -E "$2" "$1" 2>/dev/null; }
last() { grep -a -E "$2" "$1" | tail -1; }
lines() { wc -l < "$1"; }
# after <file> <from line> <regex> <seconds>: a line matching regex appears after line <from>
after() { local n=0 limit=$(( $4 * 5 )); while [ $n -lt "$limit" ]; do
	tail -n +"$(( $2 + 1 ))" "$1" | grep -a -q -E "$3" && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
lastafter() { tail -n +"$(( $2 + 1 ))" "$1" | grep -a -E "$3" | tail -1; }
mkbase() { mkdir -p "$1/id1/maps"; for f in "$repo"/run/id1/*.pak "$repo"/run/id1/progs; do ln -sfn "$(readlink -f "$f")" "$1/id1/$(basename "$f")"; done
	for f in "$repo"/run/id1/maps/*.bsp; do ln -sfn "$(readlink -f "$f")" "$1/id1/maps/$(basename "$f")"; done; }
cl() { last "$T/client$1.log" '^probe:' | sed -E 's/^probe: map (\S+) signon ([0-9-]+) client ([0-9a-f]+) ops ([0-9]+).*/\1 \2 \3 \4/' \
	| awk -v f="$2" 'BEGIN{i["map"]=1;i["signon"]=2;i["hash"]=3;i["ops"]=4}{print $(i[f])}'; }
expect() { wait_for "$srv" "$2" "$3" "${4:-1}" || fail "$1: no '$2' in the server log ($(last "$srv" 'mission:|objective:'))"; }
# got <label> <clients> <from lines var prefix> <regex> <seconds>: every listed client received a matching snapshot
# after the marks in M_A / M_B
got() { local c m; for c in $2; do m="M_$c"; after "$T/client$c.log" "${!m}" "^mission_obj: received .*$3" "$4" ||
	fail "$1: client $c never received a snapshot matching '$3' (last: $(last "$T/client$c.log" '^mission_obj: received'))"; done; }
mark() { M_A="$(lines "$T/clientA.log")"; M_B="$(lines "$T/clientB.log")"; M_S="$(lines "$srv")"; }
on_map() { local c n; for c in $2; do n=0
	while [ $n -lt 300 ]; do [ "$(cl $c map)" = "$3" ] && [ "$(cl $c signon)" = 4 ] && break; sleep 0.2; n=$((n + 1)); done
	[ $n -lt 300 ] || fail "$1: client $c is not on $3 ($(cl $c map) signon $(cl $c signon))"; done; }
level() { # <label> <variant|none> <recipe> <seed> <map>
	say "mission_next $2"; say "terrain_karst $3"; say "terrain_karst_features 63"; say "terrain_seed $4"; say "changelevel $5"; }

mkbase "$T/server"; mkbase "$T/clientA"; mkbase "$T/clientB"; : > "$T/cmdA.txt"; : > "$T/cmdB.txt"
exec 3<> "$fifo"
( cd "$repo" && exec timeout 1500 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/server" -dedicated 4 \
	-ip 127.0.0.1 -port "$port" +sys_ticrate .02 +deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub +terrain_hub_dwell 2 \
	+terrain_hub_boss_after 2 +mission_hold_time 60 +map workhub < "$fifo" > "$srv" 2>&1 ) &
pids+=($!)
wait_for "$srv" "hub: portal karst_new" 120 || fail "a: server did not reach the hub"
cat > "$T/clients.sh" <<J
#!/usr/bin/env bash
cd "$repo"
export SDL_VIDEODRIVER=wayland
unset DISPLAY
start() {
	timeout 1400 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/client\$1" -novr -nosound -window \\
		-width 640 -height 360 +name "Player\$1" +cl_terrain_probe 1 +cl_objective_debug 1 +cl_test_cmdfile "$T/cmd\$1.txt" +connect 127.0.0.1:$port > "$T/client\$1.log" 2>&1 &
	echo \$! >> "$T/clients.pids"
}
start A; sleep 3; start B
wait
J
chmod +x "$T/clients.sh"
printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$T/clients.sh" > "$T/sway.conf"
( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
	timeout 1450 sway --unsupported-gpu -c "$T/sway.conf" > "$T/sway.log" 2>&1 ) &
pids+=($!)
wait_for "$srv" "entered the game" 120 2 || fail "h: two clients did not join the hub"
M_A=0; M_B=0
got "h" "A B" "kind 1 phase 1 " 30
echo "ok h: both clients have the hub snapshot ($(last "$T/clientB.log" '^mission_obj: received'))"

# ---- s: the Karst Survey (the hub's karst_new recipe), then an older recipe ---------------------------
mark
level s survey 7 42 drgbox
expect "s" "^terrain: seed 42," 90
on_map "s" "A B" drgbox
got "s" "A B" "kind 2 phase 3 count 0/2 .* targets 2 " 40
echo "ok s1: survey (recipe 7): both targets ($(lastafter "$T/clientA.log" "$M_A" '^mission_obj: received'))"
expect "s" "mission: survey start" 40
mark; say "director_kill target0"
got "s" "A B" "kind 2 phase 3 count 1/2 .* targets 1 " 15
mark; say "director_kill target1"
got "s" "A B" "kind 2 phase 4 .* targets 1 " 15
echo "ok s2: then the survivor, then the beacon ($(lastafter "$T/clientB.log" "$M_B" '^mission_obj: received'))"
mark; say "director_goto beacon"
got "s" "A B" "kind 2 phase 5 " 20
echo "ok s3: extracted: mission complete on both clients"
mark
level s4 none 3 5 drgbox
expect "s4" "^terrain: seed 5," 90
got "s4" "A B" "kind 2 phase 3 count 0/2 .* targets 2 " 40
echo "ok s4: recipe 3 (no director) still has both targets: $(lastafter "$T/clientA.log" "$M_A" '^mission_obj: received')"

# ---- v: the vault on its seed ------------------------------------------------------------------------
mark
level v vaults 6 "$vseed" drgbox
expect "v" "^terrain: seed $vseed," 90
on_map "v" "A B" drgbox
got "v" "A B" "kind 3 phase 6 .* targets 1 " 40
GEN_V="$(lastafter "$T/clientA.log" "$M_A" '^mission_obj: received' | sed -E 's/.*gen ([0-9]+).*/\1/')"
echo "ok v1: seed $vseed vault, both clients: kill the ogre ($(lastafter "$T/clientA.log" "$M_A" '^mission_obj: received'))"
expect "v" "mission: vaults start" 40
mark; say "director_kill target0"
expect "v" "mission: vaults key_dropped guardian" 20
got "v" "A B" "kind 3 phase 7 .* targets 1 " 10
echo "ok v2: key on the ground, both clients have it as the target"
sleep 1; mark; say "mission_goto key"
expect "v" "mission: vaults key_taken PlayerA" 20
got "v" "A B" "kind 3 phase 8 .* carrier 1 targets 2 " 10
echo "ok v3: PlayerA carries it, both clients have carrier 1 and two targets ($(lastafter "$T/clientB.log" "$M_B" '^mission_obj: received'))"
# death before the ward: the key falls where the carrier was
mark; say "tel_hurt 0 500"
expect "v" "mission: vaults key_dropped carrier down" 10
got "v" "A B" "kind 3 phase 7 " 10
echo "ok v4: the carrier died before the ward broke: the key dropped, both clients see it on the ground"
sleep 3; tell A "+jump"; sleep 0.5; tell A "-jump"; sleep 2
mark; say "mission_goto key"
expect "v" "mission: vaults key_taken Player[AB]" 20 2
CARRIER="$(last "$srv" 'mission: vaults key_taken' | sed -E 's/.*key_taken Player(.).*/\1/')"
got "v" "A B" "kind 3 phase 8 " 10
mark; say "mission_goto ward"
expect "v" "mission: vaults ward_broken Player$CARRIER" 20
got "v" "A B" "kind 3 phase 9 " 10
echo "ok v5: Player$CARRIER retook the key and broke the ward; both clients: ward down ($(lastafter "$T/clientA.log" "$M_A" '^mission_obj: received'))"
# death after the ward: nothing drops, nothing can be retaken
S_WARD="$(lines "$srv")"
say "tel_hurt $([ "$CARRIER" = A ] && echo 0 || echo 1) 500"; sleep 3
tell "$CARRIER" "+jump"; sleep 0.5; tell "$CARRIER" "-jump"; sleep 2
say "mission_goto key"; sleep 2; say "mission_key"; sleep 1; say "mission_status"; sleep 1
tail -n +"$((S_WARD + 1))" "$srv" | grep -a -q -E 'mission: vaults key_(dropped|taken)' &&
	fail "v6: the key dropped or was taken after the ward broke: $(tail -n +"$((S_WARD + 1))" "$srv" | grep -a -E 'mission: vaults key_')"
lastafter "$srv" "$S_WARD" '^mission: vaults key' | grep -q "key used holder 0 ward broken" ||
	fail "v6: status after the ward: $(lastafter "$srv" "$S_WARD" '^mission: vaults key')"
lastafter "$srv" "$S_WARD" '^mission_key:' | grep -q "used on the ward" || fail "v6: mission_key after the ward: $(lastafter "$srv" "$S_WARD" '^mission_key:')"
for c in A B; do lastafter "$T/client$c.log" "$(eval echo \$M_$c)" '^mission_obj: received' | grep -q -E "kind 3 phase (9|4) " ||
	fail "v6: client $c left 'ward down': $(last "$T/client$c.log" '^mission_obj: received')"; done
echo "ok v6: Player$CARRIER died after the ward broke: no drop, no retake ($(lastafter "$srv" "$S_WARD" '^mission: vaults key'))"
expect "v7" "mission: vaults return_ambush" 50
echo "ok v7: the return ambush still came ($(last "$srv" 'mission: vaults return_ambush'))"
# disconnect and rejoin
mark; tell B "disconnect; connect 127.0.0.1:$port" # one line: a disconnected client reads no test commands
on_map "v8" "B" drgbox
got "v8" "B" "gen $GEN_V .*kind 3 phase 9 " 20
echo "ok v8: client B disconnected and rejoined: $(lastafter "$T/clientB.log" "$M_B" '^mission_obj: received')"

# ---- d: the drill ------------------------------------------------------------------------------------
mark
level d holdout 7 "$hseed" drgbig
expect "d" "^terrain: seed $hseed," 90
on_map "d" "A B" drgbig
got "d" "A" "kind 4 phase 10 .* targets 1 " 40
echo "ok d1: holdout, client A: find the drill"
say "director_test 1"; mark; say "mission_goto drill"
expect "d" "mission: holdout hold_started PlayerA" 20
got "d" "A" "kind 4 phase 11 count 1/3 " 10
sleep 3; mark; tell B "disconnect; connect 127.0.0.1:$port"
on_map "d" "B" drgbig
got "d" "B" "kind 4 phase 11 " 30
echo "ok d2: B left and joined again mid-hold: $(lastafter "$T/clientB.log" "$M_B" '^mission_obj: received')"
mark; say "mission_hold_radius 1"
expect "d" "mission: holdout hold_stalled" 10
got "d" "A B" "kind 4 phase 12 " 10
for c in A B; do after "$T/client$c.log" "$(eval echo \$M_$c)" "DRILL STALLED" 10 || fail "d3: client $c never showed DRILL STALLED"; done
T1="$(lastafter "$T/clientA.log" "$M_A" '^mission_obj: received .*phase 12' | sed -E 's/.*timer ([0-9-]+).*/\1/')"
sleep 4; say "mission_status"; sleep 1
T2="$(last "$srv" '^objective: gen .*timer' | sed -E 's/.*timer ([0-9-]+).*/\1/')"
[ "$T1" = "$T2" ] || fail "d3: the stalled countdown moved ($T1 -> $T2)"
echo "ok d3: stalled with the seconds standing at $T1: both clients got 'paused' and the DRILL STALLED centerprint"
mark; say "mission_hold_radius 700"
expect "d" "mission: holdout hold_resumed" 10
got "d" "A B" "kind 4 phase 11 " 10
mark; say "holdout_finish"
got "d" "A B" "kind 4 phase 4 .* targets 1 " 10
echo "ok d4: resumed, then through: both clients have the extraction beacon"
GEN_D="$(lastafter "$T/clientA.log" "$M_A" '^mission_obj: received' | sed -E 's/.*gen ([0-9]+).*/\1/')"

# ---- m: map reset ------------------------------------------------------------------------------------
mark; say "mission_next none"; say "changelevel workhub"
on_map "m" "A B" workhub
got "m" "A B" "kind 1 " 20
for c in A B; do
	G="$(lastafter "$T/client$c.log" "$(eval echo \$M_$c)" '^mission_obj: received' | sed -E 's/.*gen ([0-9]+).*/\1/')"
	[ "$G" -gt "$GEN_D" ] || fail "m: client $c generation $G is not newer than the holdout's $GEN_D"
	tail -n +"$(( $(eval echo \$M_$c) + 1 ))" "$T/client$c.log" | grep -a -E '^probe: map workhub' | grep -q -E 'phase (4|10|11|12)$' &&
		fail "m: client $c showed a holdout phase on the hub"
done
echo "ok m: back on the hub, generation $GEN_D -> $G, no stale cave snapshot on either client"

# ---- t: the Titan ------------------------------------------------------------------------------------
mark; say "changelevel giant_glacier"
on_map "t" "A B" giant_glacier
got "t" "A B" "kind 6 phase 15 count 0/2 .* targets 2 " 30
mark; say "giant_break 0"
got "t" "A B" "kind 6 phase 15 count 1/2 .* targets 1 " 10
mark; say "giant_break 1"
got "t" "A B" "kind 6 phase 16 .* targets 1 " 10
echo "ok t1: knees 0/2 -> 1/2 -> lift ($(lastafter "$T/clientA.log" "$M_A" '^mission_obj: received'))"
mark; say "giant_defeat"
got "t" "A B" "kind 6 phase 18 " 10
echo "ok t2: Titan fallen on both clients"
echo "PASS: objective snapshot and rule fixes; logs in $T"
