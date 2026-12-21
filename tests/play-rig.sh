#!/usr/bin/env bash
# Standalone trial. Keep the hub's normal giant_glacier finale intact.
set -eu
cd "$(dirname "$0")/.."
if [[ ! -f run/id1/maps/giant_rig.bsp || tools/giant/build_rig.py -nt run/id1/maps/giant_rig.bsp || ! -f run/id1/progs/titan/rig.mdl ]]; then
    PYTHONDONTWRITEBYTECODE=1 nix shell .#lab-qbsp -c uv run --no-project python tools/giant/build_rig.py
fi
exec nix develop -c stdbuf -oL ./build-drg/vkquake -basedir "$PWD/run" -userdir "$PWD/run" -novr -window -width 1440 -height 810 \
    +skill 1 +terrain_escape 1 +workshop_tools 1 +cl_objective_line 1 +crosshair 1 +v_centerspeed 0 +mlook \
    +bind 9 "impulse 71" +bind 3 "impulse 3" +bind f2 restart "$@" +map giant_rig
