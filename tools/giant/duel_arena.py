"""Fixed circular arena for the two-mech test. Heights are walking surfaces."""
from math import cos, sin, pi


def arena(parts, box, entity):
    def polar(r, i):
        return round(r*cos(i*pi/12)), round(r*sin(i*pi/12))

    def sector(i, inner, outer, bottom, top, tex):
        # Inward planes of a CCW trapezoid, plus floor and ceiling.
        v = [polar(inner,i), polar(outer,i), polar(outer,i+1), polar(inner,i+1)]
        faces = [f"( {x} {y} 0 ) ( {x} {y} 1 ) ( {u} {w} 0 )"
                 for (x,y),(u,w) in zip(v,v[1:]+v[:1])]
        faces += [f"( 0 0 {bottom} ) ( 1 0 {bottom} ) ( 0 1 {bottom} )",
                  f"( 0 0 {top} ) ( 0 1 {top} ) ( 1 0 {top} )"]
        parts.append("{\n" + "".join(f"{f} {tex} 0 0 0 4 4\n" for f in faces) + "}")

    box(-3968,-3968,-64,3968,3968,0,tex="ice",scale=4)
    box(-3968,-3968,3904,3968,3968,3968,scale=4)
    for i in range(24):
        sector(i, 3830, 3968, -64, 3968, "ice" if i%3 else "steel")
        # Continuous lower racetrack. Alternate open bays and high nests.
        levels = [(2250, 576)]
        if i%6 in (0,1,4,5):
            levels.append((2770,1320))
        if i in (9,10,11,12,13,14,2,3,20,21):
            levels.append((2950,2056))
        for r,z in levels:
            sector(i,r,3870,z-72,z-16,"steel")
            sector(i,r,3870,z-16,z,"ice" if z==1320 else "brass" if z==576 else "snow")
        if i%2:
            x,y = polar(3330,i)
            box(x-80,y-80,0,x+80,y+80,3904,scale=4)
            for z in (640,1392,2130,3200):
                box(x-100,y-100,z,x+100,y+100,z+36,tex="red" if x>0 else "brass")
        if i%3==1:
            x,y = polar(2600,i+.5)
            box(x-90,y-90,576,x+90,y+90,738)
            box(x-100,y-100,738,x+100,y+100,762,tex="snow")
    for sign in (-1,1):
        # Stair access from the pit, two raised firing piers and service bays.
        for n in range(36):
            y = sign*(1400+24*n)
            box(-360,y-12,0,-72,y+12,(n+1)*16,tex="snow")
        y = sign*1820
        box(-1712,y-530,496,-1248,y+530,576)
        box(1740,y-560,496,2210,y+560,576)
        box(1792,y-160,576,2112,y+160,584,tex="mint")
        box(-2400,y-210,1240,-1710,y+210,1320)
        for x in (-2200,2200):
            box(x-60,y-60,0,x+60,y+60,1240)
    parts.append("}")
    for i,x in enumerate((0,120,-120,240)):
        entity("info_player_coop" if i else "info_player_start",x,-2810,1350,'"angles" "-4 90 0"')
    for y in (-1,1):
        entity("item_health",2400,y*1600,612)
        entity("item_health",-3100,y*420,1356)


def duel_sprites(folder):
    import struct
    header = struct.pack("<4siifiiifiiiiii", b"IDSP",1,2,136.,192,192,1,0.,0,0,-96,96,192,192)
    def pixel(x,y):
        if min(x,y) > 34:
            return 255
        return 15 if min(x,y) > 24 or max(x,y) > 86 else 106
    def target(x, y):
        d = x*x + y*y
        if 63**2 < d < 90**2 or d < 17**2:
            return 254 if d < 72**2 else 245
        if d < 96**2 and (d > 53**2 or d < 24**2):
            return 0
        return 255
    for name, fn in (("repair", pixel), ("open", target)):
        pixels = bytes(fn(abs(x), abs(y)) for y in range(-96,96) for x in range(-96,96))
        (folder / f"{name}.spr").write_bytes(header + pixels)
