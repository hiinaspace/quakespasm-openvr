#!/usr/bin/env bash
# Run on sayu under sayu-run --small. One scene and two normals per material row.
set -euo pipefail
row=$(realpath "${1:?supply the 256x64 RGBA8 trial strip}")
[[ $(wc -c < "$row") == 65536 ]]
cd "$(dirname "$0")/.."
out=$(mktemp -d /tmp/expedition-art.XXXXXX)
echo "Review directory $out"
for kind in stock trial; do
    t="$out/$kind"
    mkdir -p "$t/id1/textures"
    ln -s "$PWD"/run/id1/{maps,progs,pak0.pak} "$t/id1/"
    if [[ $kind == trial ]]; then cp "$row" "$t/id1/textures/workshop.rgba"; fi
    cat >"$t/play" <<EOF
unset DISPLAY
export SDL_VIDEODRIVER=wayland
timeout 120 nix develop -c stdbuf -oL ./build-drg/vkquake -basedir "$t" -userdir "$t" -novr -nosound -window -width 1280 -height 720 \
    +cl_test_cmdfile "$t/commands" +cl_terrain_probe 1 +terrain_karst 7 +terrain_karst_room 2 +terrain_atrium 1 \
    +r_terrain_style 1 +terrain_seed 63 +mission_next vaults +map drgbig >"$t/log" 2>&1
swaymsg exit
EOF
    cat >"$t/drive" <<'EOF'
set -eu
cd "$1"
send() { echo "$1" >>commands; sleep 1.35; }
until grep -aq 'signon 4' log 2>/dev/null; do sleep .25; done
send 'con_notifytime 0; scr_centertime 0; cl_terrain_probe 0; god; notarget; crosshair 0; viewsize 130; r_drawviewmodel 0; noclip'
# Diagnostic lighting only. Keep flares away from the fixed-camera comparisons.
send 'r_terrain_lamp 490; r_terrain_lamp_strength 1; r_terrain_ambient .29'
for smooth in 1 0; do
    send "r_terrain_smooth $smooth"
    for pose in '650 1307 -490 10 0 0' '229 1584 -166 15 -90 0' '730 -1072 -310 12 0 0' '229 1584 -166 28 0 0'; do
        send "setpos $pose"
        send screenshot
    done
done
# Restore Expedition defaults. Observe the same tunnel with and without a flare.
send 'r_terrain_smooth 1; r_terrain_lamp 205; r_terrain_lamp_strength .18; r_terrain_ambient .024'
send 'setpos 229 1584 -166 0 -90 0'
send screenshot
send workshop_flare
sleep 1
send screenshot
send quit
EOF
    printf 'output HEADLESS-1 resolution 1280x720\nexec bash %s/play\nexec timeout 110 bash %s/drive %s\n' "$t" "$t" "$t" >"$t/conf"
    env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
        timeout 140 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
    if [[ $kind == trial ]]; then grep -a 'Workshop trial row loaded' "$t/log"
    else ! grep -aq 'Workshop trial row loaded' "$t/log" || exit 1; fi
    shots=("$t"/id1/*.png)
    [[ ${#shots[@]} == 10 ]]
    for i in "${!shots[@]}"; do ln "${shots[$i]}" "$out/$kind-$i.png"; done
done
for kind in stock trial; do
    grep -a '^terrain: seed 63,' "$out/$kind/log" | sed 's/.*hash //' >"$out/$kind.hash"
done
cmp "$out/stock.hash" "$out/trial.hash"
echo "Captured both rows in $out"
