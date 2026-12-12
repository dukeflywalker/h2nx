/*
 * MCPX Audio Processing Unit: the GP and the EP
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
 *
 * xboxrecomp: from xemu's hw/xbox/mcpx/apu/dsp/gp_ep.c at fc8ee500. The GP
 * (Global Processor) runs the title's effects program over the voice
 * processor's 32 mixbins -- DirectSound's reverb, crosstalk and whatever the
 * title added (Halo 2: its radio) -- and the EP (Encode Processor) the mix
 * down to the output. Both programs are the title's own, run here translated
 * to C (dsp/dsp_xlat.h) or by the interpreter in dsp/. RECOMP_APU_DSP=0 leaves them out: apu_dsp.c's mixdown,
 * with no effects, as before; so does a program that fails a check.
 *
 * Changed from xemu: the DSPs' memories are the title's own view of them
 * (plain memory at 0xFE830000 and 0xFE850000, dsp_init), so only the reset
 * registers are watched (mcpx_apu_dsp_rst_write); the boot image is taken
 * from scratch memory as the title releases the DSP, on its thread, before
 * it reuses those pages; everything else happens on the APU's thread.
 */
#include "apu_state.h"
#include "../kernel/guest_ptr.h"    /* XBOX_HOST */
#include "dsp/dsp.h"
#include "dsp/dsp_compat.h"         /* a failed check ends the DSP's run, not the game */
#include "fpconv.h"

#include <math.h>

#define GP_WINDOW 0xFE830000u
#define EP_WINDOW 0xFE850000u
#define DSP_PAGE 4096u
#define RST_RUN (NV_PAPU_GPRST_GPRST | NV_PAPU_GPRST_GPDSPRST)

int apu_env_on(const char *name);   /* apu_core.c */

/* 160 MHz: 106,667 cycles a 32-sample frame, eight times that an EP period.
 * The interpreter's cycle counts are rough, so a few times that before it
 * counts as not finishing. */
#define GP_MAX_CYCLES (106667u * 4u)
#define EP_MAX_CYCLES (853333u * 4u)
#define LATE_FRAMES_MAX 1500        /* a second of frames never finished: give up */

int mcpx_apu_dsp_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_APU_DSP");
#if defined(__SWITCH__) && !defined(DSP_XLAT)
        on = e && *e == '1';        /* interpreted, they are too slow for it */
#else
        on = !(e && *e == '0');
#endif
        fprintf(stderr, "[APU] the title's DSP programs (effects, mix): %s (RECOMP_APU_DSP)\n",
                on ? "run" : "not run, plain mix");
    }
    return on;
}

/* ---- the reset registers --------------------------------------------- */

enum { RST_NONE, RST_HELD, RST_BOOT };
static struct {
    volatile LONG todo;             /* RST_*, for the APU's thread */
    int out;                        /* the title's side: out of reset */
    int up;                         /* the APU thread's side: booted */
    int late;                       /* frames in a row it did not finish */
    unsigned untranslated;          /* frames in a row it was interpreted */
    unsigned boots;
    uint32_t boot[0x800];
} s_rst[2];

/* The DSPs' register pages (0x3F000 and 0x5F000 from the APU's base), where
 * they are trapped (xbox_memory_layout.c): the reset register, and what the
 * title wrote to the rest. */
static uint32_t s_reg[2][0x400];

/* GPRST / EPRST written (0xFE83FFFC, 0xFE85FFFC), on the title's thread. */
void mcpx_apu_dsp_rst_write(MCPXAPUState *d, int ep, uint32_t val)
{
    int run = (val & RST_RUN) == RST_RUN;

    s_reg[ep][NV_PAPU_GPRST % 0x1000 / 4] = val;
    if (!d || !mcpx_apu_dsp_on())
        return;
    if (run && !s_rst[ep].out) {
        uint32_t sge = d->regs[ep ? NV_PAPU_EPSADDR : NV_PAPU_GPSADDR];
        uint32_t i;
        if (!sge)
            return;
        for (i = 0; i < 2; i++) {
            uint32_t page = *(const uint32_t *)mcpx_apu_phys(sge + i * 8);
            memcpy((uint8_t *)s_rst[ep].boot + i * DSP_PAGE, mcpx_apu_phys(page), DSP_PAGE);
        }
        InterlockedExchange(&s_rst[ep].todo, RST_BOOT);
    } else if (!run) {
        InterlockedExchange(&s_rst[ep].todo, RST_HELD);
    }
    s_rst[ep].out = run;
}

uint32_t mcpx_apu_dsp_reg_read(uint32_t addr)
{
    return s_reg[addr >= 0x50000][(addr & 0xFFF) / 4];
}

void mcpx_apu_dsp_reg_write(MCPXAPUState *d, uint32_t addr, uint32_t val)
{
    int ep = addr >= 0x50000;
    s_reg[ep][(addr & 0xFFF) / 4] = val;
    if ((addr & 0xFFFF) == NV_PAPU_GPRST)
        mcpx_apu_dsp_rst_write(d, ep, val);
}

static void apply_resets(MCPXAPUState *d)
{
    int i;
    for (i = 0; i < 2; i++) {
        DSPState *dsp = i ? d->ep.dsp : d->gp.dsp;
        LONG todo = InterlockedExchange(&s_rst[i].todo, RST_NONE);
        if (todo == RST_NONE)
            continue;
        dsp_reset(dsp);
        s_rst[i].up = 0;
        if (todo == RST_BOOT) {
            dsp_bootstrap(dsp, s_rst[i].boot);
            s_rst[i].up = 1;
            s_rst[i].late = 0;
            if (s_rst[i].boots++ < 12)
                fprintf(stderr, "[APU] %s booted the title's program (first words %06X %06X)\n",
                        i ? "EP" : "GP", dsp->core.pram[0], dsp->core.pram[1]);
        }
    }
}

/* Is the title's effects program what makes the sound? */
int mcpx_apu_dsp_running(MCPXAPUState *d)
{
    return mcpx_apu_dsp_on() && d->gp.dsp && s_rst[0].up && !d->gp.dsp->faulted;
}

/* ---- scratch memory and FIFOs ---------------------------------------- */

static void scatter_gather_rw(hwaddr sge_base, unsigned int max_sge, uint8_t *ptr,
                              uint32_t addr, size_t len, bool dir)
{
    unsigned int page_entry = addr / DSP_PAGE;
    unsigned int offset_in_page = addr % DSP_PAGE;
    size_t bytes = DSP_PAGE - offset_in_page;

    while (len > 0) {
        assert(page_entry <= max_sge);
        uint32_t prd = *(const uint32_t *)mcpx_apu_phys_ft(sge_base + page_entry * 8);
        uint8_t *p = mcpx_apu_phys_ft(prd) + offset_in_page;
        if (bytes > len)
            bytes = len;
        if (dir)
            memcpy(p, ptr, bytes);
        else
            memcpy(ptr, p, bytes);
        ptr += bytes;
        len -= bytes;
        page_entry++;
        bytes = DSP_PAGE;
        offset_in_page = 0;
    }
}

static uint32_t circular_rw(hwaddr sge_base, unsigned int max_sge, uint8_t *ptr,
                            uint32_t base, uint32_t end, uint32_t cur, size_t len, bool dir)
{
    while (len > 0) {
        size_t bytes = end - cur;
        if (bytes > len)
            bytes = len;
        assert(cur >= base && cur + bytes <= end);
        scatter_gather_rw(sge_base, max_sge, ptr, cur, bytes, dir);
        ptr += bytes;
        len -= bytes;
        cur += (uint32_t)bytes;
        if (cur >= end)
            cur = base;
    }
    return cur;
}

static void gp_scratch_rw(void *opaque, uint8_t *ptr, uint32_t addr, size_t len, bool dir)
{
    MCPXAPUState *d = (MCPXAPUState *)opaque;
    scatter_gather_rw(d->regs[NV_PAPU_GPSADDR], d->regs[NV_PAPU_GPSMAXSGE], ptr, addr, len, dir);
}

static void ep_scratch_rw(void *opaque, uint8_t *ptr, uint32_t addr, size_t len, bool dir)
{
    MCPXAPUState *d = (MCPXAPUState *)opaque;
    scatter_gather_rw(d->regs[NV_PAPU_EPSADDR], d->regs[NV_PAPU_EPSMAXSGE], ptr, addr, len, dir);
}

/* The FIFO registers: base, end and current at reg, reg + 4, reg + 8. */
static void fifo_rw(MCPXAPUState *d, uint32_t reg, hwaddr sge, unsigned int max_sge,
                    uint8_t *ptr, size_t len, bool dir)
{
    uint32_t base = d->regs[reg] & NV_PAPU_GPOFBASE0_VALUE;
    uint32_t end = d->regs[reg + 4] & NV_PAPU_GPOFEND0_VALUE;
    uint32_t cur = d->regs[reg + 8] & NV_PAPU_GPOFCUR0_VALUE;

    assert(end > base);
    if (cur < base || cur >= end)   /* the hardware hangs past the end */
        cur = base;
    cur = circular_rw(sge, max_sge, ptr, base, end, cur, len, dir);
    d->regs[reg + 8] = (d->regs[reg + 8] & ~NV_PAPU_GPOFCUR0_VALUE) | cur;
}

static void gp_fifo_rw(void *opaque, uint8_t *ptr, unsigned int index, size_t len, bool dir)
{
    MCPXAPUState *d = (MCPXAPUState *)opaque;
    assert(index < (dir ? 4u : 2u));
    fifo_rw(d, (dir ? NV_PAPU_GPOFBASE0 : NV_PAPU_GPIFBASE0) + 0x10 * index,
            d->regs[NV_PAPU_GPFADDR], d->regs[NV_PAPU_GPFMAXSGE], ptr, len, dir);
}

static int s_ep_out;                /* the EP has given this period's samples */

static void ep_fifo_rw(void *opaque, uint8_t *ptr, unsigned int index, size_t len, bool dir)
{
    static const int16_t silence[256][2];
    MCPXAPUState *d = (MCPXAPUState *)opaque;
    assert(index < (dir ? 4u : 2u));
    if (dir && index == 0) {        /* the speakers: 256 stereo samples, here */
        assert(len == sizeof d->monitor.frame_buf);
        memcpy(d->monitor.frame_buf, ptr, len);
        s_ep_out = 1;
        ptr = (uint8_t *)silence;   /* heard from us, not from the AC'97 */
    }
    fifo_rw(d, (dir ? NV_PAPU_EPOFBASE0 : NV_PAPU_EPIFBASE0) + 0x10 * index,
            d->regs[NV_PAPU_EPFADDR], d->regs[NV_PAPU_EPFMAXSGE], ptr, len, dir);
}

/* ---- a frame ----------------------------------------------------------- */

void mcpx_apu_gpep_init(MCPXAPUState *d)
{
    d->gp.dsp = (DSPState *)calloc(1, sizeof(DSPState));
    d->ep.dsp = (DSPState *)calloc(1, sizeof(DSPState));
    memset(s_rst, 0, sizeof s_rst);
    if (!d->gp.dsp || !d->ep.dsp)
        return;
    dsp_init(d->gp.dsp, (uint32_t *)XBOX_HOST(GP_WINDOW), d, gp_scratch_rw, gp_fifo_rw, true);
    dsp_init(d->ep.dsp, (uint32_t *)XBOX_HOST(EP_WINDOW), d, ep_scratch_rw, ep_fifo_rw, false);
}

/* RECOMP_PERF: what the DSPs cost, every second of audio */
static struct {
    uint64_t ns[2], max_ns[2], cycles[2];
    unsigned runs[2], late[2];
} s_cost;

static uint32_t run_dsp(MCPXAPUState *d, int i)
{
    DSPState *dsp = i ? d->ep.dsp : d->gp.dsp;
    uint64_t t0 = qemu_clock_get_ns(QEMU_CLOCK_REALTIME), ns;
    uint32_t cycles = dsp_run_frame(dsp, i ? EP_MAX_CYCLES : GP_MAX_CYCLES);

#if defined(__SWITCH__) && defined(DSP_XLAT)
    /* Only translated: the console cannot interpret them in time. Two seconds
     * from its start the program must be the one that was translated. */
    if (dsp->xlat) {
        s_rst[i].untranslated = 0;
    } else if (++s_rst[i].untranslated == 3000u / (i ? 8 : 1) && !dsp->faulted) {
        fprintf(stderr, "[APU] %s: not the program that was translated, not run\n", i ? "EP" : "GP");
        dsp->faulted = true;
    }
#endif
    ns = qemu_clock_get_ns(QEMU_CLOCK_REALTIME) - t0;
    s_cost.ns[i] += ns;
    if (ns > s_cost.max_ns[i]) s_cost.max_ns[i] = ns;
    s_cost.cycles[i] += dsp->core.cycle_count;
    s_cost.runs[i]++;
    if (cycles) {
        s_rst[i].late = 0;
    } else if (!dsp->faulted) {
        s_cost.late[i]++;
        if (++s_rst[i].late >= LATE_FRAMES_MAX) {
            fprintf(stderr, "[APU] %s: the title's program never finishes a frame (P:%04X), not run any more\n",
                    i ? "EP" : "GP", dsp->core.pc);
            dsp->faulted = true;
        }
    }
    return cycles;
}

static void cost_report(void)
{
    static int on = -1;
    int i;
    if (on < 0) on = apu_env_on("RECOMP_PERF") || apu_env_on("RECOMP_APU_DSP_STATS");
    if (s_cost.runs[0] < 1500)
        return;
    if (on)
        for (i = 0; i < 2; i++)
            if (s_cost.runs[i])
                fprintf(stderr, "[APU-DSP] %s %.1f%% of a core: %.0f us a run (worst %.0f), %.0f cycles, %u runs, %u unfinished\n",
                        i ? "EP" : "GP", (double)s_cost.ns[i] / 1e7 * 1500.0 / s_cost.runs[0],
                        s_cost.ns[i] / 1e3 / s_cost.runs[i], s_cost.max_ns[i] / 1e3,
                        (double)s_cost.cycles[i] / s_cost.runs[i], s_cost.runs[i], s_cost.late[i]);
    memset(&s_cost, 0, sizeof s_cost);
}

/* RECOMP_APU_DSP_IMAGE=<dir>: the programs the title runs, for
 * tools/dsp_translate.py: each new program the GP has (looked at every
 * second), gp-<hash>.bin, and the EP's once, ep-<hash>.bin; 4096 words. They
 * are the game's code: never in git. */
static void save_images(MCPXAPUState *d)
{
    static const char *dir;
    static uint32_t seen[2][16];
    static unsigned n[2], frames;
    char path[600];
    FILE *f;
    unsigned i, k;

    if (!frames++) dir = getenv("RECOMP_APU_DSP_IMAGE");
    if (!dir || !*dir || frames % 1500)
        return;
    for (i = 0; i < 2; i++) {
        const uint32_t *p = (i ? d->ep.dsp : d->gp.dsp)->core.pram;
        uint32_t h = 2166136261u;
        if (!s_rst[i].up || n[i] >= (i ? 1u : 16u)) continue;
        for (k = 0; k < DSP_PRAM_SIZE; k++) h = (h ^ (p[k] & 0xFFFFFF)) * 16777619u;
        for (k = 0; k < n[i] && seen[i][k] != h; k++) ;
        if (k < n[i]) continue;
        seen[i][n[i]++] = h;
        snprintf(path, sizeof path, "%s/%s-%08X.bin", dir, i ? "ep" : "gp", h);
        if ((f = fopen(path, "wb")) != NULL) { fwrite(p, 4, DSP_PRAM_SIZE, f); fclose(f); }
        fprintf(stderr, "[APU] %s program saved: %s\n", i ? "EP" : "GP", path);
    }
}

/* RECOMP_APU_BINS=<file> (diagnosis): the 32 mixbins before the effects
 * program and after it, 32 words each of 32 samples, every frame from
 * RECOMP_APU_BINS_FROM seconds of sound (default 60) for RECOMP_APU_BINS_SECS
 * (default 20): 8 KB a frame. */
static void dump_bins(const uint32_t *mixbuffer)
{
    static FILE *f;
    static unsigned n, from, to;
    static int on = -1;
    if (on < 0) {
        const char *path = getenv("RECOMP_APU_BINS"), *a = getenv("RECOMP_APU_BINS_FROM"), *b = getenv("RECOMP_APU_BINS_SECS");
        on = path && *path && (f = fopen(path, "wb")) != NULL;
        from = (a ? atoi(a) : 60) * 1500u * 2;
        to = from + (b ? atoi(b) : 20) * 1500u * 2;
    }
    if (!on)
        return;
    if (n >= from && n < to)
        fwrite(mixbuffer, 4, NUM_MIXBINS * NUM_SAMPLES_PER_FRAME, f);
    if (++n == to) {
        fclose(f);
        on = 0;
        fprintf(stderr, "[APU] mixbins written\n");
    }
}

/* Resets the title asked for, also while no frame is rendered. */
void mcpx_apu_gpep_poll(MCPXAPUState *d)
{
    if (d->gp.dsp && d->ep.dsp && mcpx_apu_dsp_on())
        apply_resets(d);
}

/* The voice processor's mixbins through the title's programs into the
 * monitor buffer; 0 when they are not running and the caller mixes. */
int mcpx_apu_gpep_frame(MCPXAPUState *d, float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME])
{
    int b, i, ep_up;

    if (!d->gp.dsp || !d->ep.dsp || !mcpx_apu_dsp_on())
        return 0;
    apply_resets(d);
    if (!mcpx_apu_dsp_running(d))
        return 0;

    for (b = 0; b < NUM_MIXBINS; b++)
        vpk_24b(d->gp.dsp->core.mixbuffer + b * NUM_SAMPLES_PER_FRAME, mixbins[b]);
    dump_bins(d->gp.dsp->core.mixbuffer);
    run_dsp(d, 0);
    dump_bins(d->gp.dsp->core.mixbuffer);

    ep_up = s_rst[1].up && !d->ep.dsp->faulted;
    if (ep_up && d->ep_frame_div % 8 == 0) {
        s_ep_out = 0;
        run_dsp(d, 1);
    }
    if (!ep_up) {                   /* the GP's own output: bins 0 and 1 */
        int off = (d->ep_frame_div % 8) * NUM_SAMPLES_PER_FRAME;
        for (i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            d->monitor.frame_buf[off + i][0] = (int16_t)(d->gp.dsp->core.mixbuffer[i] >> 8);
            d->monitor.frame_buf[off + i][1] = (int16_t)(d->gp.dsp->core.mixbuffer[0x20 + i] >> 8);
        }
    }
    save_images(d);
    cost_report();
    return 1;
}
