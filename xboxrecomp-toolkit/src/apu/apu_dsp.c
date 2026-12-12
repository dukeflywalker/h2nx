/*
 * MCPX APU DSP (GP/EP) - Stub implementation
 *
 * The DSP Global Processor (GP) and Encode Processor (EP) handle effects
 * processing (reverb, chorus, etc.) and final output encoding. The full
 * DSP is ~3000 lines of DSP56300 emulation code.
 *
 * For initial audio, we bypass the DSP entirely:
 * - VP mixbins are passed directly to the EP output
 * - GP effects processing is skipped
 * - The EP just copies mixbin 0/1 (front L/R) to the monitor buffer
 *
 * This gives us basic voice playback without effects. The DSP can be
 * connected later for reverb, EQ, and other processing.
 *
 * Copyright (c) 2012 espes
 * Copyright (c) 2019-2025 Matt Borgerson
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 */

#include "apu_state.h"
#include "../kernel/guest_ptr.h"   /* XBOX_HOST */
#include "fpconv.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── DSP command doorbell acknowledgement ────────────────────────────────
 *
 * DirectSound does not stop at creating the device. It hands the audio DSP a
 * command block in guest RAM, writes a command word, and spins until the DSP
 * writes zero back. On real hardware the GP runs a DSP56300 program that does
 * that. Here the DSP is a passthrough stub, so the word never changes and the
 * title hangs inside DirectSound initialisation -- which on Wreckless gates the
 * entire engine, not just audio.
 *
 * RECOMP_APU_DSP_ACK=<addr>[,<addr>...] clears those guest dwords once per APU
 * frame, which is what "the command completed" looks like to the title.
 *
 * RECOMP_APU_DSP_ACK=auto, the default when the variable is unset, finds the
 * doorbell from what the title programs; "0" or "off" turns the ack off.
 * The XDK DSOUND GP program takes its commands through the first page of
 * the GP's scratch space: a 2 KB command FIFO, then a header whose dword at
 * +0x810 is the doorbell the host writes and the DSP program clears (the
 * DSOUND submit of every XDK title seen spins on <block>+0x810). The
 * scratch pages are what NV_PAPU_GPSADDR's scatter-gather table maps -- 8
 * bytes an entry, the physical page in the first dword, as xemu's apu.c
 * scratch_rw walks it -- so the doorbell is SGE[0] + 0x810 wherever the
 * contiguous allocator put the block. A fixed address moves with allocation
 * order (reserving physical page 0 moved one title's by a page); this does
 * not. Wreckless fits too: its doorbell 0x014F8810 is the first page of the
 * scratch its GPSADDR table (0x01504000) maps, not the table itself, which
 * is where the earlier note here looked.
 *
 * ponytail: this is a handshake acknowledgement, not a DSP. It says every
 * command succeeded instantly and computes nothing, so anything whose *result*
 * the title reads back will still be wrong. The real fix is DSP56300 emulation
 * in the GP/EP; this exists so audio init stops blocking everything behind it.
 */
#define APU_DSP_ACK_MAX 8
#define GP_DOORBELL_OFFSET 0x810u
static uint32_t s_dsp_ack[APU_DSP_ACK_MAX];
static int s_dsp_ack_count = -1;
static int s_dsp_ack_auto;                /* =auto: derive from GPSADDR */
static uint32_t s_dsp_ack_auto_page;      /* the page last reported */

static void dsp_ack_init(void)
{
    const char *spec = getenv("RECOMP_APU_DSP_ACK");
    char buf[256], *p, *end;

    s_dsp_ack_count = 0;
    if (!spec || !*spec)
        spec = "auto";                    /* default: derive it */
    if (!strcmp(spec, "0") || !strcmp(spec, "off"))
        return;
    if (!strcmp(spec, "auto")) {
        s_dsp_ack_auto = 1;
        fprintf(stderr, "[APU] DSP doorbell ack: auto (GP scratch page 0"
                        " + 0x%X, from GPSADDR)\n", GP_DOORBELL_OFFSET);
        return;
    }
    strncpy(buf, spec, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    for (p = buf; *p && s_dsp_ack_count < APU_DSP_ACK_MAX; ) {
        unsigned long v = strtoul(p, &end, 0);
        if (end == p)
            break;
        if (v)
            s_dsp_ack[s_dsp_ack_count++] = (uint32_t)v;
        p = (*end == ',') ? end + 1 : end;
    }
    if (s_dsp_ack_count)
        fprintf(stderr, "[APU] DSP doorbell ack: %d address(es), first 0x%08X\n",
                s_dsp_ack_count, s_dsp_ack[0]);
}

/* SUM EVERY MIXBIN THE GUEST ROUTED TO, NOT JUST THE FIRST TWO.
 *
 * Default ON. RECOMP_APU_MIXDOWN_ALL=0 restores the previous two-bin read,
 * because this changes audible output for every title and an escape hatch
 * costs one branch. */
static int mcpx_apu_mixdown_all(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_APU_MIXDOWN_ALL");
        on = (e && *e) ? (atoi(e) != 0) : 1;
    }
    return on;
}

/* The doorbell for =auto: SGE[0] of the GP scratch table + 0x810, re-read on
 * every poll, so the slot always lies in the page the table names now. NULL
 * while GPSADDR is unset, the table's first entry names no page, or the GP
 * is held in reset: a title that tears DirectSound down frees the scratch,
 * and a dword cleared there after that would land in whatever reuses the
 * page. */
static uint32_t *dsp_ack_auto_slot(MCPXAPUState *d)
{
    uint32_t sge = qatomic_read(&d->regs[NV_PAPU_GPSADDR]), page;

    if (!sge)
        return NULL;
    page = *(const uint32_t *)mcpx_apu_phys(sge);
    if (!page || (page & 0xFFF))
        return NULL;                       /* table not filled in yet */
    if (page != s_dsp_ack_auto_page) {
        s_dsp_ack_auto_page = page;
        fprintf(stderr, "[APU] DSP doorbell: GP scratch SGE table 0x%08X maps"
                        " page 0x%08X (%s); doorbell at physical 0x%08X\n",
                sge, page, mcpx_apu_phys_class(page),
                page + GP_DOORBELL_OFFSET);
    }
    return (uint32_t *)(mcpx_apu_phys(page) + GP_DOORBELL_OFFSET);
}

/* EP liveness word. DirectSound (XDK, seen in Halo 2) checks, on every
 * DirectSoundDoWork, that word 6 of EP program memory (0xFE85A018) holds
 * 0xCCCCCC, which the EP program writes once it runs. When it does not, it
 * resets the GP and EP and waits 10 ms in KeStallExecutionProcessor for them
 * to boot -- on the title's main thread, every frame, since no DSP program
 * runs here. The GP/EP windows are plain RAM (MemoryLayoutInit), so the word
 * is written here while EPRST (0xFE85FFFC) has the EP out of reset, as a
 * running EP would. RECOMP_APU_EP_SENTINEL=0 restores the per-frame reset. */
extern ptrdiff_t xbox_GetMemoryOffset(void);
extern int rpz_ab_off(int bit);   /* kernel/recomp_perf.h */
#define APU_EPRST_VA       0xFE85FFFCu
#define APU_EP_LIVENESS_VA 0xFE85A018u
#define APU_EP_LIVENESS    0x00CCCCCCu
static void ep_sentinel_poll(void)
{
    static int on = -1;
    static unsigned shown;
    ptrdiff_t base;
    volatile uint32_t *word;

    if (on < 0) {
        const char *e = getenv("RECOMP_APU_EP_SENTINEL");
        on = !(e && (e[0] == '0' || !strcmp(e, "off")));
        if (on)
            fprintf(stderr, "[APU] EP liveness word 0x%08X kept at 0x%06X while"
                            " the EP is out of reset\n",
                    APU_EP_LIVENESS_VA, APU_EP_LIVENESS);
    }
    if (!on || !(base = xbox_GetMemoryOffset()))
        return;
    /* h2nx: XBOX_HOST, above the trapped APU registers (plain DSP memory) */
    word = (volatile uint32_t *)XBOX_HOST(APU_EP_LIVENESS_VA);
    if (rpz_ab_off(4)) {            /* A/B: as before, the title resets the DSPs */
        if (*word == APU_EP_LIVENESS) *word = 0;
        return;
    }
    if ((mcpx_apu_dsp_reg_read(0x5F000 + (APU_EPRST_VA & 0xFFF)) & 3u) == 3u && *word != APU_EP_LIVENESS) {
        if (shown++ < 3)
            fprintf(stderr, "[APU] EP liveness word set (was 0x%08X)\n", *word);
        *word = APU_EP_LIVENESS;
    }
}

void mcpx_apu_dsp_ack_poll(MCPXAPUState *d)
{
    int i;

    /* The title's own programs answer their doorbell and write the EP's
     * liveness word; what follows stands in for them. */
    mcpx_apu_gpep_poll(d);
    if (mcpx_apu_dsp_running(d))
        return;

    ep_sentinel_poll();

    if (s_dsp_ack_count < 0)
        dsp_ack_init();
    if (!d->ram_ptr)
        return;
    if (s_dsp_ack_auto) {
        uint32_t *slot = dsp_ack_auto_slot(d);
        if (slot && *slot) {
            static int shown;
            if (shown++ < 3)
                fprintf(stderr, "[APU] DSP doorbell (auto): command 0x%08X"
                                " acknowledged\n", *slot);
            *slot = 0;
        }
    }
    for (i = 0; i < s_dsp_ack_count; i++) {
        uint32_t *slot = (uint32_t *)XBOX_HOST(s_dsp_ack[i]);
        if (*slot) {
            static int shown[APU_DSP_ACK_MAX];
            if (shown[i]++ < 3)
                fprintf(stderr, "[APU] DSP doorbell 0x%08X: command 0x%08X"
                                " acknowledged\n", s_dsp_ack[i], *slot);
            *slot = 0;
        }
    }
}

void mcpx_apu_dsp_init(MCPXAPUState *d)
{
    /* The doorbell ack's state is file-static, so it outlives an instance:
     * a GP the last instance held in reset would leave this one's ack
     * paused, and the RECOMP_APU_DSP_ACK setting would never be read again.
     * Start from what a fresh process has. */
    s_dsp_ack_count = -1;                  /* re-read on the first poll */
    s_dsp_ack_auto = 0;
    s_dsp_ack_auto_page = 0;

    mcpx_apu_gpep_init(d);

}

/* Called after the frame thread is joined. Only mcpx_apu_reset_locked
 * (currently uncalled) reads this state, and it would run on that thread.
 * Safe to call twice. */
void mcpx_apu_dsp_finalize(MCPXAPUState *d)
{
    free(d->gp.dsp);
    free(d->ep.dsp);
    d->gp.dsp = NULL;
    d->ep.dsp = NULL;
}

void mcpx_apu_update_dsp_preference(MCPXAPUState *d)
{
    /* In the real xemu, this reads settings to decide whether
     * GP/EP should run in realtime or cached mode. We ignore it. */
    (void)d;
}

int apu_env_on(const char *name);   /* apu_core.c */

/* RECOMP_APU_DSP_DUMP=<dir> (diagnosis): what the title gave the DSPs, at
 * 60 and 150 s of audio: gp-N.bin and ep-N.bin (each DSP's 64 KB window: X,
 * mixbuf, Y, program memory, reset), regs-N.bin, and the pages their
 * scatter-gather tables map. It holds the game's code: never in git. */
static void dsp_dump(MCPXAPUState *d)
{
    static int on = -1;
    static unsigned frames, n;
    static const char *dir;
    char path[600];
    FILE *f;
    int i;
    if (on < 0) {
        dir = getenv("RECOMP_APU_DSP_DUMP");
        on = dir && *dir;
    }
    if (!on || (++frames != 1500u * 60u && frames != 1500u * 150u))
        return;
    n++;
    for (i = 0; i < 2; i++) {
        uint32_t sge = d->regs[i ? NV_PAPU_EPSADDR : NV_PAPU_GPSADDR];
        uint32_t max = d->regs[i ? NV_PAPU_EPSMAXSGE : NV_PAPU_GPSMAXSGE], k;
        const uint32_t *win = (const uint32_t *)XBOX_HOST(i ? 0xFE850000u : 0xFE830000u);
        snprintf(path, sizeof path, "%s/%s-%u.bin", dir, i ? "ep" : "gp", n);
        if ((f = fopen(path, "wb")) != NULL) { fwrite(win, 1, 0xF000, f); fclose(f); }
        snprintf(path, sizeof path, "%s/%s-scratch-%u.bin", dir, i ? "ep" : "gp", n);
        if (sge && (f = fopen(path, "wb")) != NULL) {
            for (k = 0; k <= max && k < 256; k++) {
                uint32_t page = *(const uint32_t *)mcpx_apu_phys(sge + k * 8);
                if (!page) break;
                fwrite(mcpx_apu_phys(page), 1, 0x1000, f);
            }
            fclose(f);
        }
        fprintf(stderr, "[APU] %s dump %u: reset word %08X, scratch table %08X, last entry %u\n",
                i ? "EP" : "GP", n, mcpx_apu_dsp_reg_read(i ? 0x5FFFC : 0x3FFFC), sge, max);
    }
    snprintf(path, sizeof path, "%s/regs-%u.bin", dir, n);
    if ((f = fopen(path, "wb")) != NULL) { fwrite(d->regs, 1, sizeof d->regs, f); fclose(f); }
}

void mcpx_apu_dsp_frame(MCPXAPUState *d,
                         float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME])
{
    dsp_dump(d);
    if (mcpx_apu_gpep_frame(d, mixbins))
        return;

    /* Bypass DSP: take mixbin 0 (front-left) and mixbin 1 (front-right)
     * and write them directly to the monitor frame buffer as the final
     * EP output.
     *
     * The Xbox DirectSound typically routes:
     *   Mixbin 0 = Front Left
     *   Mixbin 1 = Front Right
     *   Mixbin 2 = Center (often unused in stereo)
     *   Mixbin 3 = LFE
     *   Mixbin 4-5 = Rear L/R
     *
     * For stereo output, bins 0 and 1 are what we want.
     */

    int off = (d->ep_frame_div % 8) * NUM_SAMPLES_PER_FRAME;

    if (d->monitor.point != MCPX_APU_DEBUG_MON_VP) {
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            /* Bins 2..31 used to be computed and then dropped on the floor.
             * On hardware the GP and EP mix the submixes down; here they are
             * stubs, so thirty of thirty-two bins were discarded every frame
             * with no counter anywhere to say so.
             *
             * Measured on Jet Set Radio Future, one 200 s gameplay run, with
             * a positive control moving beside it:
             *
             *     [APU-BIN] 2D heard=557466 lost=0
             *               3D heard=0      lost=377768
             *               lost by bin: 6,7,8,9,10
             *
             * 557,466 music voice-frames heard and none lost; 377,768 effect
             * voice-frames produced correctly and thrown away. The title's 3D
             * positional voices -- its sound effects -- are routed to bins 6
             * to 10 by the guest's own V0BIN..V3BIN, and music on 2D voices
             * lands in bins 0 and 1, which is why the music was always
             * audible and no effect ever was. Every instrument upstream of
             * this line read healthy.
             *
             * Gating the HRTF submix override was tried first and did not fix
             * it, so the defect is the width of this mixdown and nothing else.
             *
             * Even bins left, odd bins right, which preserves the stereo
             * pairing the guest set up -- bins 6/7 and 8/9 arrive with matched
             * counts. This is not what a real EP does; it is the cheapest
             * mixdown that stops discarding audio. */
            float left, right;
            /* h2nx: by the bins' meaning on the Xbox (DSMIXBIN_*): 0 front
             * left, 1 front right, 2 centre and 3 LFE to both, 4/5 rear, 6-9
             * the crosstalk pairs (left even, right odd), 10 the I3DL2 reverb
             * send and 11-30 the effect sends -- mono inputs of effects the
             * DSP would run, here heard dry from both sides -- and 31, the
             * multipass voices' input, not at all. Even/odd for every bin put
             * Halo 2's radio voices (effect send 13 only) in the right ear
             * alone. RECOMP_APU_MIXDOWN_PARITY=1: even left, odd right, all 32. */
            static int parity = -1;
            static float wl[NUM_MIXBINS], wr[NUM_MIXBINS];
            if (parity < 0) {
                parity = apu_env_on("RECOMP_APU_MIXDOWN_PARITY") > 0;
                for (int b = 0; b < NUM_MIXBINS; ++b) {
                    if (parity) { wl[b] = (b & 1) ? 0.0f : 1.0f; wr[b] = (b & 1) ? 1.0f : 0.0f; }
                    else if (b == 2 || b == 3 || (b >= 10 && b <= 30)) wl[b] = wr[b] = 0.7071f;
                    else if (b == 31) wl[b] = wr[b] = 0.0f;
                    else { wl[b] = (b & 1) ? 0.0f : 1.0f; wr[b] = (b & 1) ? 1.0f : 0.0f; }
                }
            }
            if (mcpx_apu_mixdown_all()) {
                left = 0.0f;
                right = 0.0f;
                for (int b = 0; b < NUM_MIXBINS; ++b) {
                    left  += wl[b] * mixbins[b][i];
                    right += wr[b] * mixbins[b][i];
                }
            } else {
                left = mixbins[0][i];
                right = mixbins[1][i];
            }
            /* Clamp to [-1, 1] range */
            if (left > 1.0f) left = 1.0f;
            if (left < -1.0f) left = -1.0f;
            if (right > 1.0f) right = 1.0f;
            if (right < -1.0f) right = -1.0f;

            /* Convert to 16-bit and write (not accumulate) into frame buffer.
             * Each of the 8 sub-frames writes its own 32-sample slice. */
            d->monitor.frame_buf[off + i][0] = (int16_t)(left * 32767.0f);
            d->monitor.frame_buf[off + i][1] = (int16_t)(right * 32767.0f);
        }
    }

    g_dbg.gp.cycles = 0;
    g_dbg.ep.cycles = 0;
}
