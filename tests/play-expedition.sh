#!/usr/bin/env bash
# Local desktop practice in a private game directory. No server or installer changes.
set -euo pipefail
cd "$(dirname "$0")/.."
seed=${1:-63}
[[ ${ESCAPE:-1} =~ ^[01]$ ]] || { echo "Choose ESCAPE=0 or 1" >&2; exit 2; }
[[ $seed =~ ^([1-9]|[1-7][0-9]|80)$ ]] || { echo "Choose seed 1–80" >&2; exit 2; }
[[ ${ATRIUM:-1} =~ ^[01]$ ]] || { echo "Choose ATRIUM=0 or 1" >&2; exit 2; }
play="$PWD/build-drg/expedition"
mkdir -p "$play/id1"
for f in run/id1/{pak0.pak,progs,maps}; do
    ln -sfn "$(realpath "$f")" "$play/id1/$(basename "$f")"
done
exec nix develop -c ./build-drg/vkquake -basedir "$play" -userdir "$play" -novr -window -width 1600 -height 900 \
    +skill 1 +terrain_escape "${ESCAPE:-1}" +terrain_atrium "${ATRIUM:-1}" +terrain_seed "$seed" +terrain_karst 7 +terrain_karst_room 2 +mission_next vaults +map drgbig
