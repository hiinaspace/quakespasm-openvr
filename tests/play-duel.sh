#!/usr/bin/env bash
# Standalone trial. Keep the hub's normal giant_glacier finale intact.
set -eu
cd "$(dirname "$0")/.."
map=run/id1/maps/giant_duel.bsp
for src in tools/giant/{build_rig,duel_arena,duel_sky,duel_textures,duel_barrage,duel_models,duel_solids,rigid_titan,duel_glb,foundry,build_glacier_titan}.py tools/giant/duel_motion.json Misc/titan_assets/agarthan-titan.glb; do
    if [[ "$src" -nt "$map" || ! -f run/id1/gfx/env/caverndn.png || ! -f run/id1/progs/titan/roll5.spr || ! -f "$map" || ! -f run/id1/progs/titan/santa.mdl || ! -f run/id1/progs/titan/duel.mdl || ! -f run/id1/progs/titan/santa.hul ||
          ! -f run/id1/progs/titan/focus.mdl || ! -f run/id1/progs/titan/salvo.mdl || ! -f run/id1/progs/titan/thorn.mdl || ! -f run/id1/progs/titan/shutter.mdl || ! -f run/id1/progs/titan/shard.mdl || ! -f run/id1/progs/titan/repair.spr ]]; then
        OPENBLAS_NUM_THREADS=1 PYTHONDONTWRITEBYTECODE=1 nix shell .#lab-qbsp -c uv run --no-project --with numpy --with pillow --with scipy python tools/giant/build_rig.py --duel
        break
    fi
done
exec nix develop -c stdbuf -oL ./build-drg/vkquake -basedir "$PWD/run" -userdir "$PWD/run" -novr -window -width 1440 -height 810 \
    +fov 100 +skill 1 +terrain_escape 1 +workshop_tools 1 +cl_objective_line 1 +crosshair 1 +v_centerspeed 0 +mlook \
    +bind 9 "impulse 71" +bind 3 "impulse 3" +bind f2 restart "$@" +map giant_duel
