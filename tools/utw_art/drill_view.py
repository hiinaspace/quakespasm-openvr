#!/usr/bin/env python3
"""Renders the drill in a blue test cave: three drills (idle, running, stalled skins) at 200 and 700 units, with and without a flare.

    ERICW=<bin dir> uv run --with pillow --with numpy --with scipy python tools/utw_art/drill_view.py OUT.png

The model is shadowed over progs/armor.mdl in a private basedir, and the three skins are the three stock armor items
(item_armor1/2/armorInv = skins 0/1/2), so the engine draws it with its own renderer and no engine change. Stock Quake item origin
is on the floor, as the drill expects. Run it through local-job (qbsp and light use 4 threads).
"""
import os
import subprocess
import sys
from pathlib import Path

from PIL import Image

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
from build_lobby import box  # noqa: E402

W = Path("/tmp/utw-art/drillview")
XS = (-900, 0, 900)
ITEMS = ("item_armor1", "item_armor2", "item_armorInv")


def write_map(path, flare):
    b = [box(-1800, -1200, -64, 1800, 1100, 0, "rock4_1", scale=2), box(-1800, -1200, 800, 1800, 1100, 864, "rock4_1", scale=2),
         box(-1864, -1200, -64, -1800, 1100, 864, "rock4_1", scale=2), box(1800, -1200, -64, 1864, 1100, 864, "rock4_1", scale=2),
         box(-1864, -1264, -64, 1864, -1200, 864, "rock4_1", scale=2), box(-1864, 1100, -64, 1864, 1164, 864, "rock4_1", scale=2)]
    # a few rock blocks for a cave feel, away from the lines of sight to the drills
    for x, y, h in ((-1300, 500, 200), (1200, 600, 260), (-300, 800, 330), (400, -950, 120), (-1500, -700, 160), (1550, -750, 220)):
        b.append(box(x - 90, y - 90, 0, x + 90, y + 90, h, "rock4_1", scale=2))
    ents = ['{\n"classname" "worldspawn"\n"wad" "hub.wad"\n"_minlight" "40"\n"_minlight_color" "0.45 0.6 1.0"\n' + "\n".join(b) + "\n}"]
    ents.append('{\n"classname" "info_player_start"\n"origin" "0 -1000 24"\n"angle" "90"\n}')
    for x, cls in zip(XS, ITEMS):
        ents.append('{\n"classname" "%s"\n"origin" "%d 0 24"\n}' % (cls, x))
    for x in XS:  # ordinary cave light: cold blue, two soft sources high up and a floor glow
        ents.append('{\n"classname" "light"\n"origin" "%d -100 560"\n"light" "1600"\n"_color" "0.4 0.55 1.0"\n}' % x)
        ents.append('{\n"classname" "light"\n"origin" "%d 500 300"\n"light" "900"\n"_color" "0.3 0.45 0.95"\n}' % x)
        if flare:  # a thrown flare: hot orange, close to the drill and low
            ents.append('{\n"classname" "light"\n"origin" "%d -60 90"\n"light" "1300"\n"_color" "1.0 0.55 0.2"\n}' % (x + 80))
    Path(path).write_text("\n".join(ents) + "\n")


def build(name, flare):
    write_map(W / (name + ".map"), flare)
    tools = Path(os.environ["ERICW"])
    for cmd in ([tools / "qbsp", "-threads", "4", "-wadpath", "/tmp/utw-art/hub", W / (name + ".map")],
                [tools / "light", "-threads", "4", "-extra4", W / (name + ".bsp")]):
        subprocess.run([str(c) for c in cmd], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)


def main():
    out = Path(sys.argv[1])
    W.mkdir(parents=True, exist_ok=True)
    mdl = HERE / "drill/drill.mdl"
    shots = {}
    for name, flare in (("dv_blue", False), ("dv_flare", True)):
        build(name, flare)
        views = []
        for x, st in zip(XS, ("idle", "running", "stalled")):
            views += ["%s_%s_200=%d,-200,24,-14,90" % (name, st, x), "%s_%s_700=%d,-700,24,-3,90" % (name, st, x)]
        d = W / name
        subprocess.run([sys.executable, str(HERE / "lobby_stills.py"), "--bsp", str(W), "--map", name, "--out", str(d), "--override", "armor.mdl=" + str(mdl), "--views", *views], check=True)
    cols = ("dv_blue_%s_200", "dv_blue_%s_700", "dv_flare_%s_200", "dv_flare_%s_700")
    tw, th = 640, 346
    sheet = Image.new("RGB", (tw * 4 + 12, th * 3 + 8), (0, 0, 0))
    for r, st in enumerate(("idle", "running", "stalled")):
        for c, pat in enumerate(cols):
            n = pat % st
            d = W / n.rsplit("_", 2)[0] if False else W / ("dv_blue" if "blue" in n else "dv_flare")
            sheet.paste(Image.open(d / (n + ".png")).convert("RGB").resize((tw, th), Image.Resampling.LANCZOS), (c * (tw + 4), r * (th + 4)))
    sheet.save(out, optimize=True)
    print("wrote", out)


main()
