#!/usr/bin/env python3
"""Composes a review sheet for one room from room_tool renders.

usage: make_sheet.py TOOL ROOM(foundry|viaduct) WORKDIR OUT.png
Renders (via TOOL) into WORKDIR: plan, section, four eye-level views, and four variant plans; then composes the
sheet. Captions name only the kind of view. Needs pillow (uv run --with pillow).
"""
import json, math, os, subprocess, sys
from PIL import Image, ImageDraw, ImageFont

FONT = "/nix/store/r2pk46cmy614kqq7449498rqa8h0bsqf-noto-fonts-2026.12.01/share/fonts/noto/NotoSans.ttf"
BG = (14, 18, 26)
FG = (205, 225, 240)
DIM = (120, 145, 165)
ORANGE = (255, 140, 40)


def font(n):
    try:
        return ImageFont.truetype(FONT, n)
    except Exception:
        return ImageFont.load_default()


def variant_for(seed):
    return ((seed - 1) & 3) | (((seed >> 2) & 1) << 2) | (((seed >> 3) & 1) << 3) | (seed << 4)


def main():
    tool, room, work, out = sys.argv[1:5]
    os.makedirs(work, exist_ok=True)
    env = dict(os.environ, OMP_NUM_THREADS="2")
    subprocess.run([tool, "render", room, work, "0"], check=True, env=env)
    thumbs = []
    for seed in (1, 8, 20, 42):
        v = variant_for(seed)
        path = f"{work}/var{seed}.ppm"
        if room == "foundry":
            args = [tool, "plan", room, str(seed), str(v), path, "0.16", "140", "420", "420"]
        else:
            args = [tool, "plan", room, str(seed), str(v), path, "0.2", "140", "480", "300"]
        subprocess.run(args, check=True, env=env)
        thumbs.append(Image.open(path).convert("RGB"))
    meta = json.load(open(f"{work}/meta.json"))
    names = ["plan", "section", "v1", "v2", "v3", "v4"]
    im = {n: Image.open(f"{work}/{n}.ppm").convert("RGB") for n in names}
    for n in names:
        im[n].save(f"{work}/{n}.png")

    W, H = 3000, 1800
    sheet = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(sheet)
    title = {"foundry": "BELL FOUNDRY", "viaduct": "SPLIT VIADUCT"}[room]
    d.text((40, 22), title, font=font(34), fill=FG)
    d.text((W - 40, 34), "plan  /  section  /  eye-level views.  Orange figure = a player, 56 units tall.  Bars = 200 units.", font=font(18), fill=DIM, anchor="ra")
    d.line((40, 74, W - 40, 74), fill=(40, 55, 70), width=2)

    LX, LW = 40, 1000
    y = 96
    # plan with markers
    pw, ph = meta["plan"]["w"], meta["plan"]["h"]
    ppu = meta["plan"]["ppu"]
    disp_w = LW if room == "viaduct" else 860
    sc = disp_w / pw
    plan = im["plan"].resize((disp_w, int(ph * sc)))
    pd = ImageDraw.Draw(plan)

    def P(x, yy):
        return ((pw / 2 + (x - meta["cen"][0]) * ppu) * sc, (ph / 2 - (yy - meta["cen"][1]) * ppu) * sc)

    pts = meta["points"]
    marks = []  # (key, shape, colour)
    if room == "foundry":
        marks = [("0", "sq", (255, 255, 255)), ("1", "ring", ORANGE), ("2", "dia", (255, 235, 120)), ("3", "x", (255, 90, 90)), ("4", "x", (255, 90, 90))]
    else:
        marks = [("0", "sq", (255, 255, 255)), ("1", "ring", ORANGE), ("2", "dia", (255, 235, 120))]
    for k, shape, col in marks:
        if k in pts:
            cx, cy = P(pts[k][0], pts[k][1])
            r = 11
            if shape == "sq":
                pd.rectangle((cx - r, cy - r, cx + r, cy + r), outline=col, width=3)
            elif shape == "ring":
                pd.ellipse((cx - r - 3, cy - r - 3, cx + r + 3, cy + r + 3), outline=col, width=3)
            elif shape == "dia":
                pd.polygon([(cx, cy - r - 3), (cx + r + 3, cy), (cx, cy + r + 3), (cx - r - 3, cy)], outline=col, width=3)
            else:
                pd.line((cx - r, cy - r, cx + r, cy + r), fill=col, width=4)
                pd.line((cx - r, cy + r, cx + r, cy - r), fill=col, width=4)
    for t in meta["traps"]:
        cx, cy = P(t[0], t[1])
        pd.polygon([(cx - 8, cy - 7), (cx + 8, cy - 7), (cx, cy + 9)], fill=(235, 250, 255), outline=(40, 60, 90))
    for i, c in enumerate(meta["cams"][:4]):
        cx, cy = P(c[0], c[1])
        lx, ly = P(c[3], c[4])
        dx, dy = lx - cx, ly - cy
        n = math.hypot(dx, dy) or 1
        ex, ey = cx + dx / n * 46, cy + dy / n * 46
        pd.line((cx, cy, ex, ey), fill=(120, 255, 190), width=3)
        pd.ellipse((cx - 13, cy - 13, cx + 13, cy + 13), fill=(20, 60, 50), outline=(120, 255, 190), width=2)
        pd.text((cx, cy), str(i + 1), font=font(17), fill=(220, 255, 240), anchor="mm")
    # scale bar, 200 units
    bx, by = 30, plan.height - 26
    pd.line((bx, by, bx + 200 * ppu * sc, by), fill=(235, 245, 255), width=4)
    pd.text((bx, by - 8), "200", font=font(15), fill=(235, 245, 255), anchor="ls")
    sheet.paste(plan, (LX, y))
    d.text((LX, y - 22), "PLAN", font=font(16), fill=DIM)
    y += plan.height + 34

    # section
    sw, sh = meta["section"]["w"], meta["section"]["h"]
    secdisp = int(sh * LW / sw)
    sec = im["section"].resize((LW, secdisp))
    sd = ImageDraw.Draw(sec)
    sps = meta["section"]["ppu"] * LW / sw
    sd.line((30, secdisp - 22, 30 + 200 * sps, secdisp - 22), fill=(235, 245, 255), width=4)
    sd.text((30, secdisp - 30), "200", font=font(15), fill=(235, 245, 255), anchor="ls")
    d.text((LX, y - 22), "SECTION", font=font(16), fill=DIM)
    sheet.paste(sec, (LX, y))
    y += secdisp + 30

    # variants strip
    d.text((LX, y - 4), "FOUR VARIANTS, PLAN", font=font(16), fill=DIM)
    y += 22
    x = LX
    for t in thumbs:
        t = t.resize((240, int(t.height * 240 / t.width)))
        sheet.paste(t, (x, y))
        x += t.width + 16
    # eye-level views: a 2 x 2 grid on the right
    cap = {
        "foundry": ["1  approach", "2  from the drill", "3  from the shelf", "4  looking back"],
        "viaduct": ["1  approach", "2  from the high rail", "3  from the lower route", "4  looking back"],
    }[room]
    cw, chh = 930, 523
    for i, n in enumerate(["v1", "v2", "v3", "v4"]):
        v = im[n].resize((cw, chh), Image.LANCZOS)
        px, py = 1080 + (i % 2) * (cw + 20), 96 + (i // 2) * (chh + 46)
        sheet.paste(v, (px, py))
        d.text((px, py - 22), cap[i], font=font(16), fill=DIM)
    # key
    ky = 96 + 2 * (chh + 46) + 20
    kx = 1080
    items = [("sq", "arrival"), ("ring", "objective"), ("dia", "exit"), ("x", "spawn pocket"), ("tri", "icicle site"), ("cam", "viewpoint and direction")]
    if room == "viaduct":
        items = [("sq", "arrival"), ("ring", "common landing"), ("dia", "exit"), ("cam", "viewpoint and direction")]
    for shape, label in items:
        cx, cy = kx + 14, ky + 14
        if shape == "sq":
            d.rectangle((cx - 10, cy - 10, cx + 10, cy + 10), outline=(255, 255, 255), width=3)
        elif shape == "ring":
            d.ellipse((cx - 12, cy - 12, cx + 12, cy + 12), outline=ORANGE, width=3)
        elif shape == "dia":
            d.polygon([(cx, cy - 13), (cx + 13, cy), (cx, cy + 13), (cx - 13, cy)], outline=(255, 235, 120), width=3)
        elif shape == "x":
            d.line((cx - 10, cy - 10, cx + 10, cy + 10), fill=(255, 90, 90), width=4)
            d.line((cx - 10, cy + 10, cx + 10, cy - 10), fill=(255, 90, 90), width=4)
        elif shape == "tri":
            d.polygon([(cx - 9, cy - 8), (cx + 9, cy - 8), (cx, cy + 10)], fill=(235, 250, 255), outline=(40, 60, 90))
        else:
            d.ellipse((cx - 12, cy - 12, cx + 12, cy + 12), fill=(20, 60, 50), outline=(120, 255, 190), width=2)
            d.line((cx + 12, cy, cx + 30, cy), fill=(120, 255, 190), width=3)
        d.text((cx + 38 if shape == "cam" else cx + 22, cy), label, font=font(17), fill=FG, anchor="lm")
        kx += 290
    sheet.save(out)
    print("wrote", out, sheet.size)


if __name__ == "__main__":
    main()
