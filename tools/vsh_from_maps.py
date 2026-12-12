#!/usr/bin/env python3
"""Every vertex program in the game's own files, for gen_vsh_shaders.py.

    vsh_from_maps.py <game files dir> <progs dir>

The maps hold each vertex program as D3D's compiled form: a word 0x2078 with
the instruction count in its high half, then four words an instruction, the
first zero and the last one's final bit set. All of them, over every map and
default.xbe, are written to <progs dir>/<hash>.vsh, the form and the hash the
renderer uses (nx/src/nx_vk_backend.c, vsh_decode; nv2a_backend_ext.h,
nv2a_vsh_inputs_used), so the build compiles each one whether or not a test
run ever drew with it (RECOMP_VSH_PROGS_DIR finds only those). They come from
your copy of the game: <progs dir> stays out of git.
"""
import glob, os, struct, sys


def field(ins, dw, lo, width):
    return (ins[dw] >> lo) & ((1 << width) - 1)


def programs(d):
    """The programs in one file's bytes, each a tuple of instructions."""
    pos = -1
    while (pos := d.find(b"\x78\x20", pos + 1)) >= 0:
        if pos + 4 > len(d):
            return
        n = struct.unpack_from("<H", d, pos + 2)[0]
        if not 1 <= n <= 136 or pos + 4 + 16 * n > len(d):
            continue
        prog = tuple(struct.unpack_from("<4I", d, pos + 4 + 16 * i) for i in range(n))
        if all(p[0] == 0 for p in prog) and prog[-1][3] & 1 and not any(p[3] & 1 for p in prog[:-1]):
            yield prog


def inputs_used(prog):
    m = 0
    for ins in prog:
        mac, ilu = field(ins, 1, 21, 4), field(ins, 1, 25, 3)
        ua, ub, uc = mac != 0, mac == 2 or 4 <= mac <= 12, mac in (3, 4) or ilu != 0
        if (ua and field(ins, 2, 26, 2) == 2) or (ub and field(ins, 2, 11, 2) == 2) \
                or (uc and field(ins, 3, 28, 2) == 2):
            m |= 1 << field(ins, 1, 9, 4)
    return m


def decode(prog):
    """(rows of eight words, hash): vsh_decode's."""
    mask, h, rows = inputs_used(prog), 2166136261, []
    for ins in prog:
        f = lambda dw, lo, w: field(ins, dw, lo, w)
        o = [f(1, 21, 4) | f(1, 25, 3) << 4 | f(3, 24, 4) << 8 | f(3, 16, 4) << 12 | f(3, 20, 4) << 16
             | f(3, 12, 4) << 20 | f(3, 2, 1) << 24 | f(3, 11, 1) << 25 | f(3, 0, 1) << 26, f(3, 3, 8)]
        for neg, swz, mux, reg in ((f(1, 8, 1), f(1, 0, 8), f(2, 26, 2), f(2, 28, 4)),
                                   (f(2, 25, 1), f(2, 17, 8), f(2, 11, 2), f(2, 13, 4)),
                                   (f(2, 10, 1), f(2, 2, 8), f(3, 28, 2), f(2, 0, 2) << 2 | f(3, 30, 2))):
            if reg > 12:
                reg = 0
            slot = bin(mask & ((1 << f(1, 9, 4)) - 1)).count("1") if mux == 2 else 0
            o.append(mux | reg << 2 | slot << 6 | neg << 10 | f(3, 1, 1) << 11 | (swz >> 6 & 3) << 12
                     | (swz >> 4 & 3) << 14 | (swz >> 2 & 3) << 16 | (swz & 3) << 18 | f(1, 13, 8) << 20)
        for w in o:
            h = ((h ^ w) * 16777619) & 0xFFFFFFFF
        rows.append(o + [0, 0, 0])
    return rows, h, bin(mask).count("1")


def main():
    game, out = sys.argv[1:3]
    files = sorted(glob.glob(os.path.join(game, "maps", "*.map"))) + [os.path.join(game, "default.xbe")]
    found = set()
    for path in files:
        if os.path.exists(path):
            found.update(programs(open(path, "rb").read()))
    os.makedirs(out, exist_ok=True)
    had, hashes = {p[:-4] for p in os.listdir(out) if p.endswith(".vsh")}, {}
    for prog in found:
        rows, h, nin = decode(prog)
        text = "nins %d nin %d\n" % (len(rows), nin) + "".join(
            " ".join("%08X" % w for w in r) + "\n" for r in rows)
        if hashes.setdefault("%08X" % h, text) != text:
            sys.exit("two programs with hash %08X" % h)
    for name, text in hashes.items():
        path = os.path.join(out, name + ".vsh")
        if os.path.exists(path):
            if open(path).read() != text:
                sys.exit("%s differs from the game's program" % path)
        else:
            open(path, "w").write(text)
    print("%d vertex programs in the game's files: %d new in %s, %d there already; %d there are not in the files"
          % (len(hashes), len(set(hashes) - had), out, len(set(hashes) & had), len(had - set(hashes))))


if __name__ == "__main__":
    main()
