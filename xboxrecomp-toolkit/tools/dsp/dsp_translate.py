#!/usr/bin/env python3
# The title's DSP programs (the MCPX's GP and EP) as C, ahead of time.
#
#   dsp_translate.py OUT.c gp-XXXXXXXX.bin [ep-XXXXXXXX.bin ...]
#
# Each input is a program memory (4096 little-endian words) saved by a run with
# RECOMP_APU_DSP_IMAGE=<dir>. The output holds the game's code, translated:
# like the rest of the lifted game it stays out of git and out of releases.
#
# What an instruction does follows xboxrecomp-toolkit/src/apu/dsp/dsp_emu.c.inc
# (xemu's, adapted from Hatari's DSP M56001 emulation), so this program is
# under that file's licence:
#
#   Copyright (c) 2003-2008 ARAnyM developer team, (c) 2008 Thomas Huth,
#   (c) 2015 espes, (c) 2020-2025 Matt Borgerson
#   This program is free software; you can redistribute it and/or modify it
#   under the terms of the GNU General Public License as published by the Free
#   Software Foundation; either version 2 of the License, or (at your option)
#   any later version.
#
# How it works: the code that can be reached from P:0 and P:29 (where a frame
# starts) without an indirect jump becomes one C function a program: a label
# an entry point, the DSP's registers in C locals, the accumulators as 64-bit
# numbers, the hardware loops as C loops. What it does not know it leaves to the interpreter: the function
# returns with the program counter there, and is entered again at the next
# label the interpreter reaches. Not kept up, and checked here to be unread:
# the flags E, U, L and C. Kept: N, Z, V (as fa, the last result, and fs, its
# sign had it not wrapped).
import re
import struct
import sys

M24 = 0xFFFFFF
REG = {4: 'x0', 5: 'x1', 6: 'y0', 7: 'y1'}
for i in range(8):
    REG[0x10 + i] = 'r%d' % i
    REG[0x18 + i] = 'n%d' % i
SRC = ['x0', 'y0', 'x1', 'y1']
PAIR = [('x0', 'x0'), ('y0', 'y0'), ('x1', 'x0'), ('y1', 'y0'),
        ('x0', 'y1'), ('y0', 'x0'), ('x1', 'y0'), ('y1', 'x1')]
CC = {1: 'fs >= 0', 2: 'fa != 0', 3: 'fa >= 0', 7: 'fa != 0 && fs >= 0',
      9: 'fs < 0', 10: 'fa == 0', 11: 'fa < 0', 15: 'fa == 0 || fs < 0'}


class Unknown(Exception):
    pass


class Addr(str):
    """An address in C, from address register reg plus off."""
    def __new__(cls, text, reg, off=0):
        a = super().__new__(cls, text)
        a.reg, a.off = reg, off
        return a


def sext(bits, v):
    return (v ^ (1 << (bits - 1))) - (1 << (bits - 1))


class Ins:
    """One instruction: its C (body), where it can go (succ), what ends it."""
    def __init__(self, pc):
        self.pc = pc
        self.len = 1
        self.cyc = 2
        self.c = []           # statements
        self.kind = ''        # '', bra, bcc, bsr, rts, do, periph, rep, unknown
        self.cond = None      # for bcc: C condition
        self.target = None    # branch target / loop end (LA + 1)
        self.count = None     # do / rep: C expression
        self.sm = None        # scaling: 'set', 'clear'
        self.acc = False      # reads an accumulator through the limiter, or rounds
        self.why = ''


class Prog:
    def __init__(self, name, words):
        self.name = name
        self.p = words
        self.ins = {}
        self.sm = {}
        self.nlab = 0
        self.funcs = []       # the loops' functions
        self.notes = []
        self.fast = set()     # address registers whose range a loop has checked
        self.reads = []       # for that: (space, register, offset) ...
        self.mods = []        # ... (register, step) ...
        self.written = set()  # ... and registers written otherwise

    # ---- registers ----
    def rd(self, n):
        """Register n as a move reads it (accumulators limited)."""
        if n in (14, 15):
            self.cur.acc = True
            return 'LIM(%s)' % 'ab'[n - 14]
        if n in (8, 9):
            return '((uint32_t)%s & M24)' % 'ab'[n - 8]
        if n in (10, 11):
            return '((uint32_t)(%s >> 48) & 0xFF)' % 'ab'[n - 10]
        if n in (12, 13):
            return '((uint32_t)(%s >> 24) & M24)' % 'ab'[n - 12]
        if n in REG:
            return REG[n]
        raise Unknown('register %02X read' % n)

    def wr(self, n, v):
        """v (24 bits) to register n."""
        self.written.add(n)
        if n in (14, 15):
            return '%s = ACC24(%s);' % ('ab'[n - 14], v)
        if n in (8, 9):
            return '%s = SETA0(%s, %s);' % ('ab'[n - 8], 'ab'[n - 8], v)
        if n in (10, 11):
            return '%s = SETA2(%s, %s);' % ('ab'[n - 10], 'ab'[n - 10], v)
        if n in (12, 13):
            return '%s = SETA1(%s, %s);' % ('ab'[n - 12], 'ab'[n - 12], v)
        if n in REG:
            return '%s = (%s)%s;' % (REG[n], v, ' & 0xFFFF' if n >= 16 else '')
        raise Unknown('register %02X written' % n)

    # ---- memory ----
    def mrd(self, space, addr):
        if isinstance(addr, int):
            if space == 'x':
                if 0xC00 <= addr < 0x1000:
                    addr += 0x800
                if addr < 0x1000 or 0x1400 <= addr < 0x1800:
                    return '(win[0x%X] & M24)' % addr
                return 'xlat_rd(core, DSP_SPACE_X, 0x%X)' % addr
            if space == 'y' and addr < 0x800:
                return '(win[0x%X] & M24)' % (0x1800 + addr)
            if space == 'p' and addr < 0x1000:
                return '(win[0x%X] & M24)' % (0x2800 + addr)
            raise Unknown('read of %s:%X' % (space, addr))
        if isinstance(addr, Addr) and space != 'p':
            self.reads.append((space, addr.reg, addr.off, self.cur.pc))
            if (space, addr.reg) in self.fast:
                return '(p%s%d[%s] & M24)' % (space, addr.reg, addr)
        return {'x': 'XRD', 'y': 'YRD', 'p': 'PRD'}[space] + '(%s)' % addr

    def mwr(self, space, addr, v):
        if isinstance(addr, int):
            if space == 'x':
                if 0xC00 <= addr < 0x1000:
                    addr += 0x800
                if addr < 0x1000 or 0x1400 <= addr < 0x1800:
                    return 'win[0x%X] = %s;' % (addr, v)
                self.cur.kind = 'periph'
                return 'xlat_wr(core, DSP_SPACE_X, 0x%X, %s);' % (addr, v)
            if space == 'y' and addr < 0x800:
                return 'win[0x%X] = %s;' % (0x1800 + addr, v)
            raise Unknown('write to %s:%X' % (space, addr))
        if isinstance(addr, Addr) and space != 'p':
            self.reads.append((space, addr.reg, addr.off, self.cur.pc))
            if (space, addr.reg) in self.fast:
                return 'p%s%d[%s] = %s;' % (space, addr.reg, addr, v)
        if space == 'p':
            self.cur.kind = 'periph'      # it may be the program itself
        elif space == 'x':
            return 'XWR(%s, %s);' % (addr, v)
        return {'y': 'YWR', 'p': 'PWR'}[space] + '(%s, %s);' % (addr, v)

    def ea(self, mode, t):
        """Effective address -> (statements, address, is-immediate). t: a
        temporary's name."""
        m, n = mode >> 3, mode & 7
        r, nn = 'r%d' % n, 'n%d' % n
        dec = 'uint32_t %s = %s; ' % (t, r)
        free = any(x[1] == n for x in self.fast)
        wrap = '%s = %s%s%s;' if free else '%s = (%s%s%s) & 0xFFFF;'
        if free:
            nn = '(uint32_t)(int16_t)' + nn
        T = Addr(t, n)
        if m <= 3:
            self.mods.append((n, ['-n', '+n', '-1', '+1'][m], self.cur.pc))
            return [dec + wrap % (r, r, *[(' - ', nn), (' + ', nn), (' - ', '1'), (' + ', '1')][m])], T, False
        if m == 4:
            return [], Addr(r, n), False
        if m == 5:
            self.cur.cyc += 2
            return ['uint32_t %s = (%s + %s) & 0xFFFF;' % (t, r, nn)], Addr(t, n, 'n'), False
        if m == 6:
            self.cur.cyc += 2
            w = self.p[self.cur.pc + 1]
            self.cur.len = 2
            return [], w, n != 0
        self.cur.cyc += 2
        self.mods.append((n, '-1', None))
        return [wrap % (r, r, ' - ', '1')], Addr(r, n), False

    # ---- arithmetic ----
    def flags(self, d, raw=None):
        """After a result in d: fs from the unwrapped result, or V clear."""
        return ['fa = %s; fs = %s;' % (d, raw or d)]

    def alu(self, op):
        if op == 0:
            return []
        d = 'ab'[(op >> 3) & 1]
        o = 'ba'[(op >> 3) & 1]
        if op >= 0x80:
            s1, s2 = PAIR[(op >> 4) & 7]
            k = op & 3
            mul = '%sMUL(%s, %s)' % ('-' if op & 4 else '', s1, s2)
            if k >= 2:
                out = ['int64_t w = %s + %s; %s = SX56(w);' % (d, mul, d)]
            else:
                out = ['%s = SX56(%s);' % (d, mul)]
            if k & 1:
                self.cur.acc = True
                if k == 1:
                    return out + ['%s = RND(%s); fa = %s; fs = %s;' % (d, d, d, d)]
                return out + ['int ov = w != %s; %s = RND(%s); fa = %s; fs = ov ? ~%s : %s;' % (d, d, d, d, d, d)]
            return out + self.flags(d, 'w' if k == 2 else None)
        if op >= 0x40:
            s = SRC[(op >> 4) & 3]
            f = op & 7
            if f == 0:
                return ['int64_t w = %s + ACC24(%s); %s = SX56(w);' % (d, s, d)] + self.flags(d, 'w')
            if f == 1:
                return ['%s = ACC24(%s);' % (d, s)]
            if f == 4:
                return ['int64_t w = %s - ACC24(%s); %s = SX56(w);' % (d, s, d)] + self.flags(d, 'w')
            if f == 5:
                return ['fs = %s - ACC24(%s); fa = SX56(fs);' % (d, s)]
            if f == 7:
                return ['fs = SX56(ABS(%s)) - ABS(ACC24(%s)); fa = SX56(fs);' % (d, s)]
            e = {2: '|', 3: '^', 6: '&'}[f]
            return ['%s = SETA1(%s, ((uint32_t)(%s >> 24) & M24) %s %s);' % (d, d, d, e, s),
                    'fa = fs = A1S(%s);' % d]
        f = op & 0x37
        if f == 0x01:
            return ['%s = %s;' % (d, o)]
        if f == 0x03:
            return self.flags(d)
        if f == 0x05:
            return ['fs = %s - %s; fa = SX56(fs);' % (d, o)]
        if f == 0x07:
            return ['fs = SX56(ABS(%s)) - SX56(ABS(%s)); fa = SX56(fs);' % (d, o)]
        if f in (0x10, 0x14):
            return ['int64_t w = %s %s %s; %s = SX56(w);' % (d, '+-'[f == 0x14], o, d)] + self.flags(d, 'w')
        if f == 0x13:
            return ['%s = fa = fs = 0;' % d]
        if f in (0x20, 0x30, 0x24, 0x34):
            hi, lo = ('y1', 'y0') if f & 0x10 else ('x1', 'x0')
            return ['int64_t w = %s %s (ACC24(%s) + %s); %s = SX56(w);' % (d, '+-'[f & 7 == 4], hi, lo, d)] + self.flags(d, 'w')
        if f == 0x22:
            return ['%s >>= 1;' % d] + self.flags(d)
        if f == 0x32:
            return ['int64_t w = (int64_t)((uint64_t)%s << 1); %s = SX56(w);' % (d, d)] + self.flags(d, 'w')
        if f == 0x33:
            return ['%s = SETA1(%s, ((uint32_t)(%s >> 24) << 1) & M24); fa = fs = A1S(%s);' % (d, d, d, d)]
        if f == 0x26:
            return ['int64_t w = ABS(%s); %s = SX56(w);' % (d, d)] + self.flags(d, 'w')
        if f == 0x36:
            return ['int64_t w = -%s; %s = SX56(w);' % (d, d)] + self.flags(d, 'w')
        raise Unknown('ALU %02X' % op)

    # ---- moves with an arithmetic instruction ----
    def parallel(self, w):
        alu = w & 0xFF
        top = w >> 20
        pre, post = [], []
        if top == 1:                                    # x:ea,D1 S2,D2 and so on
            e, addr, imm = self.ea((w >> 8) & 63, 't')
            pre += e
            y = (w >> 14) & 1
            sp = 'y' if y else 'x'
            n1 = ([6, 7, 14, 15][(w >> 16) & 3]) if y else ([4, 5, 14, 15][(w >> 18) & 3])
            if w & 0x8000:
                pre.append('uint32_t v = %s;' % ('0x%X' % addr if imm else self.mrd(sp, addr)))
                post.append(self.wr(n1, 'v'))
            else:
                pre.append('uint32_t v = %s;' % self.rd(n1))
                post.append(self.mwr(sp, addr, 'v'))
            pre.append('uint32_t v2 = %s;' % self.rd(14 + ((w >> (19 if y else 17)) & 1)))
            post.append(self.wr((4 + ((w >> 18) & 1)) if y else (6 + ((w >> 16) & 1)), 'v2'))
        elif top in (2, 3):
            if w & 0xFFFF00 == 0x200000:
                pass
            elif w & 0xFFE000 == 0x202000:              # IFcc, IFcc.U: the arithmetic if, with its flags or without
                cond = self.cc((w >> 8) & 15)
                if w & 0x1000:
                    return ['if (%s) { %s }' % (cond, ' '.join(self.alu(alu)))]
                return ['if (%s) { int64_t fa0 = fa, fs0 = fs; %s fa = fa0; fs = fs0; }' % (cond, ' '.join(self.alu(alu)))]
            elif w & 0xFFE000 == 0x204000:
                e, _, _ = self.ea((w >> 8) & 31, 't')
                pre += e
                if e and 't = ' in e[0]:
                    pre.append('(void)t;')
            elif w & 0xFC0000 == 0x200000:
                s, dd = (w >> 13) & 31, (w >> 8) & 31
                pre.append('uint32_t v = %s;' % self.rd(s))
                post.append(self.wr(dd, 'v'))
            else:
                dd, v = (w >> 16) & 31, (w >> 8) & 0xFF
                if dd in (4, 5, 6, 7, 14, 15):
                    v <<= 16
                post.append(self.wr(dd, '0x%X' % v))
        elif 4 <= top <= 7 and (w & 0xF40000) == 0x400000:    # l:
            e, addr, _ = self.ea((w >> 8) & 63, 't') if w & 0x4000 else ([], (w >> 8) & 63, False)
            pre += e
            n = ((w >> 16) & 3) | ((w >> 17) & 4)
            hi, lo = {0: (12, 8), 1: (13, 9), 2: (5, 4), 3: (7, 6)}.get(n, (None, None))
            if w & 0x8000:
                pre.append('uint32_t v = %s, v2 = %s;' % (self.mrd('x', addr), self.mrd('y', addr)))
                if hi is not None:
                    post += [self.wr(hi, 'v'), self.wr(lo, 'v2')]
                elif n in (4, 5):
                    post.append('%s = ACC24(v) + v2;' % 'ab'[n - 4])
                else:
                    raise Unknown('l: ab')
            else:
                if hi is None:
                    raise Unknown('l: from a limited accumulator')
                pre.append('uint32_t v = %s, v2 = %s;' % (self.rd(hi), self.rd(lo)))
                post += [self.mwr('x', addr, 'v'), self.mwr('y', addr, 'v2')]
        elif 4 <= top <= 7:
            e, addr, imm = self.ea((w >> 8) & 63, 't') if w & 0x4000 else ([], (w >> 8) & 63, False)
            pre += e
            sp = 'xy'[(w >> 19) & 1]
            n = ((w >> 16) & 7) | ((w >> 17) & 0x18)
            if w & 0x8000:
                pre.append('uint32_t v = %s;' % ('0x%X' % addr if imm else self.mrd(sp, addr)))
                post.append(self.wr(n, 'v'))
            else:
                pre.append('uint32_t v = %s;' % self.rd(n))
                post.append(self.mwr(sp, addr, 'v'))
        elif top >= 8:
            e1 = (w >> 8) & 31
            if e1 >> 3 == 0:
                e1 |= 32
            e2 = ((w >> 13) & 3) | ((w >> 17) & 0x18)
            if not e1 & 4:
                e2 |= 4
            if e2 >> 3 == 0:
                e2 |= 32
            s1, a1, _ = self.ea(e1, 't')
            s2, a2, _ = self.ea(e2, 't2')
            pre += s1 + s2
            n1 = [4, 5, 14, 15][(w >> 18) & 3]
            n2 = [6, 7, 14, 15][(w >> 16) & 3]
            if w & 0x8000:
                pre.append('uint32_t v = %s;' % self.mrd('x', a1))
                post.append(self.wr(n1, 'v'))
            else:
                pre.append('uint32_t v = %s;' % self.rd(n1))
                post.append(self.mwr('x', a1, 'v'))
            if w & 0x400000:
                pre.append('uint32_t v2 = %s;' % self.mrd('y', a2))
                post.append(self.wr(n2, 'v2'))
            else:
                pre.append('uint32_t v2 = %s;' % self.rd(n2))
                post.append(self.mwr('y', a2, 'v2'))
        else:
            raise Unknown('parallel move %X' % top)
        return pre + self.alu(alu) + post

    # ---- one instruction ----
    def cc(self, code):
        if code not in CC:
            raise Unknown('condition %d (a flag not kept)' % code)
        return CC[code]

    def decode(self, pc):
        i = self.cur = Ins(pc)
        w = self.p[pc]
        nxt = self.p[pc + 1] if pc < 4095 else 0
        try:
            if w >= 0x100000:
                i.c = self.parallel(w)
            else:
                self.special(i, w, nxt)
        except Unknown as e:
            i = Ins(pc)
            i.kind = 'unknown'
            i.why = '%06X: %s' % (w, e)
        return i

    def special(self, i, w, nxt):
        pc = i.pc
        d = 'ab'[(w >> 3) & 1]
        rel = (w & 31) + ((w & 0x3C0) >> 1)

        def imm_alu(fn, x):
            if fn == 0:
                return ['int64_t w = %s + ACC24(0x%X); %s = SX56(w);' % (d, x, d)] + self.flags(d, 'w')
            if fn == 4:
                return ['int64_t w = %s - ACC24(0x%X); %s = SX56(w);' % (d, x, d)] + self.flags(d, 'w')
            if fn == 5:
                if x & 0x800000:
                    self.notes.append('%04X: cmp with a negative immediate' % pc)
                return ['fs = %s - ((int64_t)0x%X << 24); fa = SX56(fs);' % (d, x)]
            if fn in (6, 2):
                return ['%s = SETA1(%s, ((uint32_t)(%s >> 24) & M24) %s 0x%X);' % (d, d, d, '&' if fn == 6 else '|', x),
                        'fa = fs = A1S(%s);' % d]
            raise Unknown('immediate ALU %d' % fn)

        if w == 0:
            return
        if w == 0x00000C:
            i.kind = 'rts'
            i.cyc = 4
        elif w & 0xFFC0F0 == 0x014080 or w & 0xFFC0F0 == 0x0140C0 and (w >> 8) & 63 == 0:
            fn = w & 7
            if w & 0x40:
                i.len = 2
                i.c = imm_alu(fn, nxt)
            else:
                i.c = imm_alu(fn, (w >> 8) & 63)
        elif w & 0xFF00FC == 0x0000B8 or w & 0xFF00FC == 0x0000F8:          # andi, ori
            orr = w & 0x40
            if w not in (0x0008F8, 0x00F7B8):
                raise Unknown('andi/ori other than S1')
            i.c = ['sr |= 0x800;' if orr else 'sr &= ~0x800u;']
            i.sm = 'set' if orr else 'clear'
        elif w & 0xFFFF00 == 0x0C1D00 or w & 0xFFFF00 == 0x0C1C00:          # asl, asr #n,S,D
            s, dd, n = 'ab'[(w >> 7) & 1], 'ab'[w & 1], (w >> 1) & 63
            if not 1 <= n <= 24 or w & 0x40 and n > 31:
                raise Unknown('shift by %d' % n)
            if w & 0x100:
                i.c = ['int neg = %s < 0; %s = SX56((int64_t)((uint64_t)%s << %d));' % (s, dd, s, n),
                       'fa = %s; fs = (%s < 0) != neg ? ~%s : %s;' % (dd, dd, dd, dd)]
            else:
                i.c = ['%s = %s >> %d;' % (dd, s, n)] + self.flags(dd)
        elif w & 0xFFFFC0 == 0x0C1E80:                                      # lsl #n,D
            dd, n = 'ab'[w & 1], (w >> 1) & 31
            i.c = ['%s = SETA1(%s, ((uint32_t)(%s >> 24) << %d) & M24); fa = fs = A1S(%s);' % (dd, dd, dd, n, dd)]
        elif w & 0xFFFFF0 == 0x0D1040:                                      # bcc long
            i.kind, i.len, i.target, i.cond = 'bcc', 2, (pc + nxt) & M24, self.cc(w & 15)
        elif w & 0xFF0C20 == 0x050400:                                      # bcc short
            i.kind, i.target, i.cond = 'bcc', (pc + sext(9, rel)) & M24, self.cc((w >> 12) & 15)
        elif w == 0x0D10C0:
            i.kind, i.len, i.target = 'bra', 2, (pc + nxt) & M24
        elif w & 0xFFFC20 == 0x050C00:
            i.kind, i.target = 'bra', (pc + sext(9, rel)) & M24
        elif w == 0x0D1080:
            i.kind, i.len, i.target, i.cyc = 'bsr', 2, (pc + nxt) & M24, 6
        elif w & 0xFFFC20 == 0x050800:
            i.kind, i.target, i.cyc = 'bsr', (pc + sext(9, rel)) & M24, 4
        elif w == 0x0BF080:                                                 # jsr abs
            i.kind, i.len, i.target, i.cyc = 'bsr', 2, nxt, 6
        elif w & 0xFFF8FF == 0x0BE080:                                      # jsr (Rn): the interpreter goes on
            i.kind, i.target, i.cyc = 'bsr', None, 4
            i.cond = 'r%d' % ((w >> 8) & 7)
        elif w & 0xFFF000 == 0x0D0000:
            i.kind, i.target, i.cyc = 'bsr', w & 0xFFF, 4
        elif w == 0x0AF080:                                                 # jmp abs
            i.kind, i.len, i.target, i.cyc = 'bra', 2, nxt, 6
        elif w & 0xFFF000 == 0x0C0000:
            i.kind, i.target, i.cyc = 'bra', w & 0xFFF, 4
        elif w & 0xFFC0C0 == 0x0CC080:                                      # brclr, brset #n,reg
            i.kind, i.len, i.target, i.cyc = 'bcc', 2, (pc + nxt) & M24, 6
            i.cond = '%s(%s >> %d & 1)' % ('' if w & 0x20 else '!', self.rd((w >> 8) & 63), w & 31)
        elif w & 0xFFC0D0 in (0x0A8080, 0x0A0080):                          # jclr, jset #n,x:pp or x:aa
            i.kind, i.len, i.target, i.cyc = 'bcc', 2, nxt, 6
            a = ((w >> 8) & 63) + (0xFFFFC0 if w & 0x8000 else 0)
            i.cond = '%s(%s >> %d & 1)' % ('' if w & 0x20 else '!', self.mrd('x', a), w & 15)
        elif w & 0xFFC0C0 == 0x0CC000:                                      # brclr, brset #n,x:pp
            i.kind, i.len, i.target, i.cyc = 'bcc', 2, (pc + nxt) & M24, 6
            i.cond = '%s(%s >> %d & 1)' % ('' if w & 0x20 else '!', self.mrd('x', 0xFFFFC0 + ((w >> 8) & 63)), w & 31)
        elif w & 0xFFFFC3 == 0x0141C0:                                      # mpyi #xxxx,S,D
            s = SRC[(w >> 4) & 3]
            i.len = 2
            i.c = ['%s = SX56(%sMUL(0x%X, %s));' % (d, '-' if w & 4 else '', nxt, s)] + self.flags(d)
        elif w & 0xFFFFF0 == 0x0C1FF0:                                      # cmpu
            g = (w >> 1) & 7
            dd = 'ab'[w & 1]
            s = {4: 'x0', 5: 'y0', 6: 'x1', 7: 'y1'}.get(g)
            if not s:
                raise Unknown('cmpu with an accumulator')
            i.c = ['fa = fs = SX56(%s - ACC24(%s));' % (dd, s)]
        elif w & 0xFF00F0 in (0x060080, 0x060090):                          # do, dor #n
            i.kind, i.len, i.cyc = 'do', 2, 6
            i.target = ((nxt if not w & 0x10 else pc + nxt) & 0xFFFF) + 1
            i.count = '%du' % (((w >> 8) & 0xFF) + ((w & 15) << 8))
        elif w & 0xFFC0EF == 0x06C000:                                      # do, dor reg
            i.kind, i.len, i.cyc = 'do', 2, 6
            i.target = ((nxt if not w & 0x10 else pc + nxt) & 0xFFFF) + 1
            i.count = '(%s & 0xFFFF)' % self.rd((w >> 8) & 63)
        elif w & 0xFF00F0 == 0x0600A0 or w & 0xFFC0FF == 0x06C020:          # rep #n, rep reg
            n = ((w >> 8) & 0xFF) + ((w & 15) << 8) if w & 0x80 else 0
            sub = self.decode(pc + 1)
            self.cur = i
            if sub.kind or sub.len != 1 or w & 0x80 and not n:
                raise Unknown('rep of P:%04X' % (pc + 1))
            i.kind, i.len, i.cyc = 'rep', 2, 4 + sub.cyc * n
            i.count = '%du' % n if n else 'REPN(%s)' % self.rd((w >> 8) & 63)
            i.c, i.acc = sub.c, sub.acc
        elif w & 0xFFC000 == 0x040000:                                      # lua (Rn + aa),D
            aa = ((w >> 4) & 15) + (((w >> 11) & 7) << 4)
            i.cyc = 4
            self.written.add((0x18 if w & 8 else 0x10) + (w & 7))
            i.c = ['%s%d = (r%d + (uint32_t)%d) & M24;' % ('n' if w & 8 else 'r', w & 7, (w >> 8) & 7, sext(7, aa))]
        elif w & 0xFFC0C0 == 0x0AC040:                                      # bclr, bset #n,reg
            n, bit = (w >> 8) & 63, w & 31
            if n == 0x39:
                if bit < 16:
                    raise Unknown('bit %d of sr' % bit)
                i.cyc = 4                                                   # beyond the 16 bits the interpreter keeps
            else:
                i.cyc = 4
                i.c = [self.wr(n, '(%s %s 0x%Xu) & M24' % (self.rd(n), '|' if w & 0x20 else '& ~', 1 << bit))]
        elif w & 0xFFC0E0 == 0x0BC040:                                      # bchg #n,reg
            n, bit = (w >> 8) & 63, w & 31
            i.cyc = 4
            i.c = [self.wr(n, '(%s ^ 0x%Xu) & M24' % (self.rd(n), 1 << bit))]
        elif w & 0xFFF880 == 0x0A7080:                                      # move x:(Rn + xxxx)
            self.long_move(i, w, nxt)
        elif w & 0xFE0080 == 0x020080:                                      # move x/y:(Rn + xxx)
            off = sext(7, (((w >> 11) & 63) << 1) + ((w >> 6) & 1))
            sp, n = 'xy'[(w >> 5) & 1], w & 15
            addr = Addr('((r%d + (uint32_t)%d) & M24)' % ((w >> 8) & 7, off), (w >> 8) & 7, off)
            if w & 0x10:
                i.c = [self.wr(n, self.mrd(sp, addr))]
            else:
                i.c = [self.mwr(sp, addr, self.rd(n))]
        elif w & 0xFF0F87 == 0x020000:                                      # tcc S1,D1
            src, dd = (w >> 4) & 7, 'ab'[(w >> 3) & 1]
            o = 'ba'[(w >> 3) & 1]
            s = {0: o, 4: 'ACC24(x0)', 5: 'ACC24(y0)', 6: 'ACC24(x1)', 7: 'ACC24(y1)'}.get(src)
            if s is None:
                raise Unknown('tcc')
            i.c = ['if (%s) %s = %s;' % (self.cc((w >> 12) & 15), dd, s)]
        elif w & 0xFF40E0 == 0x0440A0:                                      # movec R1,R2
            self.movec_reg(i, w)
        elif w & 0xFFFFE0 == 0x05F420:                                      # movec #xxxx,M
            if w & 0x1F >= 8 or nxt & 0xFFFF != 0xFFFF:
                raise Unknown('movec other than linear addressing')
            i.len, i.cyc = 2, 4
        elif w & 0xFF00E0 == 0x0500A0:
            raise Unknown('movec #xx')
        elif w & 0xFF40C0 == 0x074080:                                      # movem p:ea
            e, addr, _ = self.ea((w >> 8) & 63, 't')
            n = w & 63
            i.cyc += 4
            if w & 0x8000:
                i.c = e + [self.wr(n, self.mrd('p', addr))]
            else:
                i.c = ['uint32_t v = %s;' % self.rd(n)] + e
                if isinstance(addr, int):
                    addr = '0x%Xu' % addr
                i.c.append(self.mwr('p', addr, 'v'))
        elif w & 0xFE4080 == 0x084080:                                      # movep x/y:ea,x/y:pp
            if w & 0x10000:
                raise Unknown('movep y:pp')
            per = 0xFFFFC0 + (w & 63)
            e, addr, imm = self.ea((w >> 8) & 63, 't')
            sp = 'xy'[(w >> 6) & 1]
            i.cyc += 2
            if w & 0x8000:
                i.c = e + [self.mwr('x', per, '0x%X' % addr if imm else self.mrd(sp, addr))]
            else:
                i.c = e + [self.mwr(sp, addr, self.mrd('x', per))]
        elif w & 0xFE40C0 == 0x084000:                                      # movep reg,x:pp
            if w & 0x10000:
                raise Unknown('movep y:pp')
            per, n = 0xFFFFC0 + (w & 63), (w >> 8) & 63
            i.cyc = 4
            if w & 0x8000:
                i.c = [self.mwr('x', per, self.rd(n))]
            else:
                i.c = [self.wr(n, self.mrd('x', per))]
        else:
            raise Unknown('instruction')

    def long_move(self, i, w, nxt):
        n = w & 63
        i.len = 2
        addr = Addr('((r%d + 0x%Xu) & M24)' % ((w >> 8) & 7, nxt), (w >> 8) & 7, sext(24, nxt))
        if w & 0x40:
            i.c = [self.wr(n, self.mrd('x', addr))]
        else:
            i.c = [self.mwr('x', addr, self.rd(n))]

    def movec_reg(self, i, w):
        n2, n1 = (w >> 8) & 63, w & 63
        pc = i.pc
        if n1 & 0x38 == 0x20:                                               # M registers: all linear (checked on entry)
            if w & 0x8000 and n2 & 0x38 == 0x20 or not w & 0x8000 and n2 & 0x38 == 0x20:
                return
            raise Unknown('movec with M')
        if n1 == 0x39 and not w & 0x8000 and n2 in REG:
            i.c = ['%s = (sr & 0xFF00) | (sr & 0x71) | NZV();' % REG[n2]]
            return
        if n1 == 0x39 and w & 0x8000 and n2 in REG:
            # only as the end of "movec sr,D; bset or bclr #16 and up,D;
            # movec D,sr": the bits the interpreter keeps come back as they were
            a, b = self.p[pc - 2], self.p[pc - 1]
            if a == (w & ~0x8000) and b & 0xFFC0C0 == 0x0AC040 and (b >> 8) & 63 == n2 and b & 31 >= 16:
                return
        raise Unknown('movec')

    # ---- the whole program ----
    def walk(self, starts):
        todo = list(starts)
        while todo:
            pc = todo.pop()
            if pc in self.ins or pc >= 4096:
                continue
            i = self.ins[pc] = self.decode(pc)
            n = pc + i.len
            if i.kind == 'unknown':
                continue
            if i.kind in ('bra', 'bcc', 'bsr') and i.target is not None:
                todo.append(i.target)
            if i.kind not in ('bra', 'rts'):
                todo.append(n)
            if i.kind == 'do':
                todo.append(i.target)
        # instructions that overlap another (data, or a rep's second half)
        for pc in list(self.ins):
            if pc in self.ins and self.ins[pc].len == 2 and pc + 1 in self.ins and self.ins[pc].kind != 'rep':
                self.notes.append('%04X: overlaps' % pc)

    def succ(self, i):
        n = i.pc + i.len
        if i.kind == 'unknown' or i.kind == 'rts':
            return []
        if i.kind == 'bra':
            return [i.target]
        if i.kind == 'bcc':
            return [n, i.target]
        if i.kind == 'bsr':
            return [n if i.target is None else i.target]
        return [n]

    def scaling(self, starts):
        """Which scaling modes an instruction can run under: bit 0 none, bit 1
        S1. (The end of a DO loop clears it, as the interpreter has it.)"""
        rets = [i.pc + i.len for i in self.ins.values() if i.kind == 'bsr']
        st = {}
        todo = [(s, 1) for s in starts]
        rts = 0
        while todo:
            pc, m = todo.pop()
            if pc not in self.ins or st.get(pc, 0) | m == st.get(pc, 0):
                continue
            st[pc] = m = st.get(pc, 0) | m
            i = self.ins[pc]
            if i.sm:
                m = 2 if i.sm == 'set' else 1
            for s in self.succ(i):
                todo.append((s, m))
                if s in self.ends:
                    todo.append((s, 1))
            if i.kind == 'rts' and rts | m != rts:
                rts |= m
                todo += [(r, rts) for r in rets]
        self.sm = st

    def simple_loop(self, i):
        """A DO whose body is entered at its top and left at its end: then it
        needs no stack. Its instructions, or None."""
        s, e = i.pc + i.len, i.target
        body, pc = [], s
        while pc < e:
            j = self.ins.get(pc)
            if j is None or j.kind in ('bsr', 'rts', 'periph', 'unknown'):
                return None
            if j.kind in ('bra', 'bcc') and not s <= j.target <= e:
                return None
            if j.kind == 'do' and j.pc not in self.loops:
                return None
            if j.kind == 'bra' and j.target <= pc or j.kind == 'bcc' and j.target <= pc:
                return None
            body.append(j)
            pc += j.len
        if pc != e:
            return None
        inside = {j.pc for j in body}
        for j in self.ins.values():
            if j.pc in inside:
                continue
            if j.kind in ('bra', 'bcc', 'bsr') and j.target is not None and j.target in inside:
                return None
            if j is not i and j.kind == 'do' and (j.target in inside and j.target != s or j.pc + j.len in inside):
                return None
            if j.kind == 'bsr' and j.pc + j.len in inside:
                return None
        return body

    def build(self):
        starts = [0, 0x29]
        self.walk(starts)
        dos = [i for i in self.ins.values() if i.kind == 'do']
        self.ends = {}
        for i in dos:
            self.ends.setdefault(i.target, []).append(i)
        self.scaling(starts)
        self.loops = {}
        for i in sorted(dos, key=lambda i: i.target - i.pc):
            b = self.simple_loop(i)
            if b is not None:
                self.loops[i.pc] = b
        inner = set()
        for b in self.loops.values():
            inner |= {j.pc for j in b}
        self.inner = inner
        # real loop ends, and entries
        self.ends = {}
        for i in dos:
            if i.pc not in self.loops:
                self.ends.setdefault(i.target, []).append(i)
        lab = set(starts)
        for i in self.ins.values():
            if i.pc in inner:
                continue
            n = i.pc + i.len
            if i.kind in ('bra', 'bcc', 'bsr') and i.target is not None:
                lab.add(i.target)
            if i.kind in ('bsr', 'periph', 'bcc', 'do', 'unknown', 'rts', 'bra'):
                lab.add(n)
            if i.kind == 'do':
                lab.add(i.target)
        self.labels = {p for p in lab if p in self.ins and p not in inner and self.ins[p].kind != 'unknown'}

        # An rts goes back behind a call of the routine it ends: with few of
        # those it tests for each, which the compiler sees through (and the
        # console predicts) better than a jump through a table.
        self.rets = {}
        calls = {}
        for i in self.ins.values():
            if i.kind == 'bsr' and i.target is not None:
                calls.setdefault(i.target, []).append(i.pc + i.len)
        for t, back in calls.items():
            seen, todo = set(), [t]
            while todo:
                pc = todo.pop()
                i = self.ins.get(pc)
                if i is None or pc in seen:
                    continue
                seen.add(pc)
                if i.kind == 'rts':
                    self.rets.setdefault(pc, set()).update(back)
                elif i.kind == 'bsr':
                    todo.append(i.pc + i.len)
                else:
                    todo += self.succ(i)

    def goto(self, pc):
        if pc in self.labels:
            return 'goto %s_%04X;' % ('C' if pc in self.ends else 'L', pc)
        return '{ pc = 0x%X; goto out; }' % pc

    def stmts(self, i):
        sm = self.sm.get(i.pc, 1)
        mode = {1: '0', 2: '2'}.get(sm, '(sr >> 10 & 3)')
        out = []
        for s in i.c:
            out.append(s.replace('LIM(', 'LIM(%s, ' % mode).replace('RND(', 'RND(%s, ' % mode))
        return out

    def ranges(self, i):
        """The address registers of a loop whose every address is known from
        where they start, how far a turn moves them and how many turns there
        are: {(space, register): (C lowest, C highest)}, for the C variable k."""
        body = self.loops[i.pc]
        if any(j.kind == 'do' for j in body):
            return {}
        self.reads, self.mods, self.written = [], [], set()
        for j in body:
            self.decode(j.pc)
        out = {}
        for sp, r, _, _ in self.reads:
            if 0x10 + r in self.written:
                continue
            offs = [o for _, r2, o, _ in self.reads if r2 == r]
            mods = [m for r2, m, _ in self.mods if r2 == r]
            if ('n' in offs or '+n' in mods or '-n' in mods) and 0x18 + r in self.written:
                continue
            nn = '(int16_t)n%d' % r
            up = ['k'] * mods.count('+1') + ['k * XMAX(%s, 0)' % nn] * mods.count('+n') + ['k * XMAX(-%s, 0)' % nn] * mods.count('-n')
            dn = ['k'] * mods.count('-1') + ['k * XMAX(-%s, 0)' % nn] * mods.count('+n') + ['k * XMAX(%s, 0)' % nn] * mods.count('-n')
            if 'n' in offs:
                up.append('XMAX(%s, 0)' % nn)
                dn.append('XMAX(-%s, 0)' % nn)
            num = [o for o in offs if o != 'n'] or [0]
            lo = '(int64_t)r%d' % r + ''.join(' - ' + x for x in dn) + (' + %d' % min(num + [0]) if min(num) < 0 else '')
            hi = '(int64_t)r%d' % r + ''.join(' + ' + x for x in up) + (' + %d' % max(num + [0]) if max(num) > 0 else '')
            # the last step comes after the last access: it goes nowhere
            at = [p for r2, _, p in self.mods if r2 == r]
            if at and None not in at and set(offs) == {0} and max(p for _, r2, _, p in self.reads if r2 == r) <= max(at) \
               and len(set(mods)) == 1 and mods[0][1] == '1':
                lo += ' + 1' if mods[0] == '-1' else ''
                hi += ' - 1' if mods[0] == '+1' else ''
            out[(sp, r)] = (lo, hi)
        return out

    def emit_outer(self, i, out, ind):
        """A loop that is in no other: a C function of its own, handed the
        DSP registers it uses and handing back those it changes. (In one
        function with everything else, some 50,000 instructions, the compiler
        stops giving loops registers: GCC's lra_simple_p.)"""
        pad = '    ' * ind
        body = []
        self.emit_loop(i, body, 1)
        text = re.sub(r'/\*.*?\*/', '', '\n'.join(body))
        reg = r'(?:[ab]|f[as]|[xy][01]|[rn][0-7]|sr|cyc)'
        used = set(re.findall(r'\b%s\b' % reg, text))
        wrote = set(re.findall(r'\b(%s) (?:[-+|&]|>>)?=(?!=)' % reg, text))
        wide = [v for v in ('a', 'b', 'fa', 'fs') if v in used]
        rest = sorted(used - set(wide))
        name = 'loop_%s_%04X' % (self.name, i.pc)
        f = self.funcs
        f.append('static __attribute__((noinline)) void %s(dsp_core_t *core, uint32_t *const win, xlat_loop_t *q)' % name)
        f.append('{')
        for ty, vs in (('int64_t', wide), ('uint32_t', rest)):
            if vs:
                f.append('    %s %s;' % (ty, ', '.join('%s = q->%s' % (v, v) for v in vs)))
        f += body
        f.append('    ' + ' '.join('q->%s = %s;' % (v, v) for v in wide + rest if v in wrote))
        f += ['    (void)core;', '}', '']
        out.append('%s{ xlat_loop_t q; %s' % (pad, ' '.join('q.%s = %s;' % (v, v) for v in wide + rest)))
        out.append('%s  %s(core, win, &q);' % (pad, name))
        out.append('%s  %s }' % (pad, ' '.join('%s = q.%s;' % (v, v) for v in wide + rest if v in wrote)))

    def emit_loop(self, i, out, ind):
        pad = '    ' * ind
        rng = self.ranges(i)
        if not rng:
            self.emit_body(i, out, ind)
            return
        out.append('%s{ const int64_t k = %s ? %s : 0x10000;' % (pad, i.count, i.count))
        for (sp, r), (lo, hi) in sorted(rng.items()):
            out.append('%s  uint32_t *const p%s%d = xlat_%sbase(win, %s, %s);' % (pad, sp, r, sp, lo, hi))
        out.append('%s  if (LIKELY(%s)) {' % (pad, ' && '.join('p%s%d' % x for x in sorted(rng))))
        self.fast = set(rng)
        self.emit_body(i, out, ind + 1)
        self.fast = set()
        out.append('%s  } else {' % pad)
        self.emit_body(i, out, ind + 1)
        out.append('%s  } }' % pad)

    def emit_body(self, i, out, ind):
        body = self.loops[i.pc]
        e = i.target
        self.nlab += 1
        jumps = any(j.kind in ('bra', 'bcc') for j in body) or any(j.kind == 'do' for j in body)
        pad = '    ' * ind
        out.append('%s{ uint32_t k%d = %s; if (!k%d) k%d = 0x10000;' % (pad, ind, i.count, ind, ind))
        if not jumps:
            out.append('%s  cyc += k%d * %du;' % (pad, ind, sum(j.cyc for j in body)))
        out.append('%s  do {' % pad)
        targets = {j.target for j in body if j.kind in ('bra', 'bcc')}
        tag = self.nlab
        skip = 0
        for j in body:
            if j.pc < skip:
                continue
            if j.pc in targets:
                out.append('%s    M%d_%04X: ;' % (pad, tag, j.pc))
            if jumps:
                out.append('%s    cyc += %d;' % (pad, j.cyc))
            if j.kind == 'do':
                self.emit_loop(j, out, ind + 1)
                skip = j.target
            else:
                if self.fast:
                    k, j = j, self.decode(j.pc)     # with the ranges checked
                    assert j.kind == k.kind
                self.emit_ins(j, out, ind + 1, tag)
        if e in targets:
            out.append('%s    M%d_%04X: ;' % (pad, tag, e))
        out.append('%s  } while (--k%d);' % (pad, ind))
        out.append('%s  sr &= 0x80FF; }' % pad)

    def emit_ins(self, i, out, ind, inloop):
        pad = '    ' * ind
        n = i.pc + i.len
        go = (lambda t: 'goto M%d_%04X;' % (inloop, t)) if inloop else self.goto
        st = self.stmts(i)
        sm = {1: '0', 2: '2'}.get(self.sm.get(i.pc, 1), '(sr >> 10 & 3)')
        cond = (i.cond or '').replace('LIM(', 'LIM(%s, ' % sm)
        count = (i.count or '').replace('LIM(', 'LIM(%s, ' % sm)
        cm = '  /* %04X: %06X */' % (i.pc, self.p[i.pc])
        if i.kind == 'rep':
            out.append('%sfor (uint32_t k = %s; k; k--) { %s }%s' % (pad, count, ' '.join(st), cm))
        elif i.kind == 'unknown':
            out.append('%spc = 0x%X; cyc -= %d; goto out;%s left to the interpreter: %s' % (pad, i.pc, i.cyc, cm[:-3], i.why + ' */'))
        elif i.kind == 'rts':
            out.append('%sif (!(sp & 15)) { pc = 0x%X; goto out; }%s' % (pad, i.pc, cm))
            out.append('%spc = st[0][sp & 15]; sp--;' % pad)
            back = sorted(p for p in self.rets.get(i.pc, ()) if p in self.labels)
            if len(back) <= 4:
                for p in back:
                    out.append('%sif (pc == 0x%X) %s' % (pad, p, self.goto(p)))
            out.append('%sgoto back;' % pad)
        elif i.kind == 'bra':
            back = i.target <= i.pc and not inloop
            if back:
                out.append('%sif (cyc >= max) { pc = 0x%X; goto out; }' % (pad, i.target))
            out.append('%s%s%s' % (pad, go(i.target), cm))
        elif i.kind == 'bcc':
            t = go(i.target)
            if i.target <= i.pc and not inloop:
                t = '{ if (cyc >= max) { pc = 0x%X; goto out; } %s }' % (i.target, t)
            out.append('%sif (%s) %s%s' % (pad, cond, t, cm))
        elif i.kind == 'bsr':
            out.append('%sif ((sp & 15) == 15) { pc = 0x%X; goto out; }%s' % (pad, i.pc, cm))
            out.append('%ssp++; st[0][sp & 15] = 0x%X; st[1][sp & 15] = sr & 0xFF00; %s' % (pad, n,
                       '{ pc = %s; goto out; }' % i.cond if i.target is None else self.goto(i.target)))
        elif i.kind == 'do':
            if i.pc in self.loops:
                out.append('%s/* %04X: %06X */' % (pad, i.pc, self.p[i.pc]))
                self.emit_outer(i, out, ind)
            else:
                out.append('%sif ((sp & 15) >= 13) { pc = 0x%X; goto out; }%s' % (pad, i.pc, cm))
                out.append('%s{ uint32_t k = %s; st[0][sp + 1] = la; st[1][sp + 1] = lc; st[0][sp + 2] = 0x%X; st[1][sp + 2] = sr & 0xFF00; sp += 2;' % (pad, count, n))
                out.append('%s  la = 0x%X; sr |= 0x8000; lc = k; }' % (pad, i.target - 1))
        else:
            if st:
                out.append('%s{ %s }%s' % (pad, ' '.join(st), cm))
            if TRACE:
                out.append('%sxlat_trace(0x%X, a, b, x0, x1, y0, y1, r0, r1, r4, r5);' % (pad, i.pc))
            if i.kind == 'periph':
                out.append('%sif (core->is_idle || core->p_changed) { pc = 0x%X; goto out; }' % (pad, n))

    def emit(self):
        out = []
        order = [p for p in sorted(self.ins) if p not in self.inner]
        name = self.name
        # words it was made from
        words = set()
        for i in self.ins.values():
            for k in range(i.len):
                words.add(i.pc + k)
        words = sorted(w for w in words if self.ins.get(w) is None or self.ins[w].kind != 'unknown')
        ranges = []
        for w in words:
            if ranges and ranges[-1][1] == w:
                ranges[-1][1] = w + 1
            else:
                ranges.append([w, w + 1])
        out.append('static const dsp_xlat_word_t words_%s[] = {' % name)
        line = ''
        for w in words:
            line += '{0x%03X,0x%06X},' % (w, self.p[w])
            if len(line) > 90:
                out.append('    ' + line)
                line = ''
        out += ['    ' + line, '};', '']
        out.append('static int run_%s(dsp_core_t *core, uint32_t max)' % name)
        out.append('{')
        rets = sorted(p for p in self.labels if any(i.kind == 'bsr' and i.pc + i.len == p for i in self.ins.values()))
        out.append('    XLAT_ENTER;')
        out.append('    switch (pc) {')
        for p in sorted(self.labels):
            out.append('    case 0x%X: goto L_%04X;' % (p, p))
        out.append('    default: return 0;')
        out.append('    }')
        prev_next = None
        pos = 0
        while pos < len(order):
            # a block: from order[pos] to the next label, or a jump
            p = order[pos]
            if prev_next is not None and prev_next != p:
                out.append('    pc = 0x%X; goto out;' % prev_next if prev_next not in self.labels else '    ' + self.goto(prev_next))
            if p in self.ends:
                out.append('C_%04X:' % p)
                out.append('    if ((sr & 0x8000) && la == 0x%X) {' % (p - 1))
                out.append('        lc = (lc - 1) & 0xFFFF;')
                dd = self.ends[p]
                if len(dd) == 1:
                    out.append('        if (lc) %s' % self.goto(dd[0].pc + dd[0].len).replace('C_', 'L_'))
                else:
                    out.append('        if (lc) { pc = st[0][sp & 15]; goto out; }')
                out.append('        sr = (sr & 0x7F) | (st[1][sp & 15] & 0x8000); sp--;')
                out.append('        la = st[0][sp & 15]; lc = st[1][sp & 15]; sp--;')
                out.append('    }')
            if p in self.labels:
                out.append('L_%04X: ;' % p)
            blk = [p]
            k = pos
            while True:
                i = self.ins[order[k]]
                if i.kind in ('bra', 'bcc', 'bsr', 'rts', 'unknown', 'periph'):
                    break
                n = i.pc + i.len if i.pc not in self.loops else i.target
                if k + 1 >= len(order) or order[k + 1] != n or n in self.labels:
                    break
                k += 1
                blk.append(order[k])
            out.append('    cyc += %d;' % sum(self.ins[q].cyc for q in blk))
            for q in blk:
                self.emit_ins(self.ins[q], out, 1, 0)
            last = self.ins[blk[-1]]
            if last.kind in ('bra', 'rts', 'unknown', 'bsr'):
                prev_next = None
            else:
                prev_next = last.target if last.pc in self.loops else last.pc + last.len
                if last.kind == 'do' and last.pc not in self.loops:
                    prev_next = last.pc + last.len
            pos = k + 1
        if prev_next is not None:
            out.append('    pc = 0x%X; goto out;' % prev_next)
        out.append('back:')                # an rts
        out.append('    switch (pc) {')
        for p in rets:
            out.append('    case 0x%X: %s' % (p, self.goto(p)))
        out.append('    default: goto out;')
        out.append('    }')
        out.append('out:')
        out.append('    XLAT_LEAVE;')
        out.append('    return 1;')
        out.append('}')
        return out


TRACE = '--trace' in sys.argv     # each instruction's outcome, for replay.c


def main():
    sys.argv = [x for x in sys.argv if x != '--trace']
    out = ['/* Generated by tools/dsp/dsp_translate.py from the title\'s own DSP programs:',
           ' * code of the game. Never in git, never in a release. */',
           '#include "dsp_xlat_gen.h"', '']
    names = []
    for k, path in enumerate(sys.argv[2:]):
        raw = open(path, 'rb').read(16384)
        words = [x & M24 for x in struct.unpack('<4096I', raw)]
        base = path.rsplit('/', 1)[-1]
        gp = base.startswith('gp')
        p = Prog('%s%d' % ('gp' if gp else 'ep', k), words)
        p.build()
        main_ = p.emit()
        out += p.funcs + main_ + ['']
        names.append((p.name, gp))
        unk = [i for i in p.ins.values() if i.kind == 'unknown']
        print('%s: %d instructions, %d entries, %d plain loops, %d with a stack, %d left to the interpreter' %
              (base, len(p.ins), len(p.labels), len(p.loops), len([1 for v in p.ends.values() for _ in v]), len(unk)))
        for i in unk:
            print('   %04X %s' % (i.pc, i.why))
        for n in p.notes:
            print('   note', n)
    out.append('const dsp_xlat_t dsp_xlats[] = {')
    for n, gp in names:
        out.append('    { "%s", %d, words_%s, sizeof words_%s / sizeof words_%s[0], run_%s },' % (n, gp, n, n, n, n))
    out += ['    { 0 }', '};', '']
    open(sys.argv[1], 'w').write('\n'.join(out))


main()
