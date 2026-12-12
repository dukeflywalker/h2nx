#!/usr/bin/env python3
"""Jump tables in the generated code as C switches.

    switch_tables.py <default.xbe> <generated .c files...>

The lifter writes a jump table as the table's entry read from guest memory and
compared with every target in turn: up to 32 comparisons for one dispatch, in
Havok's MOPP interpreter (sub_00309940, sub_0030AA70) once an instruction. The
tables are constant, in the executable, so ahead of each goes a `switch` on the
index with the entries read from the XBE here; the chain stays behind it for an
index the table does not have. Idempotent; run after the lift (scripts/lift.sh).
"""
import re, struct, sys

SITE = re.compile(r"^(\s*)\{ uint32_t _jt = MEM32\((e[abcd]x|e[sd]i|ebp) \* 4 \+ (0x[0-9A-Fa-f]+)\); /\* switch: (\d+)")
CASE = re.compile(r"^\s*if \(_jt == 0x([0-9A-Fa-f]+)u\) goto (loc_[0-9A-Fa-f]+);")
MARK = "/* jump table (tools/switch_tables.py) */"


class Xbe:
    def __init__(self, path):
        d = self.d = open(path, "rb").read()
        base, = struct.unpack_from("<I", d, 0x104)
        n, at = struct.unpack_from("<II", d, 0x11C)
        self.sec = [struct.unpack_from("<4I", d, at - base + 0x38 * i + 4) for i in range(n)]

    def u32(self, va):
        for v, vs, r, rs in self.sec:
            if v <= va < v + min(vs, rs) - 3:
                return struct.unpack_from("<I", self.d, r + va - v)[0]
        return None


def main():
    xbe, sites, cases = Xbe(sys.argv[1]), 0, 0
    for path in sys.argv[2:]:
        L = open(path, encoding="utf-8").read().split("\n")
        out, i, changed = [], 0, False
        while i < len(L):
            m = SITE.match(L[i])
            if m and not (out and MARK in out[-1]):
                targets, j = {}, i + 1
                while (c := CASE.match(L[j])):
                    targets[int(c[1], 16)] = c[2]
                    j += 1
                table, misses, k = {}, 0, 0
                while k < 1024 and misses < 16:
                    t = xbe.u32(int(m[3], 16) + 4 * k)
                    if t in targets:
                        table[k], misses = targets[t], 0
                    else:
                        misses += 1
                        if k >= int(m[4]) and misses >= 4:
                            break
                    k += 1
                if len(table) >= 3:
                    by = {}
                    for k, t in table.items():
                        by.setdefault(t, []).append(k)
                    s = " ".join(" ".join("case %d:" % k for k in ks) + " goto %s;" % t for t, ks in by.items())
                    out.append("%sswitch (%s) { %s default: break; } %s" % (m[1], m[2], s, MARK))
                    sites += 1
                    cases += len(table)
                    changed = True
            out.append(L[i])
            i += 1
        if changed:
            open(path, "w", encoding="utf-8").write("\n".join(out))
    print("switch_tables: %d tables, %d entries" % (sites, cases))


if __name__ == "__main__":
    main()
