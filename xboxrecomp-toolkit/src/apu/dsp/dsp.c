/*
 * MCPX DSP (the GP and the EP): a DSP56300 and its DMA
 *
 * Copyright (c) 2015 espes
 * Copyright (c) 2020-2025 Matt Borgerson
 *
 * From xemu's hw/xbox/mcpx/apu/dsp (dsp.c, dsp_c.c) at fc8ee500, cut down to
 * the C interpreter; see dsp.h. Adapted there from Hatari's DSP M56001
 * emulation, (C) 2001-2008 ARAnyM developer team, adaption to Hatari (C)
 * 2008 by Thomas Huth.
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
#include "dsp_compat.h"
#include "dsp.h"

#include <setjmp.h>
#include <time.h>

#define INTERRUPT_START_FRAME (1 << 1)
#define INTERRUPT_DMA_EOL (1 << 7)

static jmp_buf s_fault_jmp;
static DSPState *s_running;             /* the one dsp_run_frame is in */

void dsp_fault(const char *what, const char *file, int line)
{
    const char *base = strrchr(file, '/');
    fprintf(stderr, "[APU] DSP stopped: %s (%s:%d), %s at P:%04X, instruction %06X\n", what,
            base ? base + 1 : file, line, s_running ? (s_running->is_gp ? "GP" : "EP") : "not running",
            s_running ? s_running->core.pc : 0, s_running ? s_running->core.cur_inst : 0);
    if (!s_running)
        abort();
    s_running->faulted = true;
    longjmp(s_fault_jmp, 1);
}

static uint32_t read_peripheral(dsp_core_t *core, uint32_t address)
{
    DSPState *dsp = (DSPState *)core->opaque;
    uint32_t v = 0xababa;
    switch (address) {
    case 0xFFFFB3:
        v = 0;
        break;
    case 0xFFFFC5:
        v = dsp->interrupts;
        if (dsp->dma.eol)
            v |= INTERRUPT_DMA_EOL;
        break;
    case 0xFFFFD4:
        v = dsp_dma_read(&dsp->dma, DMA_NEXT_BLOCK);
        break;
    case 0xFFFFD5:
        v = dsp_dma_read(&dsp->dma, DMA_START_BLOCK);
        break;
    case 0xFFFFD6:
        v = dsp_dma_read(&dsp->dma, DMA_CONTROL);
        break;
    case 0xFFFFD7:
        v = dsp_dma_read(&dsp->dma, DMA_CONFIGURATION);
        break;
    }
    return v;
}

static void write_peripheral(dsp_core_t *core, uint32_t address, uint32_t value)
{
    DSPState *dsp = (DSPState *)core->opaque;
    switch (address) {
    case 0xFFFFC4:
        if (value & 1)
            core->is_idle = true;
        break;
    case 0xFFFFC5:
        dsp->interrupts &= ~value;
        if (value & INTERRUPT_DMA_EOL)
            dsp->dma.eol = false;
        break;
    case 0xFFFFD4:
        dsp_dma_write(&dsp->dma, DMA_NEXT_BLOCK, value);
        break;
    case 0xFFFFD5:
        dsp_dma_write(&dsp->dma, DMA_START_BLOCK, value);
        break;
    case 0xFFFFD6:
        dsp_dma_write(&dsp->dma, DMA_CONTROL, value);
        break;
    case 0xFFFFD7:
        dsp_dma_write(&dsp->dma, DMA_CONFIGURATION, value);
        break;
    }
}

static uint32_t dma_mem_read(void *opaque, int space, uint32_t addr)
{
    return dsp56k_read_memory((dsp_core_t *)opaque, space, addr);
}

static void dma_mem_write(void *opaque, int space, uint32_t addr, uint32_t value)
{
    dsp56k_write_memory((dsp_core_t *)opaque, space, addr, value);
}

void dsp_init(DSPState *dsp, uint32_t *window, void *rw_opaque,
              dsp_scratch_rw_func scratch_rw, dsp_fifo_rw_func fifo_rw, bool is_gp)
{
    memset(dsp, 0, sizeof *dsp);
    dsp->is_gp = is_gp;
    dsp->core.is_gp = is_gp;
    dsp->core.opaque = dsp;
    dsp->core.read_peripheral = read_peripheral;
    dsp->core.write_peripheral = write_peripheral;
    dsp->core.xram = window;
    dsp->core.mixbuffer = window + 0x5000 / 4;
    dsp->core.yram = window + 0x6000 / 4;
    dsp->core.pram = window + 0xA000 / 4;
    dsp->dma.mem_opaque = &dsp->core;
    dsp->dma.mem_read = dma_mem_read;
    dsp->dma.mem_write = dma_mem_write;
    dsp->dma.rw_opaque = rw_opaque;
    dsp->dma.scratch_rw = scratch_rw;
    dsp->dma.fifo_rw = fifo_rw;
    dsp_reset(dsp);
}

void dsp_reset(DSPState *dsp)
{
    dsp56k_reset_cpu(&dsp->core);
    memset(dsp->core.pram_opcache, 0, sizeof dsp->core.pram_opcache);
    dsp->core.is_idle = false;
    dsp->save_cycles = 0;
    dsp->xlat_check = 0;
}

void dsp_bootstrap(DSPState *dsp, const uint32_t boot[0x800])
{
    int i;
    for (i = 0; i < 0x800; i++)
        dsp->core.pram[i] = boot[i] & 0x00FFFFFF;
    memset(dsp->core.pram_opcache, 0, sizeof dsp->core.pram_opcache);
    dsp->xlat_check = 0;
}

#ifdef DSP_PROFILE
/* A build with -DDSP_PROFILE: how often each program address runs and what
 * is there, over the frames from RECOMP_APU_DSP_PROF_FROM (one second), to
 * RECOMP_APU_DSP_PROF-gp.txt / -ep.txt; "changed" where the word there was
 * not always the same. */
static uint32_t prof_n[2][DSP_PRAM_SIZE], prof_inst[2][DSP_PRAM_SIZE], prof_chg[2][DSP_PRAM_SIZE];
static unsigned prof_frames[2];
unsigned dsp_prof_asr_neg;
static unsigned prof_from(void)
{
    static int f = -1;
    if (f < 0) f = getenv("RECOMP_APU_DSP_PROF_FROM") ? atoi(getenv("RECOMP_APU_DSP_PROF_FROM")) : 150000;
    return (unsigned)f;
}
static void prof_count(DSPState *dsp)
{
    int i = !dsp->is_gp; uint32_t pc = dsp->core.pc, v;
    if (prof_frames[i] < prof_from() / (i ? 8 : 1) || pc >= DSP_PRAM_SIZE) return;
    v = dsp->core.pram[pc];
    if (prof_n[i][pc] && prof_inst[i][pc] != v) prof_chg[i][pc]++;
    prof_inst[i][pc] = v; prof_n[i][pc]++;
}
static void prof_frame(DSPState *dsp)
{
    int i = !dsp->is_gp; const char *base = getenv("RECOMP_APU_DSP_PROF"); char path[600]; FILE *f; uint32_t pc;
    if (++prof_frames[i] != (prof_from() + 1500) / (i ? 8 : 1) || !base) return;
    snprintf(path, sizeof path, "%s-%s.txt", base, i ? "ep" : "gp");
    if (!(f = fopen(path, "w"))) return;
    for (pc = 0; pc < DSP_PRAM_SIZE; pc++)
        fprintf(f, "%04X %06X %u %u\n", pc, dsp->core.pram[pc] & 0xFFFFFF, prof_n[i][pc], prof_chg[i][pc]);
    fclose(f);
    fprintf(stderr, "[APU] DSP profile written: %s (negative numbers shifted right: %u)\n", path, dsp_prof_asr_neg);
}
#endif

/* ---- translated programs (dsp_xlat.h) --------------------------------- */

#ifdef DSP_XLAT
static bool xlat_matches(const DSPState *dsp, const dsp_xlat_t *x)
{
    uint32_t i, diff = 0;
    for (i = 0; i < x->num_words; i++)
        diff |= dsp->core.pram[x->words[i].addr] ^ x->words[i].word;
    return diff == 0;
}

/* The translation of what is in program memory now: none while the program
 * still boots, or when the title has one that was not translated. */
static void xlat_find(DSPState *dsp)
{
    static uint8_t watch[2][DSP_PRAM_SIZE];
    const dsp_xlat_t *x = dsp->xlat;
    uint32_t i;

    dsp->xlat_check = 64;
    dsp->core.p_changed = false;
    if (!x || !xlat_matches(dsp, x)) {
        for (x = dsp_xlats; x->name; x++)
            if (x->is_gp == dsp->is_gp && xlat_matches(dsp, x))
                break;
        if (!x->name)
            x = NULL;
        if (x) {
            memset(watch[dsp->is_gp], 0, sizeof watch[0]);
            for (i = 0; i < x->num_words; i++)
                watch[dsp->is_gp][x->words[i].addr] = 1;
            fprintf(stderr, "[APU] %s: the translated program \"%s\" runs\n", dsp->is_gp ? "GP" : "EP", x->name);
        } else if (dsp->xlat) {
            fprintf(stderr, "[APU] %s: not the translated program any more, interpreted\n", dsp->is_gp ? "GP" : "EP");
        }
        dsp->xlat = x;
        dsp->core.p_watch = x ? watch[dsp->is_gp] : NULL;
    }
}

/* RECOMP_APU_DSP_XLAT=0: interpret */
static bool xlat_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_APU_DSP_XLAT");
        on = !(e && *e == '0');
    }
    return on;
}
#endif

static void run(DSPState *dsp, uint32_t max_cycles, bool translated)
{
    dsp_core_t *core = &dsp->core;

    s_running = dsp;
    if (setjmp(s_fault_jmp) == 0) {
        while (!core->is_idle && core->cycle_count < max_cycles) {
#ifdef DSP_XLAT
            if (translated) {
                if (core->p_changed)
                    xlat_find(dsp);
                if (dsp->xlat && dsp->xlat->run(core, max_cycles))
                    continue;
            }
#endif
#ifdef DSP_PROFILE
            prof_count(dsp);
#endif
            dsp56k_execute_instruction(core);
            core->cycle_count += core->instr_cycle;
            dsp->interpreted++;
        }
    }
    s_running = NULL;
}

#ifdef DSP_XLAT
/*
 * RECOMP_APU_DSP_CHECK=1: every frame is run twice from the same start, by
 * the interpreter and then translated, and what they leave behind compared.
 * The second run's transfers are the first's over again. The interpreter's
 * outcome stays.
 */
typedef struct { int kind; uint32_t at; size_t len; uint8_t *data; } xfer_t;
static xfer_t s_xfer[512];
static unsigned s_xfers, s_xfer_next, s_xfer_bad;
static bool s_replay;
static DSPState *s_real;

static void check_xfer(int kind, uint8_t *ptr, uint32_t at, size_t len)
{
    xfer_t *x;
    if (!s_replay) {
        DSPState *d = s_running;
        bool dir = kind & 1;
        if (kind & 2) s_real->dma.fifo_rw(d->dma.rw_opaque, ptr, at, len, dir);
        else s_real->dma.scratch_rw(d->dma.rw_opaque, ptr, at, len, dir);
        if (s_xfers < 512) {
            x = &s_xfer[s_xfers++];
            x->kind = kind; x->at = at; x->len = len;
            x->data = realloc(x->data, len + 1);
            memcpy(x->data, ptr, len);
        }
        return;
    }
    if (s_xfer_next >= s_xfers) { s_xfer_bad++; return; }
    x = &s_xfer[s_xfer_next++];
    if (x->kind != kind || x->at != at || x->len != len) { s_xfer_bad++; return; }
    if (kind & 1) s_xfer_bad += memcmp(x->data, ptr, len) != 0;
    else memcpy(ptr, x->data, len);
}
static void check_scratch(void *o, uint8_t *ptr, uint32_t addr, size_t len, bool dir) { (void)o; check_xfer(dir, ptr, addr, len); }
static void check_fifo(void *o, uint8_t *ptr, unsigned int i, size_t len, bool dir) { (void)o; check_xfer(2 | dir, ptr, i, len); }

static void run_checked(DSPState *dsp, uint32_t max_cycles)
{
    static DSPState start, end, real;
    static uint32_t w0[0xF000 / 4], w1[0xF000 / 4];
    static unsigned frames[2], bad[3];
    static const char *names[64] = { [4] = "x0", "x1", "y0", "y1", "a0", "b0", "a2", "b2", "a1", "b1",
        [0x10] = "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "n0", "n1", "n2", "n3", "n4", "n5", "n6", "n7",
        [0x39] = "sr", [0x3b] = "sp", "ssh", "ssl", "la", "lc" };
    uint32_t *win = dsp->core.xram;
    unsigned i, n = 0, g = !dsp->is_gp, k0;

    real = *dsp;
    s_real = &real;
    start = *dsp;
    memcpy(w0, win, sizeof w0);
    dsp->dma.scratch_rw = check_scratch;
    dsp->dma.fifo_rw = check_fifo;
    s_xfers = s_xfer_next = s_xfer_bad = 0;
    s_replay = false;
    run(dsp, max_cycles, false);
    end = *dsp;
    memcpy(w1, win, sizeof w1);

    *dsp = start;
    dsp->dma.scratch_rw = check_scratch;
    dsp->dma.fifo_rw = check_fifo;
    for (i = 0; i < sizeof w0 / 4; i++)
        if (win[i] != w0[i]) win[i] = w0[i];
    s_replay = true;
    k0 = dsp->interpreted;
    run(dsp, max_cycles, true);

    if (dsp->xlat && !end.faulted) {
        frames[g]++;
        if (bad[g] < 40) {
            if (dsp->core.pc != end.core.pc && ++n)
                fprintf(stderr, "[APU-CHECK] pc %04X, translated %04X\n", end.core.pc, dsp->core.pc);
            for (i = 4; i < 64; i++) {
                uint32_t mask = i == 0x39 ? 0xFF0E : i == 0x3d ? 0xFF00 : ~0u;
                if (names[i] && ((dsp->core.registers[i] ^ end.core.registers[i]) & mask) && n++ < 6)
                    fprintf(stderr, "[APU-CHECK] %s %06X, translated %06X\n", names[i],
                            end.core.registers[i], dsp->core.registers[i]);
            }
            for (i = 0; i < sizeof w0 / 4; i++)
                if (win[i] != w1[i] && n++ < 6)
                    fprintf(stderr, "[APU-CHECK] window word %04X: %06X, translated %06X (was %06X)\n", i, w1[i], win[i], w0[i]);
            if ((s_xfer_bad || s_xfer_next != s_xfers) && ++n)
                fprintf(stderr, "[APU-CHECK] transfers: %u of %u, %u not the same\n", s_xfer_next, s_xfers, s_xfer_bad);
            if (n) {
                /* RECOMP_APU_DSP_CHECK_SAVE=<file>: the first such frame, for tools/dsp/replay.c */
                const char *save = getenv("RECOMP_APU_DSP_CHECK_SAVE");
                FILE *f;
                if (save && *save && !bad[2] && (f = fopen(save, "wb")) != NULL) {
                    bad[2] = 1;
                    fwrite(&start, sizeof start, 1, f);
                    fwrite(w0, sizeof w0, 1, f);
                    fwrite(&s_xfers, sizeof s_xfers, 1, f);
                    for (i = 0; i < s_xfers; i++) {
                        fwrite(&s_xfer[i], sizeof s_xfer[i], 1, f);
                        fwrite(s_xfer[i].data, 1, s_xfer[i].len, f);
                    }
                    fclose(f);
                }
                bad[g]++;
                fprintf(stderr, "[APU-CHECK] %s frame %u: %u differences\n", g ? "EP" : "GP", frames[g], n);
            }
        }
        if (frames[g] % (g ? 1875 : 15000) == 0)
            fprintf(stderr, "[APU-CHECK] %s: %u frames, %u not the same; %u instructions interpreted in the last; %u and %u cycles\n",
                    g ? "EP" : "GP", frames[g], bad[g], dsp->interpreted - k0, end.core.cycle_count, dsp->core.cycle_count);
    }
    /* RECOMP_APU_DSP_BENCH=<frame>: that frame over and over, each way */
    {
        static int at = -1;
        if (at < 0) at = getenv("RECOMP_APU_DSP_BENCH") ? atoi(getenv("RECOMP_APU_DSP_BENCH")) : 0;
        if (at && (int)frames[g] == at / (g ? 8 : 1)) {
            static DSPState keep;
            int way, rep;
            keep = *dsp;
            for (way = 0; way < 2; way++) {
                uint64_t best = ~0ull, sum = 0;
                for (rep = 0; rep < 1000; rep++) {
                    struct timespec t0, t1;
                    uint64_t ns;
                    *dsp = start;
                    dsp->xlat = keep.xlat;
                    dsp->dma.scratch_rw = check_scratch;
                    dsp->dma.fifo_rw = check_fifo;
                    memcpy(win, w0, sizeof w0);
                    s_xfer_next = 0;
                    clock_gettime(CLOCK_MONOTONIC, &t0);
                    run(dsp, max_cycles, way);
                    clock_gettime(CLOCK_MONOTONIC, &t1);
                    ns = (t1.tv_sec - t0.tv_sec) * 1000000000ull + t1.tv_nsec - t0.tv_nsec;
                    sum += ns;
                    if (ns < best) best = ns;
                }
                fprintf(stderr, "[APU-CHECK] %s %s: %.1f us a frame, %.1f at best\n", g ? "EP" : "GP",
                        way ? "translated" : "interpreted", sum / 1e6, best / 1e3);
            }
            *dsp = keep;
        }
    }
    end.xlat = dsp->xlat;
    end.core.p_watch = dsp->core.p_watch;
    end.core.p_changed = dsp->core.p_changed;
    *dsp = end;
    dsp->dma.scratch_rw = real.dma.scratch_rw;
    dsp->dma.fifo_rw = real.dma.fifo_rw;
    for (i = 0; i < sizeof w0 / 4; i++)
        if (win[i] != w1[i]) win[i] = w1[i];
}
#endif


uint32_t dsp_run_frame(DSPState *dsp, uint32_t max_cycles)
{
    dsp_core_t *core = &dsp->core;

    if (dsp->faulted)
        return 0;
    dsp->interrupts |= INTERRUPT_START_FRAME;
    core->is_idle = false;
    core->cycle_count = 0;
#ifdef DSP_XLAT
    if (xlat_on()) {
        static int check = -1;
        if (check < 0) check = getenv("RECOMP_APU_DSP_CHECK") != NULL;
        if (!dsp->xlat_check-- || core->p_changed)
            xlat_find(dsp);
        if (check && dsp->xlat)
            run_checked(dsp, max_cycles);
        else
            run(dsp, max_cycles, true);
    } else
#endif
        run(dsp, max_cycles, false);
#ifdef DSP_PROFILE
    prof_frame(dsp);
#endif
    return core->is_idle && !dsp->faulted ? core->cycle_count : 0;
}
