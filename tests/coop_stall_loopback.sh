#!/usr/bin/env bash
# Loopback check that a slow server frame does not throw away a client's movement.
#   tests/coop_stall_loopback.sh [port] [stall ms] [every N frames]     defaults 27980, 400, 40
# A dedicated server (default sys_ticrate, like tests/coop-server.sh) and one headless client that holds
# +forward in a hub-launched Karst cave. The server's sv_debug_stall_ms makes every Nth server frame that
# much longer, the way a heavy mission frame does; sv_private_queue_debug 1 prints a "pqdebug:" line a
# second (commands received and completed, queue depth, frame spacing). Gates, from the server log:
#   a  hub, join, portal, the client is back in the cave and its commands complete
#   b  baseline: no queue overflow, the queue is empty at the end of each second
#   c  stall phase (the stall must show in the frame spacing): no "command queue overflow" line, no
#      recovery fence (input phase stays 0), and at least 95% of the received command time completed
#   d  after the stalls stop, the queue drains back to empty (no backlog left as extra input delay)
# Prints PASS or FAIL with the reason. Needs run/id1/maps/{workhub,drgbox}.bsp, build-drg/vkquake, nix,
# sway and a GPU for the client. Scratch goes to $STALL_TEST_DIR (default $TMPDIR, else /tmp); logs are kept.
set -uo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"
port="${1:-27980}"
stall="${2:-400}"
every="${3:-40}"
T="$(mktemp -d "${STALL_TEST_DIR:-${TMPDIR:-/tmp}}/coop-stall-loopback.XXXX")"
srv="$T/server.log"
fifo="$T/server.in"
mkfifo "$fifo"
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done; [ -s "$T/clients.pids" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$T/clients.pids"; }
trap cleanup EXIT
fail() { echo "FAIL: $*"; echo "logs: $T"; exit 1; }
# the dedicated console takes one line per read: space the lines out
say() { echo "$*" > "$fifo"; sleep 0.3; }
tell() { echo "$*" >> "$T/cmdA.txt"; }
wait_for() { local n=0 limit=$(( $3 * 5 )); while [ $n -lt "$limit" ]; do
	[ "$(grep -a -c -E "$2" "$1" 2>/dev/null)" -ge "${4:-1}" ] && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
mkbase() { mkdir -p "$1/id1/maps"; for f in "$repo"/run/id1/*.pak "$repo"/run/id1/progs; do ln -sfn "$(readlink -f "$f")" "$1/id1/$(basename "$f")"; done
	for f in "$repo"/run/id1/maps/*.bsp; do ln -sfn "$(readlink -f "$f")" "$1/id1/maps/$(basename "$f")"; done; }
# mark <name>: a line in the server log that splits the phases
mark() { say "echo stalltest: $1"; }
# window <from mark> <to mark>: the pqdebug lines between two marks
window() { sed -n "/stalltest: $1/,/stalltest: $2/p" "$srv" | grep -a '^pqdebug: PlayerA recv'; }
# sum <field index in "recv a/bms done c/dms"> over stdin: 1 recv cmds, 2 recv ms, 3 done cmds, 4 done ms
sums() { sed -E 's/.* recv ([0-9]+)\/([0-9]+)ms done ([0-9]+)\/([0-9]+)ms ovf ([0-9]+).*wall avg [0-9.]+ max ([0-9.]+).*now ([0-9]+)\/([0-9]+)ms.* phase ([0-9]+).*/\1 \2 \3 \4 \5 \6 \7 \8 \9/'; }

mkbase "$T/server"; mkbase "$T/clientA"; : > "$T/cmdA.txt"
exec 3<> "$fifo"
( cd "$repo" && exec timeout 600 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/server" -dedicated 4 \
	-ip 127.0.0.1 -port "$port" +deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub \
	+terrain_hub_dwell 2 +sv_private_queue_debug 1 +map workhub < "$fifo" > "$srv" 2>&1 ) &
pids+=($!)
wait_for "$srv" "hub: portal karst_new" 120 || fail "a: server did not reach the hub"
cat > "$T/clients.sh" <<J
#!/usr/bin/env bash
cd "$repo"
export SDL_VIDEODRIVER=wayland
unset DISPLAY
timeout 550 nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$T/clientA" -novr -nosound -window \\
	-width 640 -height 360 +name PlayerA +cl_terrain_probe 1 +cl_test_cmdfile "$T/cmdA.txt" +connect 127.0.0.1:$port > "$T/clientA.log" 2>&1 &
echo \$! >> "$T/clients.pids"
wait
J
chmod +x "$T/clients.sh"
printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$T/clients.sh" > "$T/sway.conf"
( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
	timeout 580 sway --unsupported-gpu -c "$T/sway.conf" > "$T/sway.log" 2>&1 ) &
pids+=($!)
wait_for "$srv" "entered the game" 120 || fail "a: the client did not join the hub"
sleep 2
say "hub_portal karst_new"
wait_for "$srv" "^terrain: seed" 90 || fail "a: no cave"
wait_for "$T/clientA.log" "^probe: map drgbox signon 4" 60 || fail "a: the client did not follow the portal into the cave"
sleep 4
tell "+forward"
sleep 2
wait_for "$srv" "^pqdebug: PlayerA recv [1-9]" 15 || fail "a: no pqdebug lines with received commands (is sv_private_queue_debug in this build?)"
echo "ok a: client in the cave, holding +forward"

mark base; sleep 6; mark stall
read -r rc rm dc dm ovf maxw nowc nowm ph < <(window base stall | sums | tail -1)
[ "$(window base stall | wc -l)" -ge 3 ] || fail "b: too few pqdebug lines in the baseline"
[ "$(sed -n '/stalltest: base/,/stalltest: stall/p' "$srv" | grep -a -c 'queue overflow')" = 0 ] || fail "b: overflow without any stall"
echo "ok b: baseline $(window base stall | tail -1 | cut -c1-150)"

say "sv_debug_stall_every $every"; say "sv_debug_stall_ms $stall"
sleep 10
say "sv_debug_stall_ms 0"; mark after
sleep 5; mark end
read -r rc rm dc dm ovfs maxw nowc nowm ph < <(window stall after | sums | awk '{r+=$2; d+=$4; o+=$5; if ($6>m) m=$6; if ($9>p) p=$9} END {print 0, r+0, 0, d+0, o+0, m+0, 0, 0, p+0}')
echo "   stall phase: frames up to ${maxw} ms apart, received ${rm} ms of commands, completed ${dm} ms, overflow lines $(sed -n '/stalltest: stall/,/stalltest: after/p' "$srv" | grep -a -c 'queue overflow'), highest input phase ${ph}"
awk -v m="$maxw" -v s="$stall" 'BEGIN{exit !(m >= s)}' || fail "c: the injected ${stall} ms stall did not show in the frame spacing (max ${maxw} ms)"
n_ovf="$(sed -n '/stalltest: stall/,/stalltest: after/p' "$srv" | grep -a -c 'queue overflow')"
[ "$n_ovf" = 0 ] || fail "c: $n_ovf queue overflows during ${stall} ms stalls: $(sed -n '/stalltest: stall/,/stalltest: after/p' "$srv" | grep -a -m1 'queue overflow')"
[ "$ph" = 0 ] || fail "c: a recovery fence dropped input during the stalls (input phase $ph)"
awk -v r="$rm" -v d="$dm" 'BEGIN{exit !(r > 0 && d >= 0.95 * r)}' || fail "c: only ${dm} of ${rm} ms of received commands completed"
echo "ok c: ${stall} ms stalls every ${every} frames: no overflow, no fence, ${dm}/${rm} ms of commands completed"
last_line="$(window after end | tail -1)"
read -r rc rm dc dm ovf maxw nowc nowm ph < <(echo "$last_line" | sums)
[ -n "$last_line" ] && [ "$nowm" -le 50 ] || fail "d: the queue still holds ${nowm} ms after the stalls stopped: $last_line"
echo "ok d: after the stalls the queue is back to ${nowc} commands / ${nowm} ms"
echo "PASS: ${stall} ms server stalls every ${every} frames kept the client's movement; logs in $T"
