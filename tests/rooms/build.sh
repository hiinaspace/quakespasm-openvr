#!/bin/sh
# Offline build of the room probes: no engine, no vulkan. terrain.h mentions engine types; offline_shim.h stubs them.
# Usage: tests/rooms/build.sh OUTDIR   (builds hash_probe and room_probe there)
set -e
cd "$(dirname "$0")/../.."
out=${1:-/tmp/b1}
mkdir -p "$out"
CC=${CC:-gcc}
CF="-O2 -std=gnu11 -w -include tests/rooms/offline_shim.h -IQuake"
SRC="Quake/terrain.c Quake/terrain_glacier.c Quake/terrain_ice.c"
$CC $CF -o "$out/hash_probe" tests/rooms/hash_probe.c $SRC -lm
$CC $CF -o "$out/span_probe" tests/rooms/span_probe.c $SRC -lm
[ -f tests/rooms/room_probe.c ] && $CC $CF -o "$out/room_probe" tests/rooms/room_probe.c $SRC -lm
$CC $CF -fopenmp -Itests/rooms -o "$out/room_tool" tests/rooms/room_tool.c $SRC -lm
echo built "$out"
