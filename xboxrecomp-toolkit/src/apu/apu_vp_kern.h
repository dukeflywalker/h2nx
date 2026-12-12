/*
 * The voice processor's inner loops (apu_vp.c).
 *
 * h2nx: one C source for the Switch's NEON and the desktop's SSE (GCC and
 * clang vectors), so that what the desktop checks is what the console runs.
 * On the console the voice processor was most of a core in combat (run 49,
 * 2026-12-09: up to 990 us of each 667 us frame at 120 voices, 1020 MHz) in
 * loops the compiler had left one sample at a time.
 *
 * The arithmetic is the voice processor's as xemu has it (apu_vp.c, LGPL):
 *
 * Copyright (c) 2012 espes
 * Copyright (c) 2018-2019 Jannik Vogel
 * Copyright (c) 2019-2025 Matt Borgerson
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */
#ifndef APU_VP_KERN_H
#define APU_VP_KERN_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define VPK_N 32                        /* NUM_SAMPLES_PER_FRAME */

typedef float vpk_f4 __attribute__((vector_size(16)));
typedef float vpk_f4u __attribute__((vector_size(16), aligned(4), may_alias));
#define VPK_LD(p)      ((vpk_f4)*(const vpk_f4u *)(p))
#define VPK_ST(p, v)   (*(vpk_f4u *)(p) = (vpk_f4u)(v))
#define VPK_ALL(x)     ((vpk_f4){(x), (x), (x), (x)})
#define VPK_LANE(v, k) __builtin_shufflevector((v), (v), k, k, k, k)
#define VPK_ALIGN      __attribute__((aligned(16)))
#define VPK_FN         static inline __attribute__((unused))
#define VPK_FN_OUT     static __attribute__((noinline, unused))     /* large: one copy */

/* 1 to 32, as floats */
static const float vpk_count[VPK_N] VPK_ALIGN = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
    17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32
};

/* ---- mixing a frame into a bin ---------------------------------------- */

VPK_FN void vpk_mix(float *bin, const float *s, float g)
{
    const vpk_f4 gv = VPK_ALL(g);
    int i;
    for (i = 0; i < VPK_N; i += 8) {
        vpk_f4 a = VPK_LD(bin + i) + gv * VPK_LD(s + i);
        vpk_f4 b = VPK_LD(bin + i + 4) + gv * VPK_LD(s + i + 4);
        VPK_ST(bin + i, a);
        VPK_ST(bin + i + 4, b);
    }
}

/* with the gain g0 + step at the first sample, step more at each */
VPK_FN void vpk_mix_ramp(float *bin, const float *s, float g0, float step)
{
    const vpk_f4 g = VPK_ALL(g0), st = VPK_ALL(step);
    int i;
    for (i = 0; i < VPK_N; i += 4) {
        vpk_f4 r = g + st * VPK_LD(vpk_count + i);
        VPK_ST(bin + i, VPK_LD(bin + i) + r * VPK_LD(s + i));
    }
}

/* ---- source samples ----------------------------------------------------- */

VPK_FN void vpk_s16(float *restrict out, const int16_t *restrict in, int n)
{
    int i;
    for (i = 0; i < n; i++)
        out[i] = in[i] * (1.0f / 32768.0f);
}

VPK_FN void vpk_s16x2(float *restrict l, float *restrict r, const int16_t *restrict in, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        l[i] = in[2 * i] * (1.0f / 32768.0f);
        r[i] = in[2 * i + 1] * (1.0f / 32768.0f);
    }
}

/* 24 bits in the low end of 32 (shift 8), or 32 (shift 0): int24_to_float and
 * int32_to_float (fpconv.h) */
VPK_FN void vpk_s32(float *restrict out, const int32_t *restrict in, int n, int shift)
{
    int i;
    for (i = 0; i < n; i++)
        out[i] = (float)(int32_t)((uint32_t)in[i] << shift) * (1.0f / 2147483648.0f);
}

VPK_FN void vpk_s32x2(float *restrict l, float *restrict r, const int32_t *restrict in, int n, int shift)
{
    int i;
    for (i = 0; i < n; i++) {
        l[i] = (float)(int32_t)((uint32_t)in[2 * i] << shift) * (1.0f / 2147483648.0f);
        r[i] = (float)(int32_t)((uint32_t)in[2 * i + 1] << shift) * (1.0f / 2147483648.0f);
    }
}

typedef float vpk_f2u __attribute__((vector_size(8), aligned(4), may_alias));
typedef uint32_t vpk_u4 __attribute__((vector_size(16)));

/* out[i] = s at pos + i * step, between its samples in a straight line.
 * pos and step: 32.32 fixed point. */
VPK_FN void vpk_lerp(float *restrict out, const float *restrict s, int n, uint64_t pos, uint64_t step)
{
    int i = 0;
    if (step == 1ull << 32 && (uint32_t)pos == 0) {     /* 48 kHz: the samples themselves */
        memcpy(out, s + (pos >> 32), (size_t)n * sizeof(float));
        return;
    }
    if (n >= 4) {
        const uint32_t st = (uint32_t)step, p0 = (uint32_t)pos;
        vpk_u4 fr = { p0, p0 + st, p0 + 2 * st, p0 + 3 * st };
        const vpk_u4 st4 = { 4 * st, 4 * st, 4 * st, 4 * st };
        for (; i + 4 <= n; i += 4) {
            const vpk_f2u *a0 = (const vpk_f2u *)(s + (pos >> 32)); pos += step;
            const vpk_f2u *a1 = (const vpk_f2u *)(s + (pos >> 32)); pos += step;
            const vpk_f2u *a2 = (const vpk_f2u *)(s + (pos >> 32)); pos += step;
            const vpk_f2u *a3 = (const vpk_f2u *)(s + (pos >> 32)); pos += step;
            vpk_f4 x = __builtin_shufflevector(*a0, *a1, 0, 1, 2, 3);
            vpk_f4 y = __builtin_shufflevector(*a2, *a3, 0, 1, 2, 3);
            vpk_f4 a = __builtin_shufflevector(x, y, 0, 2, 4, 6);
            vpk_f4 b = __builtin_shufflevector(x, y, 1, 3, 5, 7);
            vpk_f4 f = __builtin_convertvector(fr, vpk_f4) * VPK_ALL(1.0f / 4294967296.0f);
            VPK_ST(out + i, a + f * (b - a));
            fr += st4;
        }
    }
    for (; i < n; i++, pos += step) {
        const float *p = s + (pos >> 32);
        float f = (float)(uint32_t)pos * (1.0f / 4294967296.0f);
        out[i] = p[0] + f * (p[1] - p[0]);
    }
}

/* ---- ADPCM --------------------------------------------------------------- */

/* For each step index and nibble: what it adds, << 11, and the next step
 * index, * 16. */
static int32_t vpk_adpcm_tab[89 * 16];

VPK_FN_OUT void vpk_adpcm_init(void)
{
    static const uint16_t step_table[89] = {
        7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,
        34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,
        157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,
        724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,
        3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,
        15289,16818,18500,20350,22385,24623,27086,29794,32767
    };
    static const int index_table[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
    int i, n;
    if (vpk_adpcm_tab[1])
        return;
    for (i = 0; i < 89; i++)
        for (n = 0; n < 16; n++) {
            int step = step_table[i], delta = step >> 3, next = i + index_table[n & 7];
            if (n & 1) delta += step >> 2;
            if (n & 2) delta += step >> 1;
            if (n & 4) delta += step;
            if (n & 8) delta = -delta;
            if (next < 0) next = 0;
            if (next > 88) next = 88;
            vpk_adpcm_tab[i * 16 + n] = (int32_t)((uint32_t)delta << 11) | (next * 16);
        }
}

/* adpcm_decode_block (apu_state.h): a block of 36 bytes a channel, or
 * several's worth under one header, to samples side by side. */
VPK_FN_OUT void vpk_adpcm(int16_t *out, const uint8_t *in, size_t bytes, int channels)
{
    int chunks, ch, c, k;

    if (bytes < (size_t)channels * 4)
        return;
    chunks = (int)((bytes - (size_t)channels * 4) / ((size_t)channels * 4));
    for (ch = 0; ch < channels; ch++) {
        const uint8_t *h = in + ch * 4;
        int32_t pcm = (int16_t)(h[0] | (h[1] << 8));
        int8_t idx = (int8_t)h[2];
        uint32_t at = (uint32_t)(idx < 0 ? 0 : idx > 88 ? 88 : idx) * 16;
        int16_t *o = out + ch;
        *o = (int16_t)pcm;
        for (c = 0; c < chunks; c++) {
            const uint8_t *p = in + channels * 4 + (c * channels + ch) * 4;
            uint32_t w;
            memcpy(&w, p, 4);
            for (k = 0; k < 8; k++, w >>= 4) {
                int32_t t = vpk_adpcm_tab[at + (w & 15)];
                at = (uint32_t)t & 0x7FF;
                pcm += t >> 11;
                if (__builtin_expect(pcm != (int16_t)pcm, 0))
                    pcm = pcm < 0 ? -32768 : 32767;
                o += channels;
                *o = (int16_t)pcm;
            }
        }
    }
}

/* ---- the low-pass filter (run_svf, apu_state.h) ------------------------- */

/* A channel's state b and l; fc and q its cutoff and damping, qn run_svf's
 * input gain. run_svf's sums,
 *     b -= b b b / 1000; h = qn in - l - q b; b += fc h; l += fc b,
 * rearranged so that a sample waits on the last one for 5 operations
 * instead of 9 -- m is fc h without its part in b, and l is kept times fc --
 * and held to -1..1 after. */
VPK_FN_OUT void vpk_svf1(float *s, float *pb, float *pl, float fc, float q, float qn)
{
    const float k = 1.0f - fc * q, fq = fc * qn, ff = fc * fc, inv = 1.0f / fc;
    float b = *pb, l = *pl * fc;
    int i;
    for (i = 0; i < VPK_N; i++) {
        float m = s[i] * fq - l;
        b = m + (b * k) * (1.0f - 0.001f * (b * b));
        l += ff * b;
        s[i] = l;
    }
    *pb = b;
    *pl = l * inv;
    for (i = 0; i < VPK_N; i++)
        s[i] = fminf(fmaxf(s[i] * inv, -1.0f), 1.0f);
}

/* ---- to the DSPs' 24-bit words (float_to_24b, fpconv.h) ------------------- */

#if defined(__aarch64__)
#include <arm_neon.h>
#endif
VPK_FN void vpk_24b(uint32_t *out, const float *in)
{
    int i;
#if defined(__aarch64__)
    for (i = 0; i < VPK_N; i += 4) {
        float32x4_t x = vmulq_n_f32(vld1q_f32(in + i), 8388608.0f);
        x = vminq_f32(vmaxq_f32(x, vdupq_n_f32(-8388608.0f)), vdupq_n_f32(8388607.0f));
        vst1q_u32(out + i, vandq_u32(vreinterpretq_u32_s32(vcvtnq_s32_f32(x)), vdupq_n_u32(0xFFFFFF)));
    }
#else
    for (i = 0; i < VPK_N; i++) {
        float x = in[i] * 8388608.0f;       /* exact: a power of two */
        x = x > 8388607.0f ? 8388607.0f : x < -8388608.0f ? -8388608.0f : x;
        out[i] = (uint32_t)(int32_t)lrintf(x) & 0xFFFFFF;
    }
#endif
}

/* ---- the 3D voices' FIR ------------------------------------------------- */

/* y[n] = sum over j of h[j] x[n + j], 32 of each. x[0] to x[62]. */
VPK_FN_OUT void vpk_fir32(float *restrict y, const float *restrict x, const float *restrict h)
{
    int b, j;
    for (b = 0; b < VPK_N; b += 16) {
        vpk_f4 a0 = {0}, a1 = {0}, a2 = {0}, a3 = {0};
        const float *p = x + b;
        for (j = 0; j < 32; j += 4, p += 4) {
            const vpk_f4 hq = VPK_LD(h + j);
#define VPK_TAP(k) { const vpk_f4 c = VPK_LANE(hq, k); \
            a0 += VPK_LD(p + k) * c;     a1 += VPK_LD(p + k + 4) * c; \
            a2 += VPK_LD(p + k + 8) * c; a3 += VPK_LD(p + k + 12) * c; }
            VPK_TAP(0) VPK_TAP(1) VPK_TAP(2) VPK_TAP(3)
#undef VPK_TAP
        }
        VPK_ST(y + b, a0);
        VPK_ST(y + b + 4, a1);
        VPK_ST(y + b + 8, a2);
        VPK_ST(y + b + 12, a3);
    }
}

/* The same as the taps go from h0 to h1 over the frame: the first sample a
 * 32nd of the way, the last there. dh: h1 - h0. */
VPK_FN_OUT void vpk_fir32_move(float *restrict y, const float *restrict x, const float *restrict h0, const float *restrict dh)
{
    int b, j;
    for (b = 0; b < VPK_N; b += 16) {
        vpk_f4 a0 = {0}, a1 = {0}, a2 = {0}, a3 = {0};
        vpk_f4 d0 = {0}, d1 = {0}, d2 = {0}, d3 = {0};
        const vpk_f4 t = VPK_ALL(1.0f / VPK_N);
        const float *p = x + b;
        for (j = 0; j < 32; j += 4, p += 4) {
            const vpk_f4 hq = VPK_LD(h0 + j), dq = VPK_LD(dh + j);
#define VPK_TAP(k) { const vpk_f4 c = VPK_LANE(hq, k), e = VPK_LANE(dq, k); \
            const vpk_f4 x0 = VPK_LD(p + k), x1 = VPK_LD(p + k + 4), x2 = VPK_LD(p + k + 8), x3 = VPK_LD(p + k + 12); \
            a0 += x0 * c; a1 += x1 * c; a2 += x2 * c; a3 += x3 * c; \
            d0 += x0 * e; d1 += x1 * e; d2 += x2 * e; d3 += x3 * e; }
            VPK_TAP(0) VPK_TAP(1) VPK_TAP(2) VPK_TAP(3)
#undef VPK_TAP
        }
        VPK_ST(y + b, a0 + VPK_LD(vpk_count + b) * t * d0);
        VPK_ST(y + b + 4, a1 + VPK_LD(vpk_count + b + 4) * t * d1);
        VPK_ST(y + b + 8, a2 + VPK_LD(vpk_count + b + 8) * t * d2);
        VPK_ST(y + b + 12, a3 + VPK_LD(vpk_count + b + 12) * t * d3);
    }
}

#endif
