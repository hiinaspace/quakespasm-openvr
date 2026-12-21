#!/usr/bin/env bash
# Run with the same Vulkan/Wayland prerequisites as the expedition probes.
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d /tmp/utw-lab-check.XXXXXX)
echo "Lab captures and log in $t"
cat >"$t/play" <<EOF
unset DISPLAY
export SDL_VIDEODRIVER=wayland LAB_DIR="$t"
timeout 210 tests/play-lab.sh 63 classic -nosound +cl_test_cmdfile "$t/cmd" >"$t/log" 2>&1
swaymsg exit
EOF
cat >"$t/drive" <<'EOF'
set -eu
cd "$1"
send(){ echo "$1" >>cmd; sleep .7; }
ready(){
    until [[ $(grep -sc 'Cave lab ready' log || true) -ge $1 ]]; do sleep .25; done
    sleep 1
    send terrain_clhash
}
ready 1
send 'bind b;bind mouse1;bind F2;bind F3;setpos -2040 928 -80 4 0 0;lab hud'
send screenshot
send 'lab flare'
send screenshot
send 'lab undo'
send screenshot
for i in {1..36}; do echo 'lab flare' >>cmd; done
sleep 1
send 'lab clear'
send screenshot
send 'lab_tunnels 7;lab_gallery 8;lab_entry 6;lab_extra 2;lab_arrival 1;lab build'
ready 2
send 'lab bends'
ready 3
send 'lab jump 1'
send 'lab flare;lab_finish 0'
send screenshot
send 'lab finish'
send screenshot
send 'lab finish'
send screenshot
send 'lab light'
send screenshot
send 'lab_arrival 2;lab build'
ready 4
send 'lab jump 1'
send screenshot
send 'lab_tunnels 12;lab_gallery 15;lab_entry 12;lab_extra 4;lab_bends 0;lab build'
ready 5
send 'lab doll;lab overlay;lab cut 4'
send screenshot
send 'lab overlay'
send screenshot
send quit
EOF
printf 'output HEADLESS-1 resolution 1600x900\nexec bash %s/play\nexec timeout 200 bash %s/drive %s\n' "$t" "$t" "$t" >"$t/conf"
env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 timeout 220 sway --unsupported-gpu -c "$t/conf" >"$t/sway.log" 2>&1
cd "$t"
grep -q 'terrain_clhash: client 1a34d8dda7c6c8f5' log
grep -q 'Lab flare 36 at' log
grep -q '20x20x6 chunks' log
awk '/^terrain_clhash:/ { n++; if ($3 != $NF) bad++ } END {exit n != 5 || bad}' log
frames=(id1/*.png)
[[ ${#frames[@]} == 11 ]]
# A newly visible chunk can finish relighting a few pixels after setpos.
# Compare decoded frames. Require a substantial flare change and a near-black
# difference from baseline after both undo and clear.
similarity() {
    ffmpeg -nostats -i "${frames[$1]}" -i "${frames[$2]}" -lavfi psnr -f null - 2>&1 |
        awk -F 'average:' '/PSNR .*average:/ {split($2,a," "); print a[1]=="inf" ? 999 : a[1]; found=1} END {exit !found}'
}
lit=$(similarity 0 1)
undo=$(similarity 0 2)
clear=$(similarity 0 3)
overlay=$(similarity 9 10)
tile=$(similarity 4 5)
ice=$(similarity 5 6)
echo "Material PSNR old to tile $tile, tile to ice $ice"
awk -v t="$tile" -v i="$ice" 'BEGIN {exit !(t<45 && i<45)}'
awk '/^Lab sightlines:/ {split($3,s,"/"); n++; if(n==2) old=s[1]; if(n==3) bent=s[1]}
     END {print "Blocked long shots", old, "->", bent; exit !(n==5 && bent+0>old+0)}' log
echo "PSNR relative to baseline: flare $lit, undo $undo, clear $clear; boxes vs paths $overlay"
awk -v l="$lit" -v u="$undo" -v c="$clear" -v o="$overlay" 'BEGIN {exit !(l<42 && u>50 && c>50 && o<45)}'
echo 'PASS: baseline, flare placement/undo/clear, materials, bends, both arrivals, large layout, overlay and client/server hashes'
