#!/usr/bin/env bash
# Private flat test map, with two solid knights looking away from the start.
set -euo pipefail
cd "$(dirname "$0")/.."
play=$(mktemp -d /tmp/utw-escape.XXXXXX)
echo "Escape course $play"
mkdir -p "$play/id1/maps"
ln -s "$PWD"/run/id1/{pak0.pak,progs} "$play/id1/"
ln -s "$PWD"/run/id1/maps/drgarena.bsp "$play/id1/maps/"
cat > "$play/id1/maps/drgarena.ent" <<'ENT'
{
"classname" "worldspawn"
"message" "Workshop | Escape practice"
"worldtype" "0"
}
{
"classname" "info_player_start"
"origin" "-640 0 25"
"angle" "0"
}
{
"classname" "monster_knight"
"origin" "38 682 26"
"angle" "90"
}
{
"classname" "monster_knight"
"origin" "38 718 26"
"angle" "90"
}
ENT
cat > "$play/id1/course.cfg" <<'CFG'
terrain_fill_at 150 0 0 84
terrain_fill_at 150 60 0 84
terrain_fill_at 150 120 0 84
terrain_fill_at 150 180 0 84
terrain_fill_at 150 240 0 84
terrain_fill_at 520 -650 0 190
terrain_fill_at 520 -650 290 165
terrain_fill_at 340 -650 540 168
terrain_dig_at 0 -650 0 64
terrain_fill_at 460 700 0 120
terrain_fill_at -108 700 0 80
alias ledge "setpos 25 0 26 0 65 0; noclip; echo Ledge - hold forward and jump"
alias pit "setpos 0 -650 -28 -58 0 0; wait; wait; wait; noclip; workshop_tool grapple; echo Pit - hold fire then release"
alias crowd "setpos 0 700 26 0 0 0; noclip; echo Pair - push forward or flank"
alias original "terrain_escape 0; echo BASELINE"
alias trial "terrain_escape 1; echo ESCAPE"
bind F1 original
bind F2 trial
bind F3 ledge
bind F4 pit
bind F5 crowd
bind F6 "map drgarena; exec course.cfg"
bind F7 "god; notarget"
echo F1 baseline   F2 escape   F3 ledge   F4 pit   F5 pair   F6 reset   F7 god and notarget
CFG
echo "F1 baseline, F2 escape (default), F3 ledge, F4 pit, F5 knights, F6 reload, F7 toggle god and notarget"
exec nix develop -c stdbuf -oL ./build-drg/vkquake -basedir "$play" -userdir "$play" -novr -window -width 1280 -height 720 \
    +v_centerspeed 0 +sv_autosave 0 +terrain_escape 1 +skill 1 +map drgarena +exec course.cfg "$@"
