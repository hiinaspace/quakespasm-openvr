#!/usr/bin/env bash
# One-command inspection loop for Under the Workshop: a private dedicated co-op server (own config dir, own port) and,
# optionally, a client, set up on a chosen mission and cave seed.
#
#   tests/utw-try.sh holdout 8              Drill Holdout, seed 8, player put next to the drill
#   tests/utw-try.sh survey 80              Karst Survey, seed 80 (player stays at the start)
#   tests/utw-try.sh vault 71               Vault Run, seed 71 (player put next to the warded guardian)
#   tests/utw-try.sh worm 5                 Worm Hunt, seed 5
#   tests/utw-try.sh titan                  the Glacier Titan (hub_portal titan, unlocked)
#   tests/utw-try.sh hub                    the workhub, nothing else
#   tests/utw-try.sh free                   the workhub exactly as the live server runs it: random seeds, no teleports
#
# Mission modes load the cave directly (as tests/director_mission.sh does), so the seed is the one you asked for;
# `mission_next` and `mission_goto` are used for that setup only, and extraction does not return to the hub (the
# portal loop is `free`, whose seeds are random and printed). `--at start` skips the teleport.
#
# Options (before or after the mode):
#   --client desktop|headless|none   desktop: a window on this display (default when DISPLAY or WAYLAND_DISPLAY is
#                                    set); headless: a client in a headless sway on the GPU (no window on anyone's
#                                    screen); none: server only, join it yourself (the joining line is printed)
#   --at start|drill|beacon|key|ward   where mission_goto puts the first player once in (default: holdout drill,
#                                    vault ward guardian, otherwise start). Ignored by hub, titan and free
#   --port N                         default 26010; 26010-26019 only (26000 is the live server)
#   --name NAME                      client player name (default utw)
#   --cvar NAME=VALUE                extra server cvar, repeatable (e.g. --cvar terrain_layout_players=2)
#   --ccvar NAME=VALUE               extra client cvar, repeatable
#   --server-arg ARG / --client-arg ARG   one raw engine argument, repeatable
#   --seconds N                      stop everything after N seconds (default: until the client closes or Ctrl-C)
#   --keep                           leave the server running when the client closes (needs --seconds or Ctrl-C)
#   --home DIR                       scratch root, default /tmp/utw-try (config dirs, sessions, logs)
#   --calm                           no director, no crawlers, no hold waves: a drill you can look at (without it the
#                                    holdout starts at once and the first wave reaches an idle player in about 3 s)
#   --quiet-client                   client gets -nosound
#   everything after `--` goes to the server engine verbatim.
#
# Environment: UTW_DATA (a directory with pak0.pak, progs/, maps/; default ./run/id1, else the weekend checkout's),
# UTW_BUILD (default ./build-drg), UTW_CFG (a vkQuake.cfg to seed the client with).
#
# Everything lands in $HOME_DIR (default /tmp/utw-try):
#   srv/ and cli/            the engine base dirs (config, saves), isolated from the live server and the installed game
#   sessions/<stamp>-server/ and <stamp>-client/   telemetry, demos and console logs, one shared <stamp> for both so
#                            `tools/session/pair.py` can match a client demo to the server map and time (F7 works)
#   server.in                the server console: `echo mission_status > <home>/server.in`
#   utw-try.json             what this run was (revision, seed, ports, timings)
# Stop with Ctrl-C; the script only stops processes it started.
set -uo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
T0="$(date +%s.%N)"
now() { date +%s.%N; }
since() { awk -v a="$T0" -v b="$(now)" 'BEGIN{printf "%.1f", b - a}'; }
die() { echo "utw-try: $*" >&2; exit 2; }

mode="" seed="" client="" at="" port=26010 pname="utw" seconds=0 keep=0 quiet=0 calm=0
home_dir="${UTW_HOME:-/tmp/utw-try}"
scvars=() ccvars=() sargs=() cargs=()
if [ -z "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then client_default=headless; else client_default=desktop; fi

while [ $# -gt 0 ]; do
	case "$1" in
		--client) client="$2"; shift 2 ;;
		--at) at="$2"; shift 2 ;;
		--port) port="$2"; shift 2 ;;
		--name) pname="$2"; shift 2 ;;
		--cvar) scvars+=("${2%%=*}" "${2#*=}"); shift 2 ;;
		--ccvar) ccvars+=("${2%%=*}" "${2#*=}"); shift 2 ;;
		--server-arg) sargs+=("$2"); shift 2 ;;
		--client-arg) cargs+=("$2"); shift 2 ;;
		--seconds) seconds="$2"; shift 2 ;;
		--keep) keep=1; shift ;;
		--home) home_dir="$2"; shift 2 ;;
		--quiet-client) quiet=1; shift ;;
		--calm) calm=1; shift ;;
		-h|--help) sed -n 2,40p "$0"; exit 0 ;;
		--) shift; sargs+=("$@"); break ;;
		-*) die "unknown option $1 (see --help)" ;;
		*) if [ -z "$mode" ]; then mode="$1"; elif [ -z "$seed" ] && [[ "$1" =~ ^[0-9]+$ ]]; then seed="$1"; else die "unexpected argument $1"; fi; shift ;;
	esac
done
[ -n "$mode" ] || { sed -n 2,12p "$0"; exit 2; }
client="${client:-$client_default}"
case "$client" in desktop|headless|none) ;; *) die "--client desktop|headless|none" ;; esac
[[ "$port" =~ ^[0-9]+$ ]] || die "bad port"
{ [ "$port" -ge 26010 ] && [ "$port" -le 26019 ]; } || die "port $port is outside 26010-26019 (26000 is the live server)"
[[ "$pname" =~ ^[A-Za-z0-9_]+$ ]] || die "--name: letters, digits, underscore"

# mode -> recipe, shell map, mission
recipe="" map="" mission="" hubmode=0 default_at="start" label=""
case "$mode" in
	survey)  recipe=7; map=drgbox; mission=survey; label="Karst Survey" ;;
	vault|vaults) mode=vault; recipe=6; map=drgbox; mission=vaults; default_at=ward; label="Vault Run" ;;
	holdout) recipe=7; map=drgbig; mission=holdout; default_at=drill; label="Drill Holdout" ;;
	worm)    recipe=0; map=drgbig; mission=worm; label="Worm Hunt" ;;
	titan)   hubmode=1; map=workhub; label="Glacier Titan (via hub_portal titan)" ;;
	hub)     hubmode=1; map=workhub; label="workhub" ;;
	free)    hubmode=1; map=workhub; label="workhub, live-server setup, no setup commands" ;;
	*) die "mode: survey|vault|holdout|worm|titan|hub|free" ;;
esac
if [ "$hubmode" = 0 ]; then
	seed="${seed:-1}"
	{ [ "$seed" -ge 1 ] && [ "$seed" -le 99999 ]; } || die "seed 1-99999"
	at="${at:-$default_at}"
	case "$at" in start|drill|beacon|key|ward) ;; *) die "--at start|drill|beacon|key|ward" ;; esac
elif [ -n "$seed" ]; then
	die "$mode takes no seed (portal seeds are random; use survey|vault|holdout|worm)"
fi

# data and engine
data="${UTW_DATA:-}"
if [ -z "$data" ]; then
	if [ -e "$repo/run/id1/pak0.pak" ]; then data="$repo/run/id1"; else data=/home/s/code/Quakespasm-VR-weekend/run/id1; fi
fi
build="${UTW_BUILD:-$repo/build-drg}"
[ -x "$build/vkquake" ] || die "$build/vkquake is missing: nix develop -c meson setup build-drg --buildtype=release -Dwerror=false && nix develop -c ninja -C build-drg (through local-job)"
[ -e "$data/pak0.pak" ] || die "$data/pak0.pak is missing (set UTW_DATA)"
need=(workhub drgbox drgbig); for m in "${need[@]}"; do [ -e "$data/maps/$m.bsp" ] || die "$data/maps/$m.bsp is missing"; done
if ss -H -lun "sport = :$port" 2>/dev/null | grep -q .; then die "UDP port $port is in use"; fi

# isolated base dirs and the shared sessions folder
stamp="$(date +%Y%m%d-%H%M%S)-$mode${seed:+-$seed}"
sess_root="$home_dir/sessions"
mkdir -p "$sess_root" "$home_dir/srv/id1" "$home_dir/cli/id1"
for b in srv cli; do
	d="$home_dir/$b/id1"
	ln -sfn "$(readlink -f "$data/pak0.pak")" "$d/pak0.pak"
	ln -sfn "$(readlink -f "$data/progs")" "$d/progs"
	mkdir -p "$d/maps"
	for f in "$data"/maps/*.bsp; do ln -sfn "$(readlink -f "$f")" "$d/maps/$(basename "$f")"; done
	ln -sfn "$sess_root" "$d/sessions"
done
[ -n "${UTW_CFG:-}" ] && [ -e "$UTW_CFG" ] && cp -n "$UTW_CFG" "$home_dir/cli/id1/vkQuake.cfg"
sess_s="$sess_root/$stamp-server"; sess_c="$sess_root/$stamp-client"
mkdir -p "$sess_s"; [ "$client" = none ] || mkdir -p "$sess_c"
slog="$sess_s/server-console.log"; clog="$sess_c/client-console.log"
fifo="$home_dir/server.in"; rm -f "$fifo"; mkfifo "$fifo"
: > "$slog"

# what this run is
rev="$(git -C "$repo" rev-parse --short=8 HEAD 2>/dev/null || echo unknown)"
dirty=""; [ -n "$(git -C "$repo" status --porcelain --untracked-files=no 2>/dev/null)" ] && dirty="+dirty"
sum() { [ -e "$1" ] && sha1sum "$(readlink -f "$1")" | cut -c1-8 || echo missing; }
mapsum="workhub=$(sum "$data/maps/workhub.bsp") drgbox=$(sum "$data/maps/drgbox.bsp") drgbig=$(sum "$data/maps/drgbig.bsp") pak0=$(stat -c %s "$(readlink -f "$data/pak0.pak")")B"
engine_time="$(date -r "$build/vkquake" +%Y-%m-%dT%H:%M:%S)"
echo "utw-try: $label"
echo "utw-try: revision $rev$dirty  engine built $engine_time  ($build)"
echo "utw-try: maps $mapsum"
[ "$hubmode" = 0 ] && echo "utw-try: seed $seed  recipe $recipe  map $map  mission $mission  at $at"
echo "utw-try: port $port  stamp $stamp  sessions $sess_root"

# processes this script starts
spids=() cleaned=0
stop_all() {
	[ "$cleaned" = 1 ] && return; cleaned=1
	echo quit > "$fifo" 2>/dev/null &
	local w=0; while [ $w -lt 20 ]; do kill -0 "${spids[0]:-0}" 2>/dev/null || break; sleep 0.25; w=$((w + 1)); done
	for p in "${spids[@]}" ${cpids[@]+"${cpids[@]}"}; do kill "$p" 2>/dev/null; done
	[ -s "$home_dir/client.pids" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$home_dir/client.pids"
	wait 2>/dev/null
}
cpids=()
trap 'stop_all' EXIT
trap 'echo; echo "utw-try: stopping"; exit 130' INT TERM

wait_for() { # file regexp seconds [count]
	local n=0 limit=$(( $3 * 10 ))
	while [ $n -lt "$limit" ]; do
		[ "$(grep -a -c -E "$2" "$1" 2>/dev/null)" -ge "${4:-1}" ] && return 0
		sleep 0.1; n=$((n + 1))
	done; return 1
}
say() { echo "$*" > "$fifo"; }

# server arguments
sa=(-basedir "$home_dir/srv" -dedicated 4 -ip 127.0.0.1 -port "$port" +deathmatch 0 +coop 1 +skill 1 +tel_session "$stamp-server")
if [ "$hubmode" = 1 ]; then
	sa+=(+terrain_hub workhub)
	[ "$mode" = titan ] && sa+=(+terrain_hub_boss_after 0)
	sa+=(+map workhub)
else
	sa+=(+terrain_karst "$recipe" +terrain_karst_features 63 +terrain_seed "$seed" +mission_next "$mission")
	[ "$mission" = worm ] && sa+=(+terrain_worm 1)
fi
for ((i = 0; i < ${#scvars[@]}; i += 2)); do sa+=("+${scvars[i]}" "${scvars[i+1]}"); done
[ "$calm" = 1 ] && sa+=(+terrain_director 0 +terrain_crawlers 0 +mission_hold_waves 0)
sa+=("${sargs[@]}")
[ "$hubmode" = 0 ] && sa+=(+map "$map")

{
	echo "utw-try: revision $rev$dirty engine $engine_time maps $mapsum"
	echo "utw-try: mode $mode seed ${seed:--} at ${at:--} port $port stamp $stamp"
	echo "utw-try: server args ${sa[*]}"
} | tee -a "$slog" > "$sess_s/utw-try.txt"
echo "utw-try: server console $slog   (type into it: echo mission_status > $fifo)"

exec 3<> "$fifo"
( cd "$repo" && exec nix develop -c stdbuf -oL -eL "$build/vkquake" "${sa[@]}" < "$fifo" >> "$slog" 2>&1 ) &
spids+=($!)
t_spawn="$(since)"
if [ "$hubmode" = 0 ]; then
	wait_for "$slog" "^terrain: seed ${seed}," 90 || { echo "utw-try: the server did not generate the cave (see $slog)"; exit 1; }
else
	wait_for "$slog" "Spawn|Clients|Entities|Game|Dedicated|Server" 30 || true
fi
t_server="$(since)"
echo "utw-try: server up with the map loaded at ${t_server}s"
grep -a -E "^terrain: seed|^mission: (marks|holdout|vaults|worm|survey)|^director: armed" "$slog" | sed 's/^/utw-try: server: /' | head -8

# the client
cmd_join="tests/coop-join.sh 127.0.0.1:$port   (or: nix develop -c ./build-drg/vkquake -basedir <own dir> -novr +connect <this host>:$port)"
t_client=""
ca=(-basedir "$home_dir/cli" -novr -window -width 1280 -height 720 +name "$pname" +tel_session "$stamp-client" +tel_demo 1)
[ "$quiet" = 1 ] && ca+=(-nosound)
for ((i = 0; i < ${#ccvars[@]}; i += 2)); do ca+=("+${ccvars[i]}" "${ccvars[i+1]}"); done
ca+=("${cargs[@]}" +connect "127.0.0.1:$port")
case "$client" in
	desktop)
		( cd "$repo" && exec nix develop -c stdbuf -oL -eL "$build/vkquake" "${ca[@]}" >> "$clog" 2>&1 ) &
		cpids+=($!)
		echo "utw-try: desktop client started (console $clog)" ;;
	headless)
		cat > "$home_dir/client-job.sh" <<J
#!/usr/bin/env bash
cd "$repo"
export SDL_VIDEODRIVER=wayland
unset DISPLAY
nix develop -c stdbuf -oL -eL "$build/vkquake" ${ca[*]@Q} -nosound >> "$clog" 2>&1 &
echo \$! >> "$home_dir/client.pids"
wait
swaymsg exit
J
		chmod +x "$home_dir/client-job.sh"; : > "$home_dir/client.pids"
		printf 'output HEADLESS-1 resolution 1280x720\nexec %s\n' "$home_dir/client-job.sh" > "$home_dir/sway.conf"
		( env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 sway --unsupported-gpu -c "$home_dir/sway.conf" > "$home_dir/sway.log" 2>&1 ) &
		cpids+=($!)
		echo "utw-try: headless client started (console $clog)" ;;
	none) echo "utw-try: no client; join with: $cmd_join" ;;
esac

t_in="" t_mission="" t_goto=""
if [ "$client" != none ]; then
	if wait_for "$slog" "entered the game" 90; then
		t_in="$(since)"; echo "utw-try: client in the game at ${t_in}s (first frame on a client is at or just before this)"
	else
		echo "utw-try: the client did not join within 90 s (see $clog)"
	fi
fi
if [ "$hubmode" = 0 ] && [ -n "$t_in" ]; then
	wait_for "$slog" "mission: $mission start|director: mission started" 20 && t_mission="$(since)"
	if [ "$at" != start ]; then
		before="$(grep -a -c 'mission_goto:' "$slog")"
		say "mission_goto $at"
		wait_for "$slog" "mission_goto:" 8 $((before + 1)) && t_goto="$(since)"
		grep -a 'mission_goto:' "$slog" | tail -1 | sed 's/^/utw-try: /'
	fi
	say mission_status
elif [ "$mode" = titan ] && [ -n "$t_in" ]; then
	sleep 1; say "hub_portal titan"; wait_for "$slog" "giant_glacier|Titan" 30 && t_mission="$(since)"
fi
grep -a -E "^mission: marks" "$slog" | tail -1 | sed 's/^/utw-try: /'

cat > "$home_dir/utw-try.json" <<J
{"revision":"$rev$dirty","engine_built":"$engine_time","mode":"$mode","seed":"${seed:-}","recipe":"${recipe:-}","map":"$map","mission":"${mission:-}","at":"${at:-}","port":$port,
 "stamp":"$stamp","server_session":"$sess_s","client_session":"$sess_c","client":"$client",
 "seconds":{"server_up":${t_server:-null},"client_in_game":${t_in:-null},"mission_started":${t_mission:-null},"teleported":${t_goto:-null}}}
J
cp "$home_dir/utw-try.json" "$sess_s/utw-try.json"
echo "utw-try: READY  command to server-up ${t_server}s, in game ${t_in:--}s, mission ${t_mission:--}s  (details: $home_dir/utw-try.json)"
echo "utw-try: F7 bookmarks; pair a bookmark with its demo: uv run --with mcap python tools/session/pair.py $sess_root --stamp $stamp"

if [ "$seconds" -gt 0 ] 2>/dev/null; then
	sleep "$seconds"
elif [ "$client" = none ] || [ "$keep" = 1 ]; then
	wait "${spids[0]}"
elif [ "${#cpids[@]}" -gt 0 ]; then
	wait "${cpids[0]}"
fi
echo "utw-try: done after $(since)s"
