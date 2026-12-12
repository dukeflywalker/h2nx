#!/usr/bin/env python3
"""dsp_kernels.py <dsp_programs.c>: after dsp_translate.py, in place.

The plain loops of the title's programs that do one thing to a run of words --
add them, scale them, scale and add -- handed to loops the compiler can do four
at a time (dsp_xlat_gen.h, xlat_k_*), which the translation's own, every
register in step, it cannot. The loop as translated stays for when its
addresses are not all in the window."""
import re
import sys

NUM = r'  /\* [0-9A-F]{4}: [0-9A-F]{6} \*/\n'
LOAD = r'\{ uint32_t t = r%s; r%s = r%s \+ 1; uint32_t v = \(px%s\[t\] & M24\); %s = \(v\); \}' + NUM
STORE = r'\{ uint32_t t = r%s; r%s = r%s \+ 1; uint32_t v = LIM\(0, a\); px%s\[t\] = v; \}' + NUM
ADDX0 = r'\{ int64_t w = a \+ ACC24\(x0\); a = SX56\(w\); fa = a; fs = w; \}' + NUM
I = r' *'


def load(d, g):
    return I + r'\{ uint32_t t = r(?P<%s>\d); r(?P=%s) = r(?P=%s) \+ 1; uint32_t v = \(px(?P=%s)\[t\] & M24\); %s = \(v\); \}' % (g, g, g, g, d) + NUM


def load_a(g, step):
    if step:
        return I + r'\{ uint32_t t = r(?P<%s>\d); r(?P=%s) = r(?P=%s) \+ 1; uint32_t v = \(px(?P=%s)\[t\] & M24\); a = ACC24\(v\); \}' % (g, g, g, g) + NUM
    return I + r'\{ uint32_t v = \(px(?P<%s>\d)\[r(?P=%s)\] & M24\); a = ACC24\(v\); \}' % (g, g) + NUM


def store(g, new):
    r = '(?P<%s>\\d)' % g if new else '(?P=%s)' % g
    return I + r'\{ uint32_t t = r%s; r(?P=%s) = r(?P=%s) \+ 1; uint32_t v = LIM\(0, a\); px(?P=%s)\[t\] = v; \}' % (r, g, g, g) + NUM


HEAD = r'(?P<pad> *)\{ uint32_t k(?P<d>\d) = (?P<n>\d+)u; if \(!k(?P=d)\) k(?P=d) = 0x10000;\n'
CYC = r' *cyc \+= k(?P=d) \* (?P<c>\d+)u;\n'
DO = r' *do \{\n'
END = r' *\} while \(--k(?P=d)\);\n *sr &= 0x80FF; \}\n'

PATTERNS = [
    # Y += X
    ('add', HEAD + CYC + DO + load('x0', 's') + load_a('t', False) + I + ADDX0 + store('t', False) + END,
     '{pad}if (xlat_k_add(px{t} + r{t}, px{t} + r{t}, px{s} + r{s}, {n}, &x0, &a)) {{\n'
     '{pad}  cyc += {n} * {c}u; r{s} += {n}; r{t} += {n}; fa = fs = a; sr &= 0x80FF;\n'
     '{pad}}} else\n'),
    # Z = X + Y
    ('add3', HEAD + CYC + DO + load('x0', 's') + load_a('t', True) + I + ADDX0 + store('o', True) + END,
     '{pad}if (xlat_k_add(px{o} + r{o}, px{t} + r{t}, px{s} + r{s}, {n}, &x0, &a)) {{\n'
     '{pad}  cyc += {n} * {c}u; r{s} += {n}; r{t} += {n}; r{o} += {n}; fa = fs = a; sr &= 0x80FF;\n'
     '{pad}}} else\n'),
    # Y += X * x0, rounded
    ('macr', HEAD + CYC + DO + load('x1', 's') + load_a('t', False)
     + I + r'\{ int64_t w = a \+ MUL\(x1, x0\); a = SX56\(w\); int ov = w != a; a = RND\(0, a\); fa = a; fs = ov \? ~a : a; \}' + NUM
     + store('t', False) + END,
     '{pad}if (xlat_k_macr(px{t} + r{t}, px{s} + r{s}, {n}, x0, &x1, &a)) {{\n'
     '{pad}  cyc += {n} * {c}u; r{s} += {n}; r{t} += {n}; fa = fs = a; sr &= 0x80FF;\n'
     '{pad}}} else\n'),
    # Y = X * y0, or Y += X * y0 if a flag's bit 1 is set
    ('gain', HEAD + DO + r' *cyc \+= 2;\n' + load('x0', 's')
     + r' *cyc \+= 2;\n *\{ a = SX56\(MUL\(y0, x0\)\); fa = a; fs = a; \}' + NUM
     + r' *cyc \+= 2;\n *\{ x1 = \(\(px(?P<f>\d)\[\(\(r(?P=f) \+ \(uint32_t\)(?P<o>\d+)\) & M24\)\] & M24\)\); \}' + NUM
     + r' *cyc \+= 6;\n *if \(!\(x1 >> 1 & 1\)\) goto (?P<l>\w+);' + NUM
     + r' *cyc \+= 2;\n *\{ uint32_t v = \(px(?P<t>\d)\[r(?P=t)\] & M24\); x0 = \(v\); \}' + NUM
     + r' *cyc \+= 2;\n *' + ADDX0 + r' *(?P=l): ;\n *cyc \+= 2;\n' + store('t', False) + END,
     '{pad}if (xlat_k_gain(px{t} + r{t}, px{s} + r{s}, {n}, y0, &px{f}[(r{f} + {o}u) & M24], &x0, &x1, &a)) {{\n'
     '{pad}  cyc += {n} * (x1 >> 1 & 1 ? 18u : 14u); r{s} += {n}; r{t} += {n}; fa = fs = a; sr &= 0x80FF;\n'
     '{pad}}} else\n'),
]


def main():
    path = sys.argv[1]
    text = open(path).read()
    if 'xlat_k_' in text:
        sys.exit('%s: already done' % path)
    for name, pat, put in PATTERNS:
        # only with its addresses checked: the reads through pointers (px)
        text, n = re.subn(pat, lambda m: put.format(**m.groupdict()) + m[0], text)
        print('%s: %d loops' % (name, n))
    open(path, 'w').write(text)


main()
