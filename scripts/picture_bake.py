#!/usr/bin/env python3
"""The h2nx Settings picture's PNG as the game's texture (h2nx, GPL-3.0).

The game draws a menu picture from a D3D texture. Ours is 512x512 A8R8G8B8 in
the NV2A's swizzled order (Morton: x bit 0, y bit 0, x bit 1, ...), each texel
B, G, R, A in memory. This writes it zlib-compressed; nx/src/h2nx_picture.c
unpacks it once into contiguous memory.

    picture_bake.py --png assets/settings-picture/settings-picture.png --out settings-picture.bin

The standard library only: the build machine needs nothing more.
"""
import argparse
import struct
import sys
import zlib

SIZE = 512


def swizzle_index(x, y, w, h):
    """the texel's place in a square swizzled texture"""
    if w != h or w & (w - 1):
        raise ValueError('swizzle: only square, power-of-two textures (%dx%d)' % (w, h))
    i, bit, out = 0, 1, 0
    while bit < w:
        if x & bit:
            out |= 1 << (2 * i)
        if y & bit:
            out |= 1 << (2 * i + 1)
        bit <<= 1
        i += 1
    return out


def _paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def read_png(path):
    """(width, height, RGBA bytes) of an 8-bit RGBA, non-interlaced PNG"""
    with open(path, 'rb') as f:
        data = f.read()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError('%s: not a PNG' % path)
    pos, head, idat = 8, None, []
    while pos + 8 <= len(data):
        n, kind = struct.unpack('>I4s', data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        if kind == b'IHDR':
            head = struct.unpack('>IIBBBBB', body)
        elif kind == b'IDAT':
            idat.append(body)
        elif kind == b'IEND':
            break
        pos += 12 + n
    if not head:
        raise ValueError('%s: no IHDR' % path)
    w, h, depth, colour, _, _, interlace = head
    if depth != 8:
        raise ValueError('%s: %d-bit; the picture must be 8-bit RGBA' % (path, depth))
    if colour == 3:
        raise ValueError('%s: a palette PNG; the picture must be 8-bit RGBA' % path)
    if colour != 6:
        raise ValueError('%s: colour type %d; the picture must be 8-bit RGBA' % (path, colour))
    if interlace:
        raise ValueError('%s: interlaced; the picture must not be' % path)
    raw = zlib.decompress(b''.join(idat))
    stride = w * 4
    if len(raw) != h * (stride + 1):
        raise ValueError('%s: %d bytes of pixels, %d expected' % (path, len(raw), h * (stride + 1)))
    out, prev = bytearray(), bytearray(stride)
    for y in range(h):
        ftype = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - 4] if i >= 4 else 0
            b = prev[i]
            c = prev[i - 4] if i >= 4 else 0
            if ftype == 0:
                pred = 0
            elif ftype == 1:
                pred = a
            elif ftype == 2:
                pred = b
            elif ftype == 3:
                pred = (a + b) // 2
            elif ftype == 4:
                pred = _paeth(a, b, c)
            else:
                raise ValueError('%s: row %d has filter %d' % (path, y, ftype))
            line[i] = (line[i] + pred) & 0xFF
        out += line
        prev = line
    return w, h, bytes(out)


def bake(png_path):
    """the PNG as the game's texture, zlib level 9"""
    w, h, rgba = read_png(png_path)
    if (w, h) != (SIZE, SIZE):
        raise ValueError('%s: %dx%d; the picture must be %dx%d' % (png_path, w, h, SIZE, SIZE))
    tex = bytearray(SIZE * SIZE * 4)
    for y in range(SIZE):
        row = y * SIZE * 4
        for x in range(SIZE):
            r, g, b, a = rgba[row + 4 * x:row + 4 * x + 4]
            at = swizzle_index(x, y, SIZE, SIZE) * 4
            tex[at:at + 4] = bytes((b, g, r, a))
    return zlib.compress(bytes(tex), 9)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--png', required=True)
    ap.add_argument('--out', required=True)
    args = ap.parse_args(argv)
    data = bake(args.png)
    with open(args.out, 'wb') as f:
        f.write(data)
    return 0


if __name__ == '__main__':
    sys.exit(main())
