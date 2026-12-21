#!/usr/bin/env bash
# Private desktop inspection session. Keep test captures and bindings out of practice.
set -euo pipefail
cd "$(dirname "$0")/.."
seed=${1:-63}
if (( $# )); then shift; fi
[[ $seed =~ ^([1-9]|[1-7][0-9]|80)$ ]] || { echo "Choose seed 1–80" >&2; exit 2; }
mode=${LAB_MODE:-mix}
if (( $# )); then
    case "${1,,}" in
        mix|flat|classic|terrace|terr|cathedral|cath|well|chasm|chsm|shaft|shft|split|cistern)
            mode="${1,,}"
            shift
            ;;
    esac
fi
init_tunnels=7; init_gallery=8; init_entry=6; init_extra=2; init_arrival=1; init_bends=1; init_macro=1; init_room=0; init_vertical=1
case "$mode" in
    classic)   init_tunnels=0; init_gallery=0; init_entry=0; init_extra=0; init_arrival=0; init_bends=0; init_macro=0; init_room=2; init_vertical=0 ;;
    flat)      init_macro=1; init_arrival=1; init_vertical=0 ;; # Round 2 height, to compare with the default 1:1 cube
    mix|cistern) init_macro=1; init_arrival=1 ;;
    split)     init_macro=1; init_arrival=2 ;;
    terrace|terr) init_macro=2 ;;
    cathedral|cath) init_macro=3 ;;
    well)      init_macro=4 ;;
    chasm|chsm) init_macro=5 ;;
    shaft|shft) init_macro=6 ;;
esac
play=${LAB_DIR:-"$PWD/build-drg/cave-lab"}
mkdir -p "$play/id1"
for f in run/id1/{pak0.pak,progs}; do
    ln -sfn "$(realpath "$f")" "$play/id1/$(basename "$f")"
done
# Replace only the older launcher's maps symlink. Never compile into the installed maps.
maps="$play/id1/maps"
if [[ -L $maps ]]; then
    [[ $(realpath "$maps") == "$(realpath run/id1/maps)" ]] || exit 1
    unlink "$maps"
fi
mkdir -p "$maps"
for f in run/id1/maps/*; do
    [[ ${f##*/} == drgbig.* ]] && continue
    ln -sfn "$(realpath "$f")" "$maps/${f##*/}"
done
if [[ ! -f $maps/drgbig.bsp || tests/maps/drgbig.map -nt $maps/drgbig.bsp || $0 -nt $maps/drgbig.bsp ]]; then
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    # 6080 units tall (11.8 chunks) so lab_vertical's 11-chunk cube fits; the shorter regions only use the middle
    sed 's/2528/5088/g;s/2464/5024/g;s/1184/3104/g;s/1120/3040/g' tests/maps/drgbig.map >"$tmp/drgbig.map"
    nix shell .#lab-qbsp -c qbsp "$tmp/drgbig.map" >"$tmp/build.log" || { cat "$tmp/build.log"; exit 1; }
    mv -T "$tmp/drgbig.bsp" "$maps/drgbig.bsp"
    rm -rf "$tmp"
    trap - EXIT
fi
cat >"$play/id1/lab.cfg" <<'CFG'
bind UPARROW "lab row -1"
bind DOWNARROW "lab row 1"
bind LEFTARROW "lab edit -1"
bind RIGHTARROW "lab edit 1"
bind ENTER "lab build"
bind TAB "lab doll"
bind MWHEELUP "lab zoom 1"
bind MWHEELDOWN "lab zoom -1"
bind [ "lab cut -1"
bind ] "lab cut 1"
bind h "lab hud"
bind l "lab light"
bind f "lab focus"
bind F1 "lab_tunnels 3;lab_gallery 3;lab_entry 3;lab_extra 0;lab_arrival 0;lab_bends 0;lab_macro 0;lab_vertical 0;terrain_karst_room 2;lab build"
bind F2 "lab_tunnels 7;lab_gallery 8;lab_entry 6;lab_extra 2;lab_arrival 1;lab_bends 1;lab_macro 1;lab_vertical 1;terrain_karst_room 0;lab build"
bind F3 "lab_tunnels 7;lab_gallery 8;lab_entry 6;lab_extra 2;lab_arrival 2;lab_bends 1;lab_macro 1;lab_vertical 1;terrain_karst_room 0;lab build"
bind F4 "lab_tunnels 12;lab_gallery 15;lab_entry 12;lab_extra 4;lab_bends 0;lab build"
bind F5 "lab save"
bind F9 "exec cave-preset.cfg;wait;lab build"
bind 1 "lab jump 1"
bind 2 "lab jump 2"
bind 3 "lab jump 3"
bind 4 "lab jump 4"
bind 5 "lab jump 5"
bind 6 "lab jump 6"
bind 7 "lab jump 7"
bind 8 "lab jump 8"
bind w +forward
bind s +back
bind a +moveleft
bind d +moveright
bind e +moveup
bind q +movedown
bind mouse1 "lab flare"
bind mouse2 "lab undo"
bind c "lab clear"
bind j "lab bends"
bind t "lab macro"
bind v "lab vertical"
bind k "lab kit"
bind n "lab next"
bind p "lab prev"
bind b "lab overlay"
bind m "lab finish"
+mlook
r_terrain_model_light 1
r_terrain_style 1
sv_freezenonclients 1
terrain_director 0
sv_autosave 0
r_drawviewmodel 0
con_notifytime 0
scr_centertime 0
scr_menuscale 3
scr_conscale 2
viewsize 130
crosshair 0
v_centerspeed 0
r_clearcolor 0
gl_farclip 32768
CFG
exec nix develop -c stdbuf -oL ./build-drg/vkquake -basedir "$play" -userdir "$play" -cavelab -novr -window -width 1600 -height 900 \
    +exec lab.cfg +skill 1 +terrain_escape 1 +terrain_atrium 1 +terrain_seed "$seed" +terrain_karst 7 +terrain_karst_room "$init_room" \
    +lab_tunnels "$init_tunnels" +lab_gallery "$init_gallery" +lab_entry "$init_entry" +lab_extra "$init_extra" \
    +lab_arrival "$init_arrival" +lab_bends "$init_bends" +lab_macro "$init_macro" +lab_vertical "$init_vertical" \
    "$@" +mission_next vaults +map drgbig
