#!/usr/bin/env python3
"""XMM lanes in the generated code through macros.

    xmm_regs.py <generated .c files...>

The lifter writes a scalar SSE operation as `xmm3.f[0] = xmm3.f[0] * xmm7.f[0];`,
a member of a union. On the Switch the XMM registers are CPU vector registers
(recomp_types.h, XBOX_XMM_IN_CPU), which have no members, so each becomes
`XMM_SETF(xmm3, 0, XMM_F(xmm3, 0) * XMM_F(xmm7, 0));`; elsewhere the macros are
the members again. Idempotent; run after the lift (scripts/lift.sh).
"""
import re, sys

ASSIGN = re.compile(r"\bxmm([0-7])\.([fu])\[([0-3])\] = ([^;=][^;]*);")
READ = re.compile(r"\bxmm([0-7])\.([fu])\[([0-3])\]")
OTHER = re.compile(r"\bxmm[0-7]\.")


def main():
    total = 0
    for path in sys.argv[1:]:
        s = open(path, encoding="utf-8").read()
        t, a = ASSIGN.subn(lambda m: "XMM_SET%s(xmm%s, %s, %s);" % (m[2].upper(), m[1], m[3], m[4]), s)
        t, b = READ.subn(lambda m: "XMM_%s(xmm%s, %s)" % (m[2].upper(), m[1], m[3]), t)
        left = [l for l in t.split("\n") if OTHER.search(l)]
        if left:
            sys.exit("%s: an XMM member this does not know: %s" % (path, left[0].strip()))
        if t != s:
            open(path, "w", encoding="utf-8").write(t)
            total += a + b
    print("xmm_regs: %d lane accesses rewritten" % total)


if __name__ == "__main__":
    main()
