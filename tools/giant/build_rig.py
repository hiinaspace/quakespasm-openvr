"""Build the isolated Titan rigging test in run/id1. Requires ericw-tools on PATH."""
from pathlib import Path
import subprocess
import tempfile
import sys

from duel_arena import arena, duel_sprites

from build_giant import brush, miptex, nearest, pak_files, read, scale_mdl, wad

root = Path(__file__).resolve().parents[2]
game = root / "run/id1"
palette = read(pak_files(game / "pak0.pak"), "gfx/palette.lmp")
model = root / "Misc/vq_pak/progs/titan/glacier_titan.mdl"
target = game / "progs/titan/rig.mdl"
target.parent.mkdir(parents=True, exist_ok=True)
target.write_bytes(scale_mdl(model.read_bytes(), .4))
for suffix in ("_0.png", "_0_glow.png"):
    (target.parent / (target.name + suffix)).write_bytes((model.parent / (model.name + suffix)).read_bytes())

lumps = []
for name, rgb in dict(steel=(57, 74, 94), ice=(89, 137, 166), brass=(221, 135, 48),
                      red=(181, 36, 28), mint=(33, 190, 109), snow=(213, 223, 228)).items():
    ramp = [nearest(palette, [v * f for v in rgb]) for f in (.44, .93, 1, 1.12)]
    def pixel(x, y):
        if name == "mint" and (abs(x-32) < 5 or abs(y-32) < 5):
            return 254
        if name == "red" and (x+y) % 64 < 26:
            return 14
        return ramp[0 if x < 2 or y < 2 else 3 if y == 2 else 1 + (x//8+y//8)%2]
    lumps.append((name, miptex(name, 64, 64, bytes(pixel(x, y) for y in range(64) for x in range(64)))))

parts = ['{\n"classname" "worldspawn"\n"message" "Workshop / Rig the Titan"\n"wad" "rig.wad"\n"_minlight" "' + ("60" if "--duel" in sys.argv else "85") + '"']
def box(*coords, tex="steel", scale=2):
    parts.append(brush(*coords, tex, scale))

def entity(kind,x,y,z,extra=""):
    parts.append(f'{{\n"classname" "{kind}"\n"origin" "{x} {y} {z}"\n{extra}\n}}')

name = "giant_duel" if "--duel" in sys.argv else "giant_rig"
if name == "giant_duel":
    parts[0] = parts[0].replace("Rig the Titan", "Clash at the North Pole")
    from duel_sky import sky, fall_art
    from duel_textures import install
    sky(game/"gfx/env")
    lumps.extend(install(game/"textures/giant_duel", palette, miptex))
    fall_art(target.parent)
    lumps.append(("sky_inner", miptex("sky_inner",256,128,bytes([84])*32768)))
    arena(parts, box, entity)
    duel_sprites(target.parent)
    if "--map" not in sys.argv:  # --map rebuilds the arena and art only
        from duel_models import titan, santa, shutters
        titan(target.parent)
        santa(target.parent)
        shutters(target.parent)
else:
    # Fixed arena with a recovery floor, two stairways and room for the fall.
    box(-2560,-2560,-64,3072,2560,0,tex="ice",scale=4)
    box(-2560,-2560,3840,3072,2560,3904,scale=4)
    for y in (-2624,2560):
        box(-2560,y,-64,3072,y+64,3904,tex="ice",scale=4)
    for x in (-2624,3072):
        box(x,-2624,-64,x+64,2624,3904,tex="ice",scale=4)
    box(800,-2560,0,3072,2560,512)
    box(800,-2560,448,816,2560,512,tex="brass")
    for y in (-2112, 544):
        for i in range(32):
            box(32+i*24,y,0,56+i*24,y+240,16*(i+1),tex="snow")
    for y in (-1984,128,1536):
        for x in (1456,2152):
            box(x,y,512,x+128,y+180,636)
            box(x-4,y-4,636,x+132,y+184,652,tex="brass")
    # The red striped receiver and the repair pad share a single fixed base.
    box(976,-832,512,1248,-560,584,tex="steel")
    box(1016,-800,584,1208,-592,864,tex="red")
    for z in (584,844):
        box(1000,-816,z,1224,-576,z+20,tex="brass")
    box(928,-752,664,1016,-640,776,tex="brass")
    box(1248,-832,512,1504,-576,520,tex="mint")
    for y in (-884,-564):
        box(1216,y,512,1620,y+40,620,tex="brass")
    for i in range(6):
        box(1616+i*48,-820+i*18,540+i*12,1664+i*48,-580-i*18,740-i*12,
            tex="steel" if i%2 else "red")
    parts.append("}")

    for i, (x,y) in enumerate([(1190,-1150),(1330,-1270),(1350,-1024),(1500,-1400)]):
        entity("info_player_coop" if i else "info_player_start",x,y,540,'"angles" "-38 180 0"')
    for x,y,z in [(950,-1120,920),(720,-650,1110),(1300,-690,870),(1650,-1200,2050),
                  (750,420,1620),(1820,-1990,948),(1270,1720,990),(680,-1180,2650)]:
        entity("light",x,y,z,'"light" "570"\n"delay" "2"')
    for y in (-1520,320):
        entity("item_health",1740,y,548)
parts.append('')
maps = game / "maps"
maps.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    (path/"rig.wad").write_bytes(wad(lumps))
    (path/f"{name}.map").write_text("\n".join(parts))
    subprocess.run(["qbsp", f"{name}.map"], cwd=path, check=True)
    if name == "giant_duel":
        # the lab shell's light has no ray tracing backend; the pinned 2.0 build does
        tools = subprocess.run(["nix-build", "--no-out-link", str(Path(__file__).with_name("ericw-tools.nix"))],
                               check=True, capture_output=True, text=True).stdout.split()[-1]
        subprocess.run([f"{tools}/bin/light", "-extra", "-lit", "-threads", "4", f"{name}.bsp"], cwd=path, check=True)
        for suffix in ("bsp", "lit"):
            (maps/f"{name}.{suffix}").write_bytes((path/f"{name}.{suffix}").read_bytes())
        sys.exit()
    # Fixed face lighting for the blockout. BSP29 limits each texture extent
    # to 512, so all faces can share one 33x33 lightmap per shade.
    import struct
    data = bytearray((path/f"{name}.bsp").read_bytes())
    assert struct.unpack_from("<i", data)[0] == 29
    def lump(index):
        return struct.unpack_from("<ii", data, 4+8*index)
    planes, _ = lump(1)
    faces, size = lump(7)
    base = len(data)
    for shade in (45, 65, 88, 128):
        data.extend(bytes([shade]) * (33*33))
    for i in range(faces, faces+size, 20):
        plane, side = struct.unpack_from("<HH", data, i)
        x,y,z = struct.unpack_from("<fff", data, planes+20*plane)
        normal = (-x,-y,-z) if side else (x,y,z)
        shade = 3 if normal[2] > .5 else 0 if normal[2] < -.5 else 2 if normal[0] > 0 or normal[1] < 0 else 1
        struct.pack_into("<4Bi",data,i+12,0,255,255,255,shade*33*33)
    struct.pack_into("<ii",data,4+8*8,base,len(data)-base)
    (maps/f"{name}.bsp").write_bytes(data)
