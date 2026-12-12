/*
 * What the translated DSP programs are written in (dsp_xlat.h).
 *
 * The arithmetic is the interpreter's (dsp_emu.c.inc, xemu's, after Hatari's
 * DSP M56001 emulation) in 64-bit numbers:
 *
 * Copyright (c) 2003-2008 ARAnyM developer team
 * Copyright (c) 2008 Thomas Huth
 * Copyright (c) 2015 espes
 * Copyright (c) 2020-2025 Matt Borgerson
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */
#ifndef DSP_XLAT_GEN_H
#define DSP_XLAT_GEN_H

#include "dsp_compat.h"
#include "dsp_xlat.h"

#define M24 0xFFFFFFu
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

/* An accumulator is a 56-bit number, sign-extended to 64. */
#define SX56(v)     ((int64_t)((uint64_t)(v) << 8) >> 8)
#define ACC24(v)    ((int64_t)((uint64_t)(v) << 40) >> 16)      /* 24 bits into A1, extended */
#define A1S(v)      ((int64_t)((uint64_t)(v) << 16) >> 40)      /* A1 alone, as a number */
#define SETA0(d, v) (((d) & ~(int64_t)M24) | (int64_t)(v))
#define SETA1(d, v) (((d) & ~((int64_t)M24 << 24)) | ((int64_t)(v) << 24))
#define SETA2(d, v) SX56(((int64_t)(v) << 48) | ((d) & 0xFFFFFFFFFFFFLL))
#define ABS(v)      ((v) < 0 ? -(v) : (v))
#define SX24(v)     ((int32_t)((uint32_t)(v) << 8) >> 8)
#define MUL(x, y)   ((int64_t)SX24(x) * SX24(y) * 2)
#define REPN(v)     (((v) & 0xFFFF) ? ((v) & 0xFFFF) : 0x10000u)

/* An accumulator read as 24 bits, limited. mode: the scaling (SR's S1 S0). */
static inline __attribute__((always_inline)) uint32_t xlat_lim(int mode, int64_t a)
{
    int64_t h = mode == 2 ? a >> 23 : a >> 24;
    if (mode == 1) {
        /* scaling down: as the interpreter has it */
        uint32_t v = ((uint32_t)(a >> 25)) & M24, a2 = (uint32_t)(a >> 48) & 0xFF;
        if ((a2 == 0 && v <= 0x7FFFFF) || (a2 == 0xFF && v >= 0x800000))
            return v;
        return a < 0 ? 0x800000 : 0x7FFFFF;
    }
    if (UNLIKELY(h != SX24((uint32_t)h)))
        return a < 0 ? 0x800000 : 0x7FFFFF;
    return (uint32_t)h & M24;
}
#define LIM(mode, a) xlat_lim(mode, a)

static inline __attribute__((always_inline)) int64_t xlat_rnd(int mode, int64_t a)
{
    if (LIKELY(mode == 0)) {
        a += 1 << 23;
        if (UNLIKELY(!(a & M24)))
            a &= ~(int64_t)0x1000000;
        return SX56(a & ~(int64_t)M24);
    }
    if (mode & 1) {
        a += 1 << 24;
        if (!(a & 0x1FFFFFF))
            a &= ~((int64_t)3 << 24);
        return SX56(a & ~(int64_t)0x1FFFFFF);
    }
    a += 1 << 22;
    if (!(a & 0x7FFFFF))
        a &= ~(int64_t)M24;
    return SX56(a & ~(int64_t)0x7FFFFF);
}
#define RND(mode, a) xlat_rnd(mode, a)

/* ---- memory: the DSP's window (dsp_init) ---- */

static __attribute__((noinline, unused)) uint32_t xlat_rd(dsp_core_t *core, int space, uint32_t addr)
{
    return dsp56k_read_memory(core, space, addr & M24);
}
static __attribute__((noinline, unused)) void xlat_wr(dsp_core_t *core, int space, uint32_t addr, uint32_t v)
{
    dsp56k_write_memory(core, space, addr & M24, v & M24);
}
/* X: 0xC00-0xFFF is the mixbuf again; X's and the mixbuf's own addresses are
 * their places in the window. */
#define XFAST(a) LIKELY((a) < 0x1800 && (a) - 0xC00 >= 0x800)
#define XRD(addr) ({ uint32_t a_ = (addr); XFAST(a_) ? win[a_] & M24 : xlat_rd(core, DSP_SPACE_X, a_); })
#define XWR(addr, v) do { uint32_t a_ = (addr), v_ = (v); \
        if (XFAST(a_)) win[a_] = v_; else xlat_wr(core, DSP_SPACE_X, a_, v_); } while (0)
#define YRD(addr) ({ uint32_t a_ = (addr); LIKELY(a_ < 0x800) ? win[0x1800 + a_] & M24 : xlat_rd(core, DSP_SPACE_Y, a_); })
#define YWR(addr, v) do { uint32_t a_ = (addr), v_ = (v); \
        if (LIKELY(a_ < 0x800)) win[0x1800 + a_] = v_; else xlat_wr(core, DSP_SPACE_Y, a_, v_); } while (0)
#define PRD(addr) xlat_rd(core, DSP_SPACE_P, addr)
#define PWR(addr, v) xlat_wr(core, DSP_SPACE_P, addr, v)

/* Where in the window the addresses lo to hi of a memory are, all of them or
 * NULL: what a loop asks once instead of at each access. */
#define XMAX(x, y) ((x) > (y) ? (x) : (y))
static inline uint32_t *xlat_xbase(uint32_t *win, int64_t lo, int64_t hi)
{
    if (lo >= 0 && hi < 0xC00) return win;
    if (lo >= 0x1400 && hi < 0x1800) return win;
    if (lo >= 0xC00 && hi < 0x1000) return win + 0x800;
    return NULL;
}
static inline uint32_t *xlat_ybase(uint32_t *win, int64_t lo, int64_t hi)
{
    return lo >= 0 && hi < 0x800 ? win + 0x1800 : NULL;
}

/* What a loop's function is handed and hands back: the registers it uses. */
typedef struct {
    int64_t a, b, fa, fs;
    uint32_t x0, x1, y0, y1;
    uint32_t r0, r1, r2, r3, r4, r5, r6, r7;
    uint32_t n0, n1, n2, n3, n4, n5, n6, n7;
    uint32_t sr, cyc;
} xlat_loop_t;

/* ---- the DSP's registers ---- */

#define NZV() ((fa < 0 ? 8u : 0) | (fa == 0 ? 4u : 0) | ((fs < 0) != (fa < 0) ? 2u : 0))

#define XLAT_ENTER \
    uint32_t *const win = core->xram; \
    uint32_t (*const st)[16] = core->stack; \
    uint32_t *const g = core->registers; \
    uint32_t pc = core->pc, cyc = core->cycle_count, sr = g[DSP_REG_SR], sp = g[DSP_REG_SP]; \
    const uint32_t pc0 = pc; \
    if ((sr & 0xC00) || sp > 15 || core->loop_rep || core->interrupt_state || core->interrupt_counter) \
        return 0; \
    for (int k = 0; k < 8; k++) \
        if (g[DSP_REG_M0 + k] != 0xFFFF) \
            return 0; \
    int64_t a = SX56(((int64_t)g[DSP_REG_A2] << 48) | ((int64_t)g[DSP_REG_A1] << 24) | g[DSP_REG_A0]); \
    int64_t b = SX56(((int64_t)g[DSP_REG_B2] << 48) | ((int64_t)g[DSP_REG_B1] << 24) | g[DSP_REG_B0]); \
    int64_t fa = sr & 4 ? 0 : sr & 8 ? -1 : 1; \
    int64_t fs = sr & 2 ? ~fa : fa; \
    uint32_t x0 = g[DSP_REG_X0], x1 = g[DSP_REG_X1], y0 = g[DSP_REG_Y0], y1 = g[DSP_REG_Y1]; \
    uint32_t r0 = g[DSP_REG_R0], r1 = g[DSP_REG_R1], r2 = g[DSP_REG_R2], r3 = g[DSP_REG_R3]; \
    uint32_t r4 = g[DSP_REG_R4], r5 = g[DSP_REG_R5], r6 = g[DSP_REG_R6], r7 = g[DSP_REG_R7]; \
    uint32_t n0 = g[DSP_REG_N0], n1 = g[DSP_REG_N1], n2 = g[DSP_REG_N2], n3 = g[DSP_REG_N3]; \
    uint32_t n4 = g[DSP_REG_N4], n5 = g[DSP_REG_N5], n6 = g[DSP_REG_N6], n7 = g[DSP_REG_N7]; \
    uint32_t la = g[DSP_REG_LA], lc = g[DSP_REG_LC]

#define XLAT_LEAVE \
    core->pc = pc; core->cycle_count = cyc; \
    g[DSP_REG_SR] = (sr & 0xFF71) | NZV(); g[DSP_REG_SP] = sp; \
    g[DSP_REG_SSH] = st[0][sp & 15]; g[DSP_REG_SSL] = st[1][sp & 15]; \
    g[DSP_REG_LA] = la; g[DSP_REG_LC] = lc; \
    g[DSP_REG_A0] = (uint32_t)a & M24; g[DSP_REG_A1] = (uint32_t)(a >> 24) & M24; g[DSP_REG_A2] = (uint32_t)(a >> 48) & 0xFF; \
    g[DSP_REG_B0] = (uint32_t)b & M24; g[DSP_REG_B1] = (uint32_t)(b >> 24) & M24; g[DSP_REG_B2] = (uint32_t)(b >> 48) & 0xFF; \
    g[DSP_REG_X0] = x0; g[DSP_REG_X1] = x1; g[DSP_REG_Y0] = y0; g[DSP_REG_Y1] = y1; \
    g[DSP_REG_R0] = r0; g[DSP_REG_R1] = r1; g[DSP_REG_R2] = r2; g[DSP_REG_R3] = r3; \
    g[DSP_REG_R4] = r4; g[DSP_REG_R5] = r5; g[DSP_REG_R6] = r6; g[DSP_REG_R7] = r7; \
    g[DSP_REG_N0] = n0; g[DSP_REG_N1] = n1; g[DSP_REG_N2] = n2; g[DSP_REG_N3] = n3; \
    g[DSP_REG_N4] = n4; g[DSP_REG_N5] = n5; g[DSP_REG_N6] = n6; g[DSP_REG_N7] = n7

/* ---- whole loops (tools/dsp/dsp_kernels.py) ----
 *
 * A run of words at once, for the compiler to do several at a time. 0: not
 * done, the loop as translated does it. What the loop leaves in its registers
 * is worked out from the last word. */

static inline __attribute__((always_inline)) uint32_t xlat_lim24(int32_t v)
{
    v = v > 0x7FFFFF ? 0x7FFFFF : v;
    v = v < -0x800000 ? -0x800000 : v;
    return (uint32_t)v & M24;
}

/* Writing d[0..n) while reading s[0..n): as one word after the other? */
static inline int xlat_k_apart(const uint32_t *d, const uint32_t *s, int n)
{
    return d == s || d + n <= s || s + n <= d;
}

/* d = t + s */
static __attribute__((noinline, unused)) int xlat_k_add(uint32_t *d, const uint32_t *t, const uint32_t *s, int n,
                                                        uint32_t *x0, int64_t *a)
{
    int32_t sum;
    int i;
    if (n != 16 || !xlat_k_apart(d, s, n) || !xlat_k_apart(d, t, n))
        return 0;
    *x0 = s[n - 1] & M24;
    sum = SX24(t[n - 1]) + SX24(s[n - 1]);
#pragma GCC ivdep
    for (i = 0; i < 16; i++)
        d[i] = xlat_lim24(SX24(t[i]) + SX24(s[i]));
    *a = (int64_t)sum << 24;
    return 1;
}

/* d += s * g, rounded (MACR) */
static __attribute__((noinline, unused)) int xlat_k_macr(uint32_t *d, const uint32_t *s, int n, uint32_t g,
                                                         uint32_t *x1, int64_t *a)
{
    const int32_t gs = SX24(g);
    int64_t w;
    int i;
    if (n != 16 || !xlat_k_apart(d, s, n))
        return 0;
    *x1 = s[n - 1] & M24;
    w = ACC24(d[n - 1] & M24) + MUL(s[n - 1], g);
    *a = RND(0, w);
#pragma GCC ivdep
    for (i = 0; i < 16; i++) {
        int64_t v = ((int64_t)SX24(d[i]) << 24) + ((int64_t)SX24(s[i]) * gs << 1) + (1 << 23);
        int32_t h = (int32_t)(v >> 24);
        h &= (v & M24) ? -1 : -2;
        d[i] = xlat_lim24(h);
    }
    return 1;
}

/* d = s * g; d += s * g when bit 1 of *flag is set */
static __attribute__((noinline, unused)) int xlat_k_gain(uint32_t *d, const uint32_t *s, int n, uint32_t g,
                                                         const uint32_t *flag, uint32_t *x0, uint32_t *x1, int64_t *a)
{
    const int32_t gs = SX24(g);
    int i;
    if (n != 32 || !xlat_k_apart(d, s, n) || (flag >= d && flag < d + n))
        return 0;
    *x1 = *flag & M24;
    *a = MUL(g, s[n - 1]);
    if (*x1 >> 1 & 1) {
        *x0 = d[n - 1] & M24;
        *a += ACC24(*x0);
#pragma GCC ivdep
        for (i = 0; i < 32; i++)
            d[i] = xlat_lim24((int32_t)((int64_t)SX24(s[i]) * gs >> 23) + SX24(d[i]));
    } else {
        *x0 = s[n - 1] & M24;
#pragma GCC ivdep
        for (i = 0; i < 32; i++)
            d[i] = xlat_lim24((int32_t)((int64_t)SX24(s[i]) * gs >> 23));
    }
    return 1;
}

#endif
