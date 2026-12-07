#!/usr/bin/env python3
"""Collects the textures embedded in the maps of a Quake pak into a WAD2 file, so qbsp can
compile a map that uses stock textures. The wad is a build input only: do not commit it.

    python3 -I tests/maps/pak-textures-to-wad.py <pak0.pak> <out.wad> [maps/start.bsp ...]
"""
import struct
import sys


def pak_file(data, wanted):
    _, ofs, length = struct.unpack("<4sii", data[:12])
    for i in range(length // 64):
        name, pos, size = struct.unpack("<56sii", data[ofs + i * 64: ofs + i * 64 + 64])
        if name.split(b"\0")[0].decode() == wanted:
            return data[pos: pos + size]
    raise SystemExit("not in the pak: " + wanted)


def bsp_textures(bsp):
    ofs, length = struct.unpack("<ii", bsp[4 + 2 * 8: 4 + 2 * 8 + 8])
    lump = bsp[ofs: ofs + length]
    count, = struct.unpack("<i", lump[:4])
    for i in range(count):
        off, = struct.unpack("<i", lump[4 + 4 * i: 8 + 4 * i])
        if off <= 0:
            continue
        name = lump[off: off + 16].split(b"\0")[0].decode()
        w, h = struct.unpack("<ii", lump[off + 16: off + 24])
        size = 40 + (w * h * 85) // 64  # header plus the four mip levels
        yield name, lump[off: off + size]


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    pak = open(sys.argv[1], "rb").read()
    found = {}
    for bsp_name in sys.argv[3:] or ["maps/start.bsp"]:
        for name, blob in bsp_textures(pak_file(pak, bsp_name)):
            found.setdefault(name.lower(), blob)
    body, table, pos = b"", b"", 12
    for name, blob in found.items():
        table += struct.pack("<iiibbh16s", pos + len(body), len(blob), len(blob), 0x44, 0, 0, name.encode())
        body += blob
    out = struct.pack("<4sii", b"WAD2", len(found), pos + len(body)) + body + table
    open(sys.argv[2], "wb").write(out)
    print("%d textures -> %s" % (len(found), sys.argv[2]))


main()
