#!/usr/bin/env python3
"""Mark the generated code's stack accesses, so the page map can skip its check.

    tools/stack_access.py file.c...

    MEM32(esp + 8)          ->   MEM32_STK(esp + 8)
    ST32(esp + 0xC, edx);   ->   ST32_STK(esp + 0xC, edx);

With the page map (XBOX_PAGEMAP: the Switch) every guest access tests whether
its address is guest RAM or the contiguous window and calls out of line
otherwise (device registers, mirrors): about six instructions a load on
AArch64, against two for a plain one. An address formed from esp is always
a guest stack, which lives in guest RAM or the contiguous window, never a
device register, so recomp_types.h gives the _STK forms the two-way RAM/window
access without the device test; flat builds define them as the ordinary
macros. PUSH32 and POP32
use them in the header. Only esp: the title's optimised code uses ebp as an
ordinary register too, so an ebp-based address proves nothing. H2NX_STACK_CHECK
builds the _STK forms with a check that the address really is RAM or the window.

Idempotent; run after tools/explicit_stores.py (scripts/lift.sh).
"""
import re
import sys
from pathlib import Path

# MEMn( / SMEMn( / STn( followed directly by esp and then the end of the
# address or an operator: esp itself, esp + ..., esp - ...
PAT = re.compile(r"\b(S?MEM(?:8|16|32)|ST(?:8|16|32))\((\s*esp\s*(?:[-+)]|,))")


def main():
    total = 0
    for name in sys.argv[1:]:
        p = Path(name)
        s = p.read_text(errors="replace")
        n2, n = PAT.subn(lambda m: m.group(1) + "_STK(" + m.group(2), s)
        if n:
            p.write_text(n2)
            total += n
    print("stack accesses marked: %d" % total)


if __name__ == "__main__":
    main()
