#!/usr/bin/env bash
# Run under nix develop. Isolated server loads, no players or telemetry.
set -euo pipefail
cd "$(dirname "$0")/.."
t=$(mktemp -d /tmp/expedition-seeds.XXXXXX)
echo "Seed logs $t"
mkdir -p "$t/id1"
ln -s "$PWD"/run/id1/{maps,progs,pak0.pak} "$t/id1/"
if (($# == 0)); then set -- {1..80}; fi
status=0
for seed do
    [[ $seed =~ ^[0-9]+$ ]] || exit 2
    log="$t/$seed.log"
    if ! timeout 25 ./build-drg/vkquake -basedir "$t" -dedicated 4 -ip 127.0.0.1 -port "${EXPEDITION_PORT:-27996}" \
        +tel_record 0 +deathmatch 0 +coop 1 +terrain_karst 7 +terrain_karst_room 2 +terrain_seed "$seed" \
        +mission_next vaults +map drgbig +quit >"$log" 2>&1; then
        echo "FAIL: seed $seed"
        status=1
        continue
    fi
    grep -q "^terrain: seed $seed, 10x10x5" "$log"
    grep -q "^mission: expedition pump .* cache " "$log"
    grep -q "^mission: marks start:.* target0:.* warded:.* beacon:" "$log"
    echo "seed $seed $(grep -a '^Karst layout:' "$log")"
done
((status == 0)) || exit 1
echo "PASS: $# expedition loads"
