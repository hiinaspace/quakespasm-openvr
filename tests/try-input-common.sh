#!/usr/bin/env bash
# Shared body of tests/try-input-x11.sh and tests/try-input-wayland.sh (sourced, not run).
# Starts a private dedicated coop server on port 26020 (a `job serve`, stopped on exit), joins it with
# a desktop client on the forced SDL video driver, and writes the capture diagnostics
# (in_debug_capture 2, Quake/in_sdl.c) to a log whose path is printed at the end.
#
# Environment overrides (all optional):
#   TRY_PORT=26020     server port           TRY_SERVER_LIMIT=30m  server time limit
#   TRY_ARGS="..."     extra client engine args, e.g. TRY_ARGS="+vid_fullscreen 1" for the fullscreen pass
#   TRY_SERVER_ONLY=1  start the server, print how to join, and stop on Enter (no client)
#   TRY_CLIENT_TIMEOUT=SECS  stop the client after SECS (headless checks); default: no limit
# Never touches port 26000 or the live server's worktree.
set -uo pipefail

backend="$1" # x11 | wayland
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$repo"
port="${TRY_PORT:-26020}"
case "$port" in 2602[0-9]) ;; *) echo "TRY_PORT must be 26020-26029 (26000 is the live server)" >&2; exit 2 ;; esac
stamp="$(date +%Y%m%d-%H%M%S)"
logdir="${TRY_LOGDIR:-/tmp/utw-input-try/$stamp-$backend}"
mkdir -p "$logdir"
clientlog="$logdir/client.log"
serverlog="$logdir/server.log"
engine="$repo/build-drg/vkquake"
[ -x "$engine" ] || { echo "missing $engine (build: nix develop -c meson setup build-drg --buildtype=release -Dwerror=false && ninja -C build-drg)" >&2; exit 1; }

# --- private base dir with read-only links to the game data (never sessions/saves of the live server)
weekend="${TRY_DATA_FROM:-$HOME/code/Quakespasm-VR-weekend/run/id1}"
base="$repo/run"
mkdir -p "$base/id1/maps"
for f in pak0.pak progs; do
	[ -e "$base/id1/$f" ] || { [ -e "$weekend/$f" ] && ln -s "$weekend/$f" "$base/id1/$f"; }
done
for m in workhub drgbox drgbig drgarena; do
	[ -e "$base/id1/maps/$m.bsp" ] || { [ -e "$weekend/maps/$m.bsp" ] && ln -s "$weekend/maps/$m.bsp" "$base/id1/maps/$m.bsp"; }
done
[ -e "$base/id1/pak0.pak" ] || { echo "no pak0.pak: set TRY_DATA_FROM to a dir holding pak0.pak, progs/, maps/" >&2; exit 1; }
for m in workhub drgbox; do
	[ -e "$base/id1/maps/$m.bsp" ] || { echo "$base/id1/maps/$m.bsp missing" >&2; exit 1; }
done

# --- server (a managed job; never nohup/setsid)
echo "== server: port $port, log $serverlog"
jobid_line="$(job serve --name "utw-input-$port" --limit "${TRY_SERVER_LIMIT:-30m}" -- \
	nix develop -c stdbuf -oL -eL "$engine" -basedir "$base" -dedicated 4 -port "$port" \
	+deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub +map workhub 2>&1 | tail -3)"
echo "$jobid_line"
jobid="$(printf '%s\n' "$jobid_line" | grep -o "utw-input-$port\.[0-9]*" | tail -1)"
[ -n "$jobid" ] || jobid="utw-input-$port"
stop_server() { [ -n "${jobid:-}" ] && job stop "$jobid" >/dev/null 2>&1; }
cleanup() {
	stop_server
	[ -f "$HOME/.local/state/job/$jobid/log" ] && cp "$HOME/.local/state/job/$jobid/log" "$serverlog" 2>/dev/null
	echo
	echo "================ capture log ($backend) ================"
	echo "client log: $clientlog"
	echo "server log: $serverlog"
	if [ -s "$clientlog" ]; then
		echo "backend line: $(grep -m1 -o 'drv=[a-z0-9]*' "$clientlog" || echo 'none (cvar not applied?)')"
		echo "incap lines: $(grep -c '\[incap ' "$clientlog")  mouse-leave events: $(grep -c 'WINDOW_MOUSE_LEAVE' "$clientlog")" \
			" want!=sdl mismatches: $(grep -c 'want!=sdl' "$clientlog")  motion samples outside window: $(grep -o 'pos_outside_window=[0-9]*' "$clientlog" | awk -F= '{s+=$2} END{print s+0}')"
	fi
	echo "send back: the client log (and say: windowed or fullscreen, what escaped when)."
}
trap cleanup EXIT

# wait for the map to load (server console is the job log)
slog="$HOME/.local/state/job/$jobid/log"
ready=0
for _ in $(seq 1 120); do
	if grep -q "Server spawned\|Spawned\|workhub" "$slog" 2>/dev/null && grep -qi "dedicated\|Spawn\|vkQuake\|Quakespasm" "$slog" 2>/dev/null; then ready=1; break; fi
	sleep 1
done
[ "$ready" = 1 ] && echo "== server up (see $slog)" || echo "== WARNING: server not confirmed ready after 120s; see $slog" >&2

if [ "${TRY_SERVER_ONLY:-0}" = 1 ]; then
	echo "join with: SDL_VIDEODRIVER=$backend $engine -basedir $base -novr +connect 127.0.0.1:$port"
	read -r -p "Enter to stop the server " _
	exit 0
fi

# --- client on the forced backend, capture log on
export SDL_VIDEODRIVER="$backend" SDL_VIDEO_DRIVER="$backend"
echo "== client: SDL_VIDEODRIVER=$backend, in_debug_capture 2"
echo "== routine: README tests/try-input-README.md (spin fast, wheel, release, console, workspace switch; x3)"
# shellcheck disable=SC2086
${TRY_CLIENT_TIMEOUT:+timeout "$TRY_CLIENT_TIMEOUT"} nix develop -c stdbuf -oL -eL "$engine" -basedir "$base" -novr \
	+in_debug_capture 2 ${TRY_ARGS:-} +connect "127.0.0.1:$port" 2>&1 | tee "$clientlog"
