/*
 * MCPX DSP (the GP and the EP): a DSP56300 and its DMA
 *
 * Copyright (c) 2015 espes
 * Copyright (c) 2020-2025 Matt Borgerson
 *
 * From xemu's hw/xbox/mcpx/apu/dsp (dsp.h, dsp.c, dsp_c.c) at fc8ee500,
 * cut down to the C interpreter. Adapted there from Hatari's DSP M56001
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
#ifndef MCPX_DSP_H
#define MCPX_DSP_H

#include <stdbool.h>
#include <stdint.h>

#include "dsp_cpu.h"
#include "dsp_dma.h"
#include "dsp_xlat.h"

typedef struct DSPState {
    dsp_core_t core;
    DSPDMAState dma;
    int save_cycles;
    uint32_t interrupts;
    bool is_gp;
    bool faulted;               /* a check failed: it does not run again */
    const dsp_xlat_t *xlat;     /* the translation of the program it has */
    unsigned xlat_check;        /* frames until program memory is looked at again */
    unsigned interpreted;       /* instructions interpreted, all told */
} DSPState;

/* window: the DSP's 64 KB of APU address space (X at 0, the mixbuf at
 * 0x5000, Y at 0x6000, P at 0xA000), host memory the title reads and writes
 * as it likes; the DSP's own memories are those. */
void dsp_init(DSPState *dsp, uint32_t *window, void *rw_opaque,
              dsp_scratch_rw_func scratch_rw, dsp_fifo_rw_func fifo_rw, bool is_gp);
void dsp_reset(DSPState *dsp);
/* What the boot ROM does as the DSP leaves reset: the first 0x800 words of
 * its scratch memory to P:0. */
void dsp_bootstrap(DSPState *dsp, const uint32_t boot[0x800]);
/* One audio frame: the start-of-frame interrupt, then until the program says
 * it is done. The cycles it took; 0 if it was not done in max_cycles (it goes
 * on next frame) or, faulted set, if a check failed. */
uint32_t dsp_run_frame(DSPState *dsp, uint32_t max_cycles);

#endif
