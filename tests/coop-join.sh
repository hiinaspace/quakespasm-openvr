#!/usr/bin/env bash
# Desktop (no headset) client that joins a coop server.
#   tests/coop-join.sh <host[:port]> [extra engine arguments]      e.g. tests/coop-join.sh 127.0.0.1:26000
# The client needs the same maps as the server (workhub.bsp, drgbox.bsp in run/id1/maps).
set -euo pipefail
[ $# -ge 1 ] || { echo "usage: $0 <host[:port]> [engine arguments]" >&2; exit 1; }
target="$1"
shift
cd "$(dirname "$0")/.."
exec nix develop -c ./build-drg/vkquake -basedir "$PWD/run" -novr "$@" +connect "$target"
