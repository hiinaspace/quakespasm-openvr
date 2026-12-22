#!/usr/bin/env bash
# The boss fight on its own; tests/play-main.sh reaches it through the hub.
set -eu
cd "$(dirname "$0")/.."
tests/build-duel.sh
exec nix develop -c stdbuf -oL ./build-drg/vkquake -basedir "$PWD/run" -userdir "$PWD/run" -novr -window -width 1440 -height 810 \
    +fov 100 +skill 1 +terrain_escape 1 +workshop_tools 1 +cl_objective_line 1 +crosshair 1 +v_centerspeed 0 +mlook \
    +bind 9 "impulse 71" +bind 3 "impulse 3" +bind f2 restart "$@" +map giant_duel
