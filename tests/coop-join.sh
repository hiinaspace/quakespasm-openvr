#!/usr/bin/env bash
# Desktop (no headset) client that joins a coop server.
#   tests/coop-join.sh <host[:port]> [extra engine arguments]      e.g. tests/coop-join.sh 127.0.0.1:26000
# The client needs the same maps as the server (workhub.bsp, drgbox.bsp in run/id1/maps).
set -euo pipefail
[ $# -ge 1 ] || { echo "usage: $0 <host[:port]> [engine arguments]" >&2; exit 1; }
target="$1"
shift
cd "$(dirname "$0")/.."
# Telemetry (docs/telemetry.md): the client writes its MCAP, a demo per map (tel_demo 1) and this
# console log into run/id1/sessions/<stamp>/. F7 (bookmark) marks a moment for the session report.
stamp="${TEL_SESSION:-$(date +%Y%m%d-%H%M%S)-client}"
session="run/id1/sessions/$stamp"
mkdir -p "$session"
echo "telemetry session folder: $PWD/$session"
nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$PWD/run" -novr +tel_session "$stamp" +tel_demo 1 "$@" +connect "$target" 2>&1 \
	| tee -a "$session/client-console.log"
