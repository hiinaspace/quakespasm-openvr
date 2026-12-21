#!/usr/bin/env bash
# Run under nix develop. Isolated dedicated-server loads of the macro Expedition (drgtall, terrain_macro 1, wire recipe 10), no players.
#   tests/expedition_macro_seeds.sh [seed ...]    default 1..80, WORKERS (default 4) in parallel on ports EXPEDITION_PORT+worker
# Per seed: 11x11x11 chunks, the .bsp kit stood (>= 10 modules), the pump and cache, the marks line; no Host_Error, no crash.
set -uo pipefail
cd "$(dirname "$0")/.."
t=$(mktemp -d /tmp/expedition-macro-seeds.XXXXXX)
echo "Seed logs $t"
mkdir -p "$t/id1"
ln -s "$PWD"/run/id1/{maps,progs,pak0.pak} "$t/id1/"
if (($# == 0)); then set -- {1..80}; fi
workers=${WORKERS:-4}
base=${EXPEDITION_PORT:-27970}
one() { # <seed> <port>
    local seed=$1 port=$2 log="$t/$1.log"
    if ! timeout 180 ./build-drg/vkquake -basedir "$t" -dedicated 4 -ip 127.0.0.1 -port "$port" \
        +tel_record 0 +deathmatch 0 +coop 1 +terrain_macro 1 +terrain_karst 7 +terrain_karst_room 0 +terrain_seed "$seed" \
        +mission_next vaults +map drgtall +quit >"$log" 2>&1; then
        echo "FAIL: seed $seed (exit)"; return 1
    fi
    local mods
    mods=$(grep -a -o '^Terrain kit: spawned [0-9]* BSP modules' "$log" | grep -o '[0-9]*')
    grep -aq "^terrain: seed $seed, 11x11x11" "$log" || { echo "FAIL: seed $seed (size)"; return 1; }
    [[ ${mods:-0} -ge 10 ]] || { echo "FAIL: seed $seed (kit modules ${mods:-0})"; return 1; }
    grep -aq "^mission: expedition pump .* cache " "$log" || { echo "FAIL: seed $seed (pump/cache)"; return 1; }
    grep -aq "^mission: marks start:.* target0:.* warded:.* beacon:" "$log" || { echo "FAIL: seed $seed (marks)"; return 1; }
    if grep -aq "Host_Error\|Segmentation\|FAIL" "$log"; then echo "FAIL: seed $seed (error text)"; return 1; fi
    echo "seed $seed ok, $mods kit modules"
}
status=0
pids=()
w=0
for seed; do
    one "$seed" $((base + w)) &
    pids+=($!)
    w=$((w + 1))
    if ((w == workers)); then
        for p in "${pids[@]}"; do wait "$p" || status=1; done
        pids=() w=0
    fi
done
for p in "${pids[@]}"; do wait "$p" || status=1; done
((status == 0)) || { echo "FAIL: some seeds"; exit 1; }
echo "PASS: $# macro expedition loads"
