#!/usr/bin/env bash
# Local desktop practice in a private game directory. No server or installer changes.
set -euo pipefail
cd "$(dirname "$0")/.."
seed=${1:-63}
[[ ${ESCAPE:-1} =~ ^[01]$ ]] || { echo "Choose ESCAPE=0 or 1" >&2; exit 2; }
[[ $seed =~ ^([1-9]|[1-7][0-9]|80)$ ]] || { echo "Choose seed 1–80" >&2; exit 2; }
[[ ${ATRIUM:-1} =~ ^[01]$ ]] || { echo "Choose ATRIUM=0 or 1" >&2; exit 2; }
[[ ${MACRO:-1} =~ ^[01]$ ]] || { echo "Choose MACRO=0 or 1" >&2; exit 2; }
play="$PWD/build-drg/expedition"
mkdir -p "$play/id1"
for f in run/id1/{pak0.pak,progs,maps}; do
    ln -sfn "$(realpath "$f")" "$play/id1/$(basename "$f")"
done
# MACRO=1 (default): the 1:1 macro cave in the embedded drgtall shell (wire recipe 10). MACRO=0: the legacy drgbig Crew Viaduct cave.
if [[ ${MACRO:-1} == 1 ]]; then
    cave=(+terrain_macro 1 +terrain_karst 7 +terrain_karst_room 0 +mission_next vaults +map drgtall)
else
    cave=(+terrain_macro 0 +terrain_karst 7 +terrain_karst_room 2 +mission_next vaults +map drgbig)
fi
exec nix develop -c ./build-drg/vkquake -basedir "$play" -userdir "$play" -novr -window -width 1600 -height 900 \
    +skill 1 +terrain_escape "${ESCAPE:-1}" +terrain_atrium "${ATRIUM:-1}" +terrain_seed "$seed" "${cave[@]}"
