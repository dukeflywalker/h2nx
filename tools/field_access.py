#!/usr/bin/env python3
"""Memory accesses at a register plus a small constant, marked as such.

    field_access.py <generated .c files...>

`MEM32(ecx + 0x28)` becomes `MEM32_F(ecx, 0x28)`, and so on for every width,
the stores, the stack forms (_STK) and the SSE ones; `XMM_SCALAR(MEMF(x))`
becomes `XMM_SCALAR_MEM(x)`. Where guest memory is a flat window at a host
register (the Switch, recomp_types.h XBOX_FLAT_CODE) the address is then
window + ecx + 0x28 with no wrap at 4 GB, so the compiler makes window + ecx
once and the constants are in the loads and stores; with the sum taken first,
in 32 bits, each access had an add of its own. Only constants up to 32 KB
either way: a pointer within that of 4 GB or of 0 is not one, where a constant
the size of an address is a table and its register an index, which may be
negative. Elsewhere the macros are the plain ones. Idempotent; run after
explicit_stores.py, stack_access.py and xmm_regs.py (scripts/lift.sh).
"""
import re, sys

REG = r"(e[abcd]x|e[sd]i|ebp|esp)"
NUM = r"(-?(?:0x[0-9A-Fa-f]+|[0-9]+))"
OFF = r"(?: \+ " + NUM + r")?"
LOAD = re.compile(r"\b(S?MEM(?:8|16|32|F|D)(?:_STK)?|XMM_MEM)\(" + REG + OFF + r"\)")
STORE = re.compile(r"\b(ST(?:8|16|32)(?:_STK)?|XMM_STORE(?:_LOW|_HIGH)?)\(" + REG + OFF + r", ")
HALF = re.compile(r"\b(XMM_LOAD_(?:LOW|HIGH))\((xmm[0-7]), " + REG + OFF + r"\)")
SCALAR_F = re.compile(r"\bXMM_SCALAR\(MEMF_F\(([^()]*)\)\)")
SCALAR = re.compile(r"\bXMM_SCALAR\(MEMF\(((?:[^()]|\([^()]*\))*)\)\)")


def small(n):
    return n is None or abs(int(n, 0)) <= 0x7FFF


def main():
    total = 0
    for path in sys.argv[1:]:
        s = open(path, encoding="utf-8").read()
        t, a = LOAD.subn(lambda m: "%s_F(%s, %s)" % (m[1], m[2], m[3] or "0") if small(m[3]) else m[0], s)
        t, b = STORE.subn(lambda m: "%s_F(%s, %s, " % (m[1], m[2], m[3] or "0") if small(m[3]) else m[0], t)
        t, c = HALF.subn(lambda m: "%s_F(%s, %s, %s)" % (m[1], m[2], m[3], m[4] or "0") if small(m[4]) else m[0], t)
        t, d = SCALAR_F.subn(r"XMM_SCALAR_MEM_F(\1)", t)
        t, e = SCALAR.subn(r"XMM_SCALAR_MEM(\1)", t)
        if t != s:
            open(path, "w", encoding="utf-8").write(t)
            total += a + b + c + d + e
    print("field_access: %d accesses rewritten" % total)


if __name__ == "__main__":
    main()
