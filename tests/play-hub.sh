#!/usr/bin/env bash
# Local desktop play starting in the Workshop Hub (Akira lift, Santa Mech dock, 3 Sleigh Drills -> drgtall macro caves).
set -euo pipefail
cd "$(dirname "$0")/.."
play="$PWD/build-drg/hub-play"
mkdir -p "$play/id1/maps"
for f in run/id1/pak0.pak run/id1/progs; do
    ln -sfn "$(realpath "$f")" "$play/id1/$(basename "$f")"
done
for f in run/id1/maps/*.bsp; do
    base=$(basename "$f")
    [[ "$base" == "workhub.bsp" ]] && continue
    ln -sfn "$(realpath "$f")" "$play/id1/maps/$base"
done
exec nix develop -c ./build-drg/vkquake -basedir "$play" -userdir "$play" -novr -window -width 1600 -height 900 \
    +terrain_hub workhub +coop 0 +skill 1 +map workhub "$@"
