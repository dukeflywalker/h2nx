#!/usr/bin/env python3
"""xbe_bake.py GAME_FOLDER OUT: the two 1.5 executables, packed for h2nx.nro.

h2nx.nro holds them (nx/src/xbe_pack.S), so the SD card needs only the .nro and
the player's disc image, whose own executables are 1.0. They come from the
player's disc like the rest of the .nro's code: OUT is never in git.

OUT: "H2XBE1\\0\\0", a count, then for each a 32-byte name, its size, the packed
size and the zlib data (little-endian, each on 4 bytes).
"""
import struct
import sys
import zlib
from pathlib import Path

NAMES = ("default.xbe", "downloader.xbe")


def pack(game):
    out = bytearray(b"H2XBE1\0\0" + struct.pack("<I", len(NAMES)))
    for name in NAMES:
        data = (Path(game) / name).read_bytes()
        z = zlib.compress(data, 9)
        z += b"\0" * (-len(z) % 4)
        out += struct.pack("<32sII", name.encode(), len(data), len(z)) + z
    return bytes(out)


if __name__ == "__main__":
    Path(sys.argv[2]).write_bytes(pack(sys.argv[1]))
