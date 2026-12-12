#!/usr/bin/env bash
# Dedicated coop server that starts on the hub map (needs no GPU, window or sound).
#   tests/coop-server.sh [port] [extra engine arguments]      port defaults to 26000
# 4 player slots, coop on, terrain_hub set so a finished Karst Survey returns everyone to the hub.
# Needs workhub.bsp and drgbox.bsp in run/id1/maps (see docs/coop.md). Stop it with Ctrl-C, or type
# `quit` here. Console commands typed here: hub_portal karst_new | flight_first, karst_finish, status.
set -euo pipefail
port="${1:-26000}"
shift || true
cd "$(dirname "$0")/.."
for m in workhub drgbox; do
	[ -e "run/id1/maps/$m.bsp" ] || { echo "run/id1/maps/$m.bsp is missing (see docs/coop.md)" >&2; exit 1; }
done
# Telemetry (docs/telemetry.md): the server writes one MCAP per map into run/id1/sessions/<stamp>/,
# and its console is kept there too (a dedicated server has no condump).
stamp="${TEL_SESSION:-$(date +%Y%m%d-%H%M%S)-server}"
session="run/id1/sessions/$stamp"
mkdir -p "$session"
echo "telemetry session folder: $PWD/$session"
nix develop -c stdbuf -oL -eL ./build-drg/vkquake -basedir "$PWD/run" -dedicated 4 -port "$port" \
	+deathmatch 0 +coop 1 +skill 1 +terrain_hub workhub +tel_session "$stamp" +map workhub "$@" 2>&1 | tee -a "$session/server-console.log"
