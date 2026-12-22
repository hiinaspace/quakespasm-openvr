#!/usr/bin/env bash
# Under the Workshop, all of it: the hub, the sleigh drills' caves and the boss fight behind the Agartha gate.
#   tests/play-main.sh [desktop|vr] [engine arguments]     desktop is the default
# The gate opens after two missions; BOSS=0 opens it at once. VR needs the headset's OpenXR runtime up first.
set -euo pipefail
cd "$(dirname "$0")/.."
mode=desktop
case "${1:-}" in desktop | vr) mode=$1; shift ;; esac
tests/build-duel.sh
play="$PWD/build-drg/main-play"
mkdir -p "$play/id1"
for f in pak0.pak progs maps gfx textures; do
    ln -sfn "$(realpath "run/id1/$f")" "$play/id1/$f"
done
args=(-basedir "$play" -userdir "$play" +skill 1 +coop 0 +sv_nofriendlyfire 1 +terrain_escape 1 +terrain_hub workhub +terrain_hub_boss_after "${BOSS:-2}")
if [[ $mode == vr ]]; then
    cp tests/vr-binds.cfg "$play/id1/"
    exec nix develop -c host-run ./build-drg/vkquake -vr "${args[@]}" +exec vr-binds.cfg "$@" +map workhub
fi
exec nix develop -c ./build-drg/vkquake -novr -window -width 1600 -height 900 "${args[@]}" "$@" +map workhub
