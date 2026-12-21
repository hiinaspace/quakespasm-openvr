#!/usr/bin/env bash
# Linux desktop regression for the macro Expedition (drgtall, terrain_macro 1). Run inside a GPU job with sway and the local practice assets.
set -euo pipefail
cd "$(dirname "$0")/.."
for seed in ${SEEDS:-18 63}; do
    t=$(mktemp -d /tmp/expedition-macro-restart.XXXXXX)
    echo "Seed $seed logs $t"
    mkdir "$t/id1"
    ln -s "$PWD"/run/id1/{maps,progs,pak0.pak} "$t/id1/"
    cat >"$t/play" <<EOF_PLAY
#!/usr/bin/env bash
unset DISPLAY
export SDL_VIDEODRIVER=wayland
timeout 170 nix develop -c stdbuf -oL ./build-drg/vkquake -basedir "$t" -novr -nosound -window -width 1280 -height 720 \
    +cl_test_cmdfile "$t/commands" +cl_terrain_probe 1 +terrain_macro 1 +terrain_karst 7 +terrain_karst_room 0 +developer 1 \
    +terrain_seed $seed +mission_next vaults +map drgtall >"$t/log" 2>&1
swaymsg exit
EOF_PLAY
    cat >"$t/drive" <<'EOF_DRIVE'
set -eu
cd "$1"
send() { echo "$1" >>commands; sleep .7; }
until grep -q 'signon 4' log 2>/dev/null; do sleep .25; done
send 'mission_status; terrain_probe'
if [[ $2 == 63 ]]; then
    send 'save probe'
    send 'give h 1; director_goto target0'
    sleep 6
else
    send kill
    sleep 2
fi
send +attack
send -attack
until grep -q 'signon 4 .* obj 2/' log; do sleep .25; done
send 'mission_status; terrain_probe'
send quit
EOF_DRIVE
    printf 'output HEADLESS-1 resolution 1280x720\nexec bash %s/play\nexec timeout 170 bash %s/drive %s %s\n' "$t" "$t" "$t" "$seed" >"$t/conf"
    env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
        timeout 185 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
    if [[ $seed == 63 ]]; then
        test -s "$t/id1/probe.sav"
        grep -q '"type":"player_death"' "$t"/id1/flight/director-*.jsonl
    fi
    awk '
        /Host_Error|Loading game|mission: none/ { bad=1 }
        /SpawnServer: drgtall/ { loads++ }  # the axe digs on the way (the hash moves); only the loaded vault and the restarted one must agree
        /^mission: vaults start/ { starts++ }
        /^probe: map drgtall signon 4 client/ {
            if (!hash) hash=$7
            else if (loads == 2 && !again) again=$7
        }
        /^terrain_probe: origin .* onground 1 .* overlap 0/ {
            if (++n == 1) { x=$3; y=$4; z=$5 }
            else if (($3-x)^2 + ($4-y)^2 + ($5-z)^2 > 16) bad=1
        }
        END { if (again != hash) bad=1; exit (bad || loads != 2 || starts != 2 || !hash || n != 2) }
    ' "$t/log"
    echo "PASS: same vault, entrance and client terrain after restart on $seed"
done
