/*
 * MCPX APU Voice Processor - Standalone extraction from xemu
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

#include "apu_state.h"
#include "apu.h"
#include "fpconv.h"
#include <time.h>

/* RECOMP_APU_HRTF_EXACT=1: the HRTF's per-sample smoothing (apu_state.h) */
int g_apu_hrtf_exact;

/* RECOMP_PERF: an [APU-COST] line about once a second -- the VP's time
 * a frame and the HRTF's share, voices and 3D voices a frame. */
static int s_cost_on = -1;
static uint64_t s_cost_frames, s_cost_ns, s_cost_voices, s_cost_3d, s_cost_settled, s_cost_lowpass, s_cost_mixes, s_cost_silent;
static uint64_t cost_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* #define DEBUG_MCPX */

#ifdef DEBUG_MCPX
#define DPRINTF(fmt, ...) fprintf(stderr, fmt, ## __VA_ARGS__)
#else
#define DPRINTF(fmt, ...) do { } while (0)
#endif

/* ============================================================
 * Voice list register table
 * ============================================================ */

static const struct {
    hwaddr top, current, next;
} voice_list_regs[] = {
    { NV_PAPU_TVL2D, NV_PAPU_CVL2D, NV_PAPU_NVL2D }, /* 2D */
    { NV_PAPU_TVL3D, NV_PAPU_CVL3D, NV_PAPU_NVL3D }, /* 3D */
    { NV_PAPU_TVLMP, NV_PAPU_CVLMP, NV_PAPU_NVLMP }, /* MP */
};

/* ============================================================
 * Notify status helper
 * ============================================================ */

static void set_notify_status(MCPXAPUState *d, uint32_t v, int notifier,
                              int status)
{
    hwaddr notify_offset = d->regs[NV_PAPU_FENADDR];
    notify_offset += 16 * (MCPX_HW_NOTIFIER_BASE_OFFSET +
                           v * MCPX_HW_NOTIFIER_COUNT + notifier);
    notify_offset += 15;

    stb_phys(address_space_memory, notify_offset, (uint8_t)status);
    stb_phys(address_space_memory, notify_offset - 1, 1);

    qatomic_or(&d->regs[NV_PAPU_ISTS],
               NV_PAPU_ISTS_FEVINTSTS | NV_PAPU_ISTS_FENINTSTS);
    d->set_irq = true;
}

/* ============================================================
 * Filter helpers
 * ============================================================ */

static void voice_reset_filters(MCPXAPUState *d, uint16_t v)
{
    assert(v < MCPX_HW_MAX_VOICES);
#ifdef APU_VP_REF
    extern int *apu_ref_reset;
    apu_ref_reset[v] = 1;
#endif
    memset(&d->vp.filters[v].svf, 0, sizeof(d->vp.filters[v].svf));
    memset(&d->vp.filters[v].bq_z, 0, sizeof(d->vp.filters[v].bq_z));
    d->vp.filters[v].bq_key[0] = d->vp.filters[v].bq_key[1] = -1;
    d->vp.filters[v].gain_valid = false;     /* a new voice starts at its level */
    hrtf_filter_clear_history(&d->vp.filters[v].hrtf);
    if (d->vp.filters[v].resampler) {
        src_reset(d->vp.filters[v].resampler);
    }
    d->vp.filters[v].rs_have = 0;
}

static bool voice_should_mute(uint16_t v)
{
    bool m = (g_dbg_voice_monitor >= 0) && (v != g_dbg_voice_monitor);
    return m || mcpx_apu_debug_is_muted(v);
}

/* ============================================================
 * Utility functions
 * ============================================================ */

static float clampf(float v, float mn, float mx)
{
    if (v < mn) return mn;
    if (v > mx) return mx;
    return v;
}

/* h2nx: a table, not powf -- eight a voice a frame, with 60-120 voices
 * in Halo 2 combat, was a noticeable part of the VP on the Switch. The
 * volume is 12 bits, so the table is exact. */
static float attenuate(uint16_t vol)
{
    static float tab[4096];
    static int made;
    if (!made) {
        for (int i = 0; i < 4096; i++)
            tab[i] = (i == 0xFFF) ? 0.0f : powf(10.0f, i / (64.0f * -20.0f));
        made = 1;
    }
    return tab[vol & 0xFFF];
}

/* ============================================================
 * Voice register accessors (read/write voice struct in RAM)
 * ============================================================ */

/* h2nx: the voice array's host address, when the whole array is one
 * host range (checked page by page in mcpx_apu_vp_frame, and again each
 * second). Every voice register access went through mcpx_apu_phys and its
 * lookups -- dozens a voice a frame. A voice's own registers never cross a
 * page (128 bytes, aligned), so voice_reg(d, v, 0) points at all of them. */
static hwaddr s_vhost_key = (hwaddr)-1;
static uint8_t *s_vhost;

static void voice_array_check(MCPXAPUState *d)
{
    static unsigned frames;
    hwaddr base = d->regs[NV_PAPU_VPVADDR];
    if (base == s_vhost_key && (++frames % 1500))
        return;
    uint8_t *h0 = mcpx_apu_phys(base);
    size_t span = (size_t)MCPX_HW_MAX_VOICES * NV_PAVS_SIZE;
    int ok = h0 != NULL;
    for (size_t o = TARGET_PAGE_SIZE - (base % TARGET_PAGE_SIZE); ok && o < span; o += TARGET_PAGE_SIZE)
        ok = mcpx_apu_phys(base + o) == h0 + o;
    if (ok)
        ok = mcpx_apu_phys(base + span - 4) == h0 + span - 4;
    s_vhost = ok ? h0 : NULL;
    s_vhost_key = base;
}

static inline uint32_t *voice_reg(MCPXAPUState *d, uint16_t voice_handle, hwaddr offset)
{
    hwaddr base = d->regs[NV_PAPU_VPVADDR];
    uint8_t *h = s_vhost;
    if (h && base == s_vhost_key && voice_handle < MCPX_HW_MAX_VOICES)
        return (uint32_t *)(h + (size_t)voice_handle * NV_PAVS_SIZE + offset);
    return (uint32_t *)mcpx_apu_phys(base + voice_handle * NV_PAVS_SIZE + offset);
}

static uint32_t voice_get_mask(MCPXAPUState *d, uint16_t voice_handle,
                               hwaddr offset, uint32_t mask)
{
    return (*voice_reg(d, voice_handle, offset) & mask) >> ctz32(mask);
}

static void voice_set_mask(MCPXAPUState *d, uint16_t voice_handle,
                           hwaddr offset, uint32_t mask, uint32_t val)
{
    uint32_t *p = voice_reg(d, voice_handle, offset);
    *p = (*p & ~mask) | ((val << ctz32(mask)) & mask);
}

/* ============================================================
 * Voice off / lock
 * ============================================================ */

static void voice_off(MCPXAPUState *d, uint16_t v)
{
    voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE,
                   NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE, 0);

    bool stream = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT,
                                 NV_PAVS_VOICE_CFG_FMT_DATA_TYPE) != 0;
    int notifier = MCPX_HW_NOTIFIER_SSLA_DONE;
    if (stream) {
        assert(v < MCPX_HW_MAX_VOICES);
        assert(d->vp.ssl[v].ssl_index <= 1);
        notifier += d->vp.ssl[v].ssl_index;
    }
    set_notify_status(d, v, notifier, NV1BA0_NOTIFICATION_STATUS_DONE_SUCCESS);
}

/* Per voice, as in xemu. A title's VOICE_LOCK arrives on its own thread while
 * the frame thread holds d->lock across every voice of a frame, so taking
 * d->lock here made each lock wait out the whole frame. The title only has to
 * wait while the voice processor is working on the voice it locks. */
static void voice_spin_lock(MCPXAPUState *d, uint16_t v)
{
    /* h2nx: in line, and with the order a lock needs (it is taken for
     * every voice of every frame) */
#if defined(_MSC_VER)
    while (InterlockedCompareExchange(&d->vp.voice_spin[v], 1, 0))
        SwitchToThread();
#else
    LONG was = 0;
    while (!__atomic_compare_exchange_n(&d->vp.voice_spin[v], &was, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        was = 0;
        SwitchToThread();
    }
#endif
}

static void voice_spin_unlock(MCPXAPUState *d, uint16_t v)
{
#if defined(_MSC_VER)
    InterlockedExchange(&d->vp.voice_spin[v], 0);
#else
    __atomic_store_n(&d->vp.voice_spin[v], 0, __ATOMIC_RELEASE);
#endif
}

static void voice_lock(MCPXAPUState *d, uint16_t v, bool lock)
{
    assert(v < MCPX_HW_MAX_VOICES);
    voice_spin_lock(d, v);
    d->vp.voice_locked[v] = lock;
    voice_spin_unlock(d, v);
    qemu_cond_signal(&d->cond);
}

static bool is_voice_locked(MCPXAPUState *d, uint16_t v)
{
    assert(v < MCPX_HW_MAX_VOICES);
    return d->vp.voice_locked[v] != 0;
}

/* ============================================================
 * HRIR coefficient setter
 * ============================================================ */

/* h2nx: the taps are sign and magnitude (bit 7, bits 0-6), where xemu
 * reads two's complement. Halo 2's 120 filters in Outskirts, read both ways:
 * as two's complement 60 are upside down, their negative taps are five
 * times the size of their positive ones and the tails jump to near full
 * scale; as sign and magnitude none are, the sizes match and the tails
 * die away (docs/SWITCH.md, 2026-12-09). RECOMP_APU_HRTF_TWOS=1: as xemu. */
static void set_hrir_coeff_tar(MCPXAPUState *d, int channel, int coeff_idx,
                               int8_t value)
{
    static int twos = -1;
    int entry = d->vp.hrtf.current_entry;
    float v;
    if (twos < 0)
        twos = apu_env_on("RECOMP_APU_HRTF_TWOS");
    v = twos ? int8_to_float(value)
             : ((uint8_t)value & 0x80) ? -(float)((uint8_t)value & 0x7F) / 128.0f
                                       : (float)value / 128.0f;
    d->vp.hrtf.entries[entry].hrir[channel][coeff_idx] = v;
}

/* ============================================================
 * Front-End method dispatch
 * ============================================================ */

/* RECOMP_APU_ROUTE also traces stream feeding: each SSL the title hands a
 * voice (segments and their total samples), and each time a stream voice
 * runs dry, stamped in ms. Capped at 4000 lines. */
static int s_ssl_min_voice;
static int ssl_trace_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *m = getenv("RECOMP_APU_SSL_MIN_VOICE");
        on = apu_env_on("RECOMP_APU_ROUTE");
        s_ssl_min_voice = m ? atoi(m) : 0;
    }
    return on;
}
static unsigned s_ssl_lines;
static void ssl_trace(MCPXAPUState *d, const char *what, int v, int ssl)
{
    unsigned samples = 0;
    int base, count, i;
    static uint16_t per_voice[MCPX_HW_MAX_VOICES];
    if (!ssl_trace_on() || s_ssl_lines >= 8000 || v < s_ssl_min_voice
        || v >= MCPX_HW_MAX_VOICES || per_voice[v] >= 3000) return;
    per_voice[v]++;
    s_ssl_lines++;
    base = d->vp.ssl[v].base[ssl];
    count = d->vp.ssl[v].count[ssl];
    for (i = 0; i < count; i++) {
        hwaddr a = d->regs[NV_PAPU_VPSSLADDR] + (hwaddr)(base + i) * 8;
        samples += (ldl_le_phys(address_space_memory, a + 4) & 0xffff) + 1;
    }
    {
        /* Loudness of the first segment's data as handed over (16-bit). */
        int peak = 0;
        uint32_t nz = 0;
        if (count > 0) {
            hwaddr a = d->regs[NV_PAPU_VPSSLADDR] + (hwaddr)base * 8;
            uint32_t off = ldl_le_phys(address_space_memory, a);
            uint32_t len = (ldl_le_phys(address_space_memory, a + 4) & 0xffff) + 1;
            const int16_t *s = (const int16_t *)mcpx_apu_phys(off);
            for (uint32_t k = 0; s && k < len && k < 4096; k++) {
                int x = s[k] < 0 ? -s[k] : s[k];
                if (x > peak) peak = x;
                if (x > 8) nz++;
            }
            fprintf(stderr, "[APU-SSL] %lu ms v=%d data off=%08X peak=%d loud=%u/%u\n",
                    (unsigned long)GetTickCount(), v, off, peak, nz, len);
        }
    }
    fprintf(stderr, "[APU-SSL] %lu ms v=%d %s ssl=%d base=%d count=%d samples=%u"
            " playing=%d/%d\n", (unsigned long)GetTickCount(), v, what, ssl, base,
            count, samples, d->vp.ssl[v].ssl_index, d->vp.ssl[v].ssl_seg);
}

static void fe_method(MCPXAPUState *d, uint32_t method, uint32_t argument)
{
    unsigned int slot;

    d->regs[NV_PAPU_FEDECMETH] = method;
    d->regs[NV_PAPU_FEDECPARAM] = argument;
    unsigned int selected_handle, list;

    switch (method) {
    case NV1BA0_PIO_VOICE_LOCK:
        voice_lock(d, (uint16_t)d->regs[NV_PAPU_FECV], argument & 1);
        break;

    case NV1BA0_PIO_SET_ANTECEDENT_VOICE:
        d->regs[NV_PAPU_FEAV] = argument;
        break;

    case NV1BA0_PIO_VOICE_ON: {
        selected_handle = argument & NV1BA0_PIO_VOICE_ON_HANDLE;

        bool locked = is_voice_locked(d, (uint16_t)selected_handle);
        if (!locked) voice_lock(d, (uint16_t)selected_handle, true);

        list = GET_MASK(d->regs[NV_PAPU_FEAV], NV_PAPU_FEAV_LST);
        if (list != NV1BA0_PIO_SET_ANTECEDENT_VOICE_LIST_INHERIT) {
            unsigned int top_reg = voice_list_regs[list - 1].top;
            voice_set_mask(d, (uint16_t)selected_handle,
                           NV_PAVS_VOICE_TAR_PITCH_LINK,
                           NV_PAVS_VOICE_TAR_PITCH_LINK_NEXT_VOICE_HANDLE,
                           d->regs[top_reg]);
            d->regs[top_reg] = selected_handle;
        } else {
            unsigned int antecedent_voice =
                GET_MASK(d->regs[NV_PAPU_FEAV], NV_PAPU_FEAV_VALUE);
            assert(antecedent_voice != 0xFFFF);

            uint32_t next_handle = voice_get_mask(
                d, (uint16_t)antecedent_voice, NV_PAVS_VOICE_TAR_PITCH_LINK,
                NV_PAVS_VOICE_TAR_PITCH_LINK_NEXT_VOICE_HANDLE);
            voice_set_mask(d, (uint16_t)selected_handle,
                           NV_PAVS_VOICE_TAR_PITCH_LINK,
                           NV_PAVS_VOICE_TAR_PITCH_LINK_NEXT_VOICE_HANDLE,
                           next_handle);
            voice_set_mask(d, (uint16_t)antecedent_voice,
                           NV_PAVS_VOICE_TAR_PITCH_LINK,
                           NV_PAVS_VOICE_TAR_PITCH_LINK_NEXT_VOICE_HANDLE,
                           selected_handle);
        }

        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_PAR_OFFSET,
                       NV_PAVS_VOICE_PAR_OFFSET_CBO, 0);
        d->vp.ssl[selected_handle].ssl_seg = 0;
        d->vp.ssl[selected_handle].ssl_index = 0;

        unsigned int ea_start = GET_MASK(argument, NV1BA0_PIO_VOICE_ON_ENVA);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_PAR_STATE,
                       NV_PAVS_VOICE_PAR_STATE_EACUR, ea_start);
        if (ea_start == NV_PAVS_VOICE_PAR_STATE_EFCUR_DELAY) {
            uint16_t delay_time =
                (uint16_t)voice_get_mask(d, (uint16_t)selected_handle,
                    NV_PAVS_VOICE_CFG_ENV0, NV_PAVS_VOICE_CFG_ENV0_EA_DELAYTIME);
            voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                           NV_PAVS_VOICE_CUR_ECNT_EACOUNT, delay_time * 16);
        } else if (ea_start == NV_PAVS_VOICE_PAR_STATE_EFCUR_ATTACK) {
            voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                           NV_PAVS_VOICE_CUR_ECNT_EACOUNT, 0);
        } else if (ea_start == NV_PAVS_VOICE_PAR_STATE_EFCUR_HOLD) {
            uint16_t hold_time =
                (uint16_t)voice_get_mask(d, (uint16_t)selected_handle,
                    NV_PAVS_VOICE_CFG_ENVA, NV_PAVS_VOICE_CFG_ENVA_EA_HOLDTIME);
            voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                           NV_PAVS_VOICE_CUR_ECNT_EACOUNT, hold_time * 16);
        }

        unsigned int ef_start = GET_MASK(argument, NV1BA0_PIO_VOICE_ON_ENVF);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_PAR_STATE,
                       NV_PAVS_VOICE_PAR_STATE_EFCUR, ef_start);
        if (ef_start == NV_PAVS_VOICE_PAR_STATE_EFCUR_DELAY) {
            uint16_t delay_time =
                (uint16_t)voice_get_mask(d, (uint16_t)selected_handle,
                    NV_PAVS_VOICE_CFG_ENV1, NV_PAVS_VOICE_CFG_ENV0_EA_DELAYTIME);
            voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                           NV_PAVS_VOICE_CUR_ECNT_EFCOUNT, delay_time * 16);
        } else if (ef_start == NV_PAVS_VOICE_PAR_STATE_EFCUR_ATTACK) {
            voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                           NV_PAVS_VOICE_CUR_ECNT_EFCOUNT, 0);
        } else if (ef_start == NV_PAVS_VOICE_PAR_STATE_EFCUR_HOLD) {
            uint16_t hold_time =
                (uint16_t)voice_get_mask(d, (uint16_t)selected_handle,
                    NV_PAVS_VOICE_CFG_ENVF, NV_PAVS_VOICE_CFG_ENVA_EA_HOLDTIME);
            voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                           NV_PAVS_VOICE_CUR_ECNT_EFCOUNT, hold_time * 16);
        }

        voice_reset_filters(d, (uint16_t)selected_handle);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_PAR_STATE,
                       NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE, 1);

        if (!locked) voice_lock(d, (uint16_t)selected_handle, false);
        break;
    }

    case NV1BA0_PIO_VOICE_RELEASE: {
        selected_handle = argument & NV1BA0_PIO_VOICE_ON_HANDLE;

        bool locked = is_voice_locked(d, (uint16_t)selected_handle);
        if (!locked) voice_lock(d, (uint16_t)selected_handle, true);

        uint16_t rr;
        rr = (uint16_t)voice_get_mask(d, (uint16_t)selected_handle,
            NV_PAVS_VOICE_TAR_LFO_ENV, NV_PAVS_VOICE_TAR_LFO_ENV_EA_RELEASERATE);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                       NV_PAVS_VOICE_CUR_ECNT_EACOUNT, rr * 16);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_PAR_STATE,
                       NV_PAVS_VOICE_PAR_STATE_EACUR,
                       NV_PAVS_VOICE_PAR_STATE_EFCUR_RELEASE);

        rr = (uint16_t)voice_get_mask(d, (uint16_t)selected_handle,
            NV_PAVS_VOICE_CFG_MISC, NV_PAVS_VOICE_CFG_MISC_EF_RELEASERATE);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                       NV_PAVS_VOICE_CUR_ECNT_EFCOUNT, rr * 16);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_PAR_STATE,
                       NV_PAVS_VOICE_PAR_STATE_EFCUR,
                       NV_PAVS_VOICE_PAR_STATE_EFCUR_RELEASE);

        if (!locked) voice_lock(d, (uint16_t)selected_handle, false);
        break;
    }

    case NV1BA0_PIO_VOICE_OFF:
        voice_off(d, (uint16_t)(argument & NV1BA0_PIO_VOICE_OFF_HANDLE));
        break;

    case NV1BA0_PIO_VOICE_PAUSE:
        voice_set_mask(d, (uint16_t)(argument & NV1BA0_PIO_VOICE_PAUSE_HANDLE),
                       NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_PAUSED,
                       (argument & NV1BA0_PIO_VOICE_PAUSE_ACTION) != 0);
        break;

    case NV1BA0_PIO_SET_CURRENT_HRTF_ENTRY:
        d->vp.hrtf.current_entry =
            GET_MASK(argument, NV1BA0_PIO_SET_CURRENT_HRTF_ENTRY_HANDLE);
        break;

    case NV1BA0_PIO_SET_CURRENT_VOICE:
        d->regs[NV_PAPU_FECV] = argument;
        break;

    case NV1BA0_PIO_SET_VOICE_CFG_VBIN:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_VBIN, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_FMT:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_FMT, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_ENV0:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_ENV0, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_ENVA:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_ENVA, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_ENV1:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_ENV1, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_ENVF:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_ENVF, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_MISC:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_MISC, 0xFFFFFFFF, argument);
        break;

    case NV1BA0_PIO_SET_VOICE_TAR_HRTF: {
        int handle = GET_MASK(argument, NV1BA0_PIO_SET_VOICE_TAR_HRTF_HANDLE);
        int current_voice = d->regs[NV_PAPU_FECV];
        voice_set_mask(d, (uint16_t)current_voice,
                       NV_PAVS_VOICE_CFG_HRTF_TARGET,
                       NV_PAVS_VOICE_CFG_HRTF_TARGET_HANDLE, handle);
        if (current_voice < MCPX_HW_MAX_3D_VOICES &&
            handle != HRTF_NULL_HANDLE) {
            assert(handle < HRTF_ENTRY_COUNT);
            {   /* RECOMP_APU_HRTF_DUMP=1 (diagnosis): each different set of taps
                 * a voice selects, the first 60 */
                static int on = -1, said;
                static uint32_t seen[60];
                uint32_t hh = 2166136261u;
                if (on < 0) on = apu_env_on("RECOMP_APU_HRTF_DUMP");
                if (on > 0 && said < 60) {
                    const uint8_t *hb = (const uint8_t *)d->vp.hrtf.entries[handle].hrir;
                    size_t hn;
                    int hs;
                    for (hn = 0; hn < sizeof d->vp.hrtf.entries[handle].hrir; hn++)
                        hh = (hh ^ hb[hn]) * 16777619u;
                    for (hs = 0; hs < said && seen[hs] != hh; hs++)
                        ;
                    if (hs < said) hh = 0;
                }
                if (on > 0 && said < 60 && hh) {
                    int k, ch;
                    seen[said++] = hh;
                    for (ch = 0; ch < 2; ch++) {
                        fprintf(stderr, "[APU-HRTF] voice %d entry %d %s itd %.2f:", current_voice, handle,
                                ch ? "R" : "L", d->vp.hrtf.entries[handle].itd);
                        for (k = 0; k < HRTF_NUM_TAPS; k++)
                            fprintf(stderr, " %.3f", d->vp.hrtf.entries[handle].hrir[ch][k]);
                        fprintf(stderr, "\n");
                    }
                }
            }
            hrtf_filter_set_target_params(&d->vp.filters[current_voice].hrtf,
                                          d->vp.hrtf.entries[handle].hrir,
                                          d->vp.hrtf.entries[handle].itd);
        }
        break;
    }

    case NV1BA0_PIO_SET_VOICE_TAR_VOLA:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_VOLA, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_TAR_VOLB:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_VOLB, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_TAR_VOLC:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_VOLC, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_LFO_ENV:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_LFO_ENV, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_TAR_FCA:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_FCA, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_TAR_FCB:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_FCB, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_TAR_PITCH:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_PITCH_LINK,
                       NV_PAVS_VOICE_TAR_PITCH_LINK_PITCH,
                       (argument & NV1BA0_PIO_SET_VOICE_TAR_PITCH_STEP) >> 16);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_BUF_BASE:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CUR_PSL_START,
                       NV_PAVS_VOICE_CUR_PSL_START_BA, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_BUF_LBO:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CUR_PSH_SAMPLE,
                       NV_PAVS_VOICE_CUR_PSH_SAMPLE_LBO, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_BUF_CBO:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_PAR_OFFSET,
                       NV_PAVS_VOICE_PAR_OFFSET_CBO, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_BUF_EBO:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_PAR_NEXT,
                       NV_PAVS_VOICE_PAR_NEXT_EBO, argument);
        break;

    case NV1BA0_PIO_SET_CURRENT_INBUF_SGE:
        d->vp.inbuf_sge_handle = argument & NV1BA0_PIO_SET_CURRENT_INBUF_SGE_HANDLE;
        break;

    case NV1BA0_PIO_SET_CURRENT_INBUF_SGE_OFFSET: {
        hwaddr sge_address =
            d->regs[NV_PAPU_VPSGEADDR] + d->vp.inbuf_sge_handle * 8;
        stl_le_phys(address_space_memory, sge_address,
                    argument & NV1BA0_PIO_SET_CURRENT_INBUF_SGE_OFFSET_PARAMETER);
        break;
    }

    case NV1BA0_PIO_SET_CURRENT_OUTBUF_SGE:
        d->vp.outbuf_sge_handle =
            argument & NV1BA0_PIO_SET_CURRENT_OUTBUF_SGE_HANDLE;
        break;

    case NV1BA0_PIO_SET_CURRENT_OUTBUF_SGE_OFFSET: {
        hwaddr sge_address =
            d->regs[NV_PAPU_VPSGEADDR] + d->vp.outbuf_sge_handle * 8;
        stl_le_phys(address_space_memory, sge_address,
                    argument & NV1BA0_PIO_SET_CURRENT_OUTBUF_SGE_OFFSET_PARAMETER);
        break;
    }

    case NV1BA0_PIO_SET_VOICE_SSL_A: {
        int ssl = 0;
        int current_voice = d->regs[NV_PAPU_FECV];
        assert(current_voice < MCPX_HW_MAX_VOICES);
        d->vp.ssl[current_voice].base[ssl] =
            GET_MASK(argument, NV1BA0_PIO_SET_VOICE_SSL_A_BASE);
        d->vp.ssl[current_voice].count[ssl] =
            (uint8_t)GET_MASK(argument, NV1BA0_PIO_SET_VOICE_SSL_A_COUNT);
        ssl_trace(d, "set", current_voice, ssl);
        break;
    }
    case NV1BA0_PIO_SET_VOICE_SSL_B: {
        int ssl = 1;
        int current_voice = d->regs[NV_PAPU_FECV];
        assert(current_voice < MCPX_HW_MAX_VOICES);
        d->vp.ssl[current_voice].base[ssl] =
            GET_MASK(argument, NV1BA0_PIO_SET_VOICE_SSL_A_BASE);
        d->vp.ssl[current_voice].count[ssl] =
            (uint8_t)GET_MASK(argument, NV1BA0_PIO_SET_VOICE_SSL_A_COUNT);
        ssl_trace(d, "set", current_voice, ssl);
        break;
    }

    case NV1BA0_PIO_SET_CURRENT_SSL: {
        assert((argument & 0x3f) == 0);
        assert(argument < (MCPX_HW_MAX_SSL_PRDS * NV_PSGE_SIZE));
        d->vp.ssl_base_page = argument;
        break;
    }

    case NV1BA0_PIO_SET_HRTF_SUBMIXES:
        d->vp.hrtf_submix[0] = (uint8_t)((argument >> 0) & 0x1f);
        d->vp.hrtf_submix[1] = (uint8_t)((argument >> 8) & 0x1f);
        d->vp.hrtf_submix[2] = (uint8_t)((argument >> 16) & 0x1f);
        d->vp.hrtf_submix[3] = (uint8_t)((argument >> 24) & 0x1f);
        break;

    case NV1BA0_PIO_SET_HRTF_HEADROOM:
        d->vp.hrtf_headroom = (uint8_t)(argument & NV1BA0_PIO_SET_HRTF_HEADROOM_AMOUNT);
        fprintf(stderr, "[APU] HRTF headroom %u (the HRTF submix bins a voice under 64 sends to are divided by 2^this)\n",
                (unsigned)d->vp.hrtf_headroom);
        break;

    case SE2FE_IDLE_VOICE:
        if (d->regs[NV_PAPU_FETFORCE1] & NV_PAPU_FETFORCE1_SE2FE_IDLE_VOICE) {
            d->regs[NV_PAPU_FECTL] &= ~NV_PAPU_FECTL_FEMETHMODE;
            d->regs[NV_PAPU_FECTL] |= NV_PAPU_FECTL_FEMETHMODE_TRAPPED;
            d->regs[NV_PAPU_FECTL] &= ~NV_PAPU_FECTL_FETRAPREASON;
            d->regs[NV_PAPU_FECTL] |= NV_PAPU_FECTL_FETRAPREASON_REQUESTED;
            /* Latched here, once per trap; update_irq no longer re-derives
             * it from FECTL (see there). */
            qatomic_or(&d->regs[NV_PAPU_ISTS], NV_PAPU_ISTS_FETINTSTS);
            d->set_irq = true;
            apu_irq_stats.traps++;
        }
        break;

    default:
        /* Handle range-based cases that can't use case ranges in MSVC */
        if (method >= NV1BA0_PIO_SET_HRIR && method < NV1BA0_PIO_SET_HRIR_X) {
            assert(d->vp.hrtf.current_entry < HRTF_ENTRY_COUNT);
            slot = (method - NV1BA0_PIO_SET_HRIR) / 4;
            int8_t left0 = (int8_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_LEFT0);
            int8_t right0 = (int8_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_RIGHT0);
            int8_t left1 = (int8_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_LEFT1);
            int8_t right1 = (int8_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_RIGHT1);
            int coeff_idx = slot * 2;
            set_hrir_coeff_tar(d, 0, coeff_idx, left0);
            set_hrir_coeff_tar(d, 1, coeff_idx, right0);
            set_hrir_coeff_tar(d, 0, coeff_idx + 1, left1);
            set_hrir_coeff_tar(d, 1, coeff_idx + 1, right1);
        } else if (method == NV1BA0_PIO_SET_HRIR_X) {
            assert(d->vp.hrtf.current_entry < HRTF_ENTRY_COUNT);
            int8_t left30 = (int8_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_X_LEFT30);
            int8_t right30 = (int8_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_X_RIGHT30);
            int16_t itd = (int16_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_X_ITD);
            set_hrir_coeff_tar(d, 0, 30, left30);
            set_hrir_coeff_tar(d, 1, 30, right30);
            d->vp.hrtf.entries[d->vp.hrtf.current_entry].itd = s6p9_to_float(itd);
        } else if (method >= NV1BA0_PIO_SET_SSL_SEGMENT_OFFSET &&
                   method < NV1BA0_PIO_SET_SSL_SEGMENT_LENGTH + 8 * 64) {
            assert((method & 0x3) == 0);
            hwaddr addr = d->regs[NV_PAPU_VPSSLADDR]
                          + (d->vp.ssl_base_page * 8)
                          + (method - NV1BA0_PIO_SET_SSL_SEGMENT_OFFSET);
            stl_le_phys(address_space_memory, addr, argument);
        } else if (method >= NV1BA0_PIO_SET_SUBMIX_HEADROOM &&
                   method <= NV1BA0_PIO_SET_SUBMIX_HEADROOM + 4 * (NUM_MIXBINS - 1)) {
            assert((method & 3) == 0);
            slot = (method - NV1BA0_PIO_SET_SUBMIX_HEADROOM) / 4;
            d->vp.submix_headroom[slot] =
                (uint8_t)(argument & NV1BA0_PIO_SET_SUBMIX_HEADROOM_AMOUNT);
            fprintf(stderr, "[APU] submix headroom bin %d: %u\n", slot, (unsigned)d->vp.submix_headroom[slot]);
        } else if ((method >= NV1BA0_PIO_SET_OUTBUF_BA &&
                    method < NV1BA0_PIO_SET_OUTBUF_BA + 32) ||
                   (method >= NV1BA0_PIO_SET_OUTBUF_LEN &&
                    method < NV1BA0_PIO_SET_OUTBUF_LEN + 32)) {
            /* Outbuf base/length - ignore for now */
        } else {
            /* Unknown method - silently ignore */
            DPRINTF("Unknown FE method: 0x%08X arg=0x%08X\n", method, argument);
        }
        break;
    }
}

/* ============================================================
 * VP MMIO read/write (exposed to apu_core.c)
 * ============================================================ */

uint64_t mcpx_apu_vp_read(void *opaque, hwaddr addr, unsigned int size)
{
    (void)opaque; (void)size;

    switch (addr) {
    case NV1BA0_PIO_FREE:
        return 0x80; /* Always pretend queue is empty */
    default:
        break;
    }
    return 0;
}

void mcpx_apu_vp_write(void *opaque, hwaddr addr, uint64_t val,
                        unsigned int size)
{
    MCPXAPUState *d = (MCPXAPUState *)opaque;
    (void)size;

    /* Dispatch known methods through fe_method */
    fe_method(d, (uint32_t)addr, (uint32_t)val);
}

/* ============================================================
 * SGE data pointer resolution
 * ============================================================ */

/* h2nx: each voice's last decoded ADPCM block (voice_get_samples), for
 * blocks of up to 72 bytes (one 36-byte block of stereo, two of mono). */
#define ADPCM_CACHE_BYTES 72
struct AdpcmCache {
    uint64_t key;
    uint32_t bytes;
    uint8_t  raw[ADPCM_CACHE_BYTES];
    int16_t  dec[65 * 2 * 2];
};
static struct AdpcmCache s_adc[MCPX_HW_MAX_VOICES];

static hwaddr get_data_ptr(hwaddr sge_base, unsigned int max_sge, uint32_t addr)
{
    unsigned int entry = addr / TARGET_PAGE_SIZE;
    assert(entry <= max_sge);
    uint32_t prd_address = *(const uint32_t *)mcpx_apu_phys_ft(sge_base + entry * 4 * 2);
    return prd_address + addr % TARGET_PAGE_SIZE;
}

/* ============================================================
 * Envelope processing
 * ============================================================ */

static float voice_step_envelope(MCPXAPUState *d, uint16_t v, uint32_t reg_0,
                           uint32_t reg_a, uint32_t rr_reg, uint32_t rr_mask,
                           uint32_t lvl_reg, uint32_t lvl_mask,
                           uint32_t count_mask, uint32_t cur_mask)
{
    uint8_t cur = (uint8_t)voice_get_mask(d, v, NV_PAVS_VOICE_PAR_STATE, cur_mask);
    switch (cur) {
    case NV_PAVS_VOICE_PAR_STATE_EFCUR_OFF:
        voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, 0);
        voice_set_mask(d, v, lvl_reg, lvl_mask, 0xFF);
        return 1.0f;

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_DELAY: {
        uint16_t count =
            (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask);
        voice_set_mask(d, v, lvl_reg, lvl_mask, 0x00);
        if (count == 0) {
            cur++;
            voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE, cur_mask, cur);
        } else {
            count--;
        }
        voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, count);
        return 0.0f;
    }

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_ATTACK: {
        uint16_t count =
            (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask);
        uint16_t attack_rate =
            (uint16_t)voice_get_mask(d, v, reg_0, NV_PAVS_VOICE_CFG_ENV0_EA_ATTACKRATE);
        float value;
        if (attack_rate == 0) {
            value = 255.0f;
        } else {
            if (count <= (uint32_t)(attack_rate * 16)) {
                value = (count * 0xFF) / (float)(attack_rate * 16);
            } else {
                value = 255.0f;
            }
        }
        voice_set_mask(d, v, lvl_reg, lvl_mask, (uint32_t)value);
        if (count == (uint32_t)(attack_rate * 16)) {
            cur++;
            voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE, cur_mask, cur);
            uint16_t hold_time =
                (uint16_t)voice_get_mask(d, v, reg_a, NV_PAVS_VOICE_CFG_ENVA_EA_HOLDTIME);
            count = hold_time * 16;
        } else {
            count++;
        }
        voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, count);
        return value / 255.0f;
    }

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_HOLD: {
        uint16_t count =
            (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask);
        voice_set_mask(d, v, lvl_reg, lvl_mask, 0xFF);
        if (count == 0) {
            cur++;
            voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE, cur_mask, cur);
            uint16_t decay_rate =
                (uint16_t)voice_get_mask(d, v, reg_a, NV_PAVS_VOICE_CFG_ENVA_EA_DECAYRATE);
            count = decay_rate * 16;
        } else {
            count--;
        }
        voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, count);
        return 1.0f;
    }

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_DECAY: {
        uint16_t count =
            (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask);
        uint16_t decay_rate =
            (uint16_t)voice_get_mask(d, v, reg_a, NV_PAVS_VOICE_CFG_ENVA_EA_DECAYRATE);
        uint8_t sustain_level =
            (uint8_t)voice_get_mask(d, v, reg_a, NV_PAVS_VOICE_CFG_ENVA_EA_SUSTAINLEVEL);
        float value;
        if (decay_rate == 0) {
            value = 0.0f;
        } else {
            value = 255.0f * powf(0.99988799f, (decay_rate * 16 - count) *
                                                   4096.0f / decay_rate);
        }
        if (value <= (sustain_level + 0.2f) || (value > 255.0f)) {
            cur++;
            voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE, cur_mask, cur);
        } else {
            count--;
            voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, count);
            voice_set_mask(d, v, lvl_reg, lvl_mask, (uint32_t)value);
        }
        return value / 255.0f;
    }

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_SUSTAIN: {
        uint8_t sustain_level =
            (uint8_t)voice_get_mask(d, v, reg_a, NV_PAVS_VOICE_CFG_ENVA_EA_SUSTAINLEVEL);
        voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, 0x00);
        voice_set_mask(d, v, lvl_reg, lvl_mask, sustain_level);
        return sustain_level / 255.0f;
    }

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_RELEASE: {
        uint16_t count =
            (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask);
        uint16_t release_rate = (uint16_t)voice_get_mask(d, v, rr_reg, rr_mask);
        if (release_rate == 0) count = 0;
        float value = 0;
        if (count == 0) {
            voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE, cur_mask, ++cur);
        } else {
            float pos = clampf(1 - count / (release_rate * 16.0f), 0, 1);
            uint8_t lvl = (uint8_t)voice_get_mask(d, v, lvl_reg, lvl_mask);
            value = powf((float)M_E, -6.91f * pos) * lvl;
            count--;
            voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, count);
        }
        return value / 255.0f;
    }

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_FORCE_RELEASE:
        if (count_mask == NV_PAVS_VOICE_CUR_ECNT_EACOUNT) {
            voice_off(d, v);
        }
        return 0.0f;

    default:
        fprintf(stderr, "[APU] Unknown envelope state 0x%x\n", cur);
        return 0.0f;
    }
}

/* ============================================================
 * Per-voice source statistics (RECOMP_APU_TRACE)
 *
 * What each voice fed the mixer over the last second: its format word, where
 * its data was read from and how that address resolved, the amplitude
 * envelope and the first two volumes/bins, plus the RMS and zero-crossing
 * rate of the fetched samples. The zero-crossing rate separates music
 * (~0.1-0.2) from white noise (~0.5) without a spectrum, so a voice that
 * reads garbage shows up by itself.
 *
 * RECOMP_APU_VOICE_DUMP=<voice> also writes that voice's fetched samples,
 * before gain, as raw s16 stereo 48 kHz to RECOMP_APU_VOICE_DUMP_FILE
 * (default voice_dump.raw in the working directory).
 * ============================================================ */

struct VpVoiceStat {
    uint32_t frames, zc;
    double   sq;
    float    last, ea, rate;
    uint32_t addr, fmt;
    uint16_t vol0, vol1;
    uint8_t  bin0, bin1;
    const char *cls;
};
static struct VpVoiceStat s_vstat[MCPX_HW_MAX_VOICES];
static int s_vstat_on = -1;
static int s_vdump_voice = -1;      /* -2: every voice, one file each */
static FILE *s_vdump;
static FILE *s_vdump_all[MCPX_HW_MAX_VOICES];
static uint8_t s_vdump_failed[MCPX_HW_MAX_VOICES]; /* open failed: no retry */
static char s_vdump_prefix[512];
static unsigned s_vstat_frames, s_vstat_secs;

static void vp_stat_init(void)
{
    const char *e;
    s_vstat_on = apu_env_on("RECOMP_APU_TRACE");
    e = getenv("RECOMP_APU_VOICE_DUMP");
    if (e && *e) {
        const char *path = getenv("RECOMP_APU_VOICE_DUMP_FILE");
        if (!strcmp(e, "all")) {
            /* RECOMP_APU_VOICE_DUMP=all: <file>.<voice>.raw for each voice
             * that renders anything (voice slots are not stable between
             * runs, so a sound cannot be picked by number in advance). */
            s_vdump_voice = -2;
            snprintf(s_vdump_prefix, sizeof(s_vdump_prefix), "%s",
                     path && *path ? path : "voice_dump");
            fprintf(stderr, "[APU] voice dump: every voice -> %s.<voice>.raw\n",
                    s_vdump_prefix);
            return;
        }
        s_vdump_voice = atoi(e);
        s_vdump = fopen(path && *path ? path : "voice_dump.raw", "wb");
        fprintf(stderr, "[APU] voice dump: voice %d -> %s\n", s_vdump_voice,
                s_vdump ? (path && *path ? path : "voice_dump.raw") : "(open failed)");
    }
}

#if defined(__GNUC__)
#define VP_DIAG __attribute__((noinline, cold))     /* a diagnosis switch's work */
#else
#define VP_DIAG
#endif
static VP_DIAG void vp_stat_samples(uint32_t v, const float samples[][2], int n,
                            hwaddr first_addr, uint32_t fmt)
{
    struct VpVoiceStat *s = &s_vstat[v];
    if (s_vstat_on < 0) vp_stat_init();
    if (!s_vstat_on && (int)v != s_vdump_voice && s_vdump_voice != -2) return;
    if (n <= 0) return;
    if (s->frames == 0) {
        s->addr = (uint32_t)first_addr;
        s->cls = mcpx_apu_phys_class(first_addr);
        s->fmt = fmt;
    }
    for (int i = 0; i < n; i++) {
        float x = samples[i][0];
        s->sq += (double)x * x;
        if ((x < 0) != (s->last < 0)) s->zc++;
        s->last = x;
    }
    s->frames += (uint32_t)n;
    if (s_vdump_voice == -2 && !s_vdump_all[v] && !s_vdump_failed[v]) {
        char name[600];
        snprintf(name, sizeof(name), "%s.%u.raw", s_vdump_prefix, (unsigned)v);
        s_vdump_all[v] = fopen(name, "wb");
        s_vdump_failed[v] = s_vdump_all[v] == NULL;
    }
    {
        FILE *df = s_vdump_voice == -2 ? s_vdump_all[v]
                 : (int)v == s_vdump_voice ? s_vdump : NULL;
        int16_t out[NUM_SAMPLES_PER_FRAME * 2];
        int m = n < NUM_SAMPLES_PER_FRAME ? n : NUM_SAMPLES_PER_FRAME;
        if (!df)
            return;
        for (int i = 0; i < m; i++) {
            for (int c = 0; c < 2; c++) {
                float x = samples[i][c] * 32767.0f;
                if (x > 32767.0f) x = 32767.0f;
                if (x < -32768.0f) x = -32768.0f;
                out[2 * i + c] = (int16_t)x;
            }
        }
        fwrite(out, sizeof(int16_t) * 2, (size_t)m, df);
    }
}

static VP_DIAG void vp_stat_report_now(void)
{
    if (++s_vstat_frames % 1500) return;
    /* Flush the dumps once a second, trace or not: a watchdog _exit or a
     * crash skips the stdio buffers. */
    if (s_vdump) fflush(s_vdump);
    for (unsigned v = 0; v < MCPX_HW_MAX_VOICES; v++)
        if (s_vdump_all[v]) fflush(s_vdump_all[v]);
    if (s_vstat_on <= 0) return;
    s_vstat_secs++;
    for (unsigned v = 0; v < MCPX_HW_MAX_VOICES; v++) {
        struct VpVoiceStat *s = &s_vstat[v];
        if (!s->frames) continue;
        fprintf(stderr, "[APU-VSTAT] t=%us v=%u fmt=%08X stream=%u st=%u ss=%u cs=%u spb=%u"
                " rate=%.3f ea=%.2f vol=%03X/%03X bin=%u/%u addr=%08X %s"
                " frames=%u rms=%.0f zcr=%.2f\n",
                s_vstat_secs, v, s->fmt,
                (unsigned)((s->fmt & NV_PAVS_VOICE_CFG_FMT_DATA_TYPE) != 0),
                (unsigned)((s->fmt & NV_PAVS_VOICE_CFG_FMT_STEREO) != 0),
                (unsigned)((s->fmt & NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE) >> ctz32(NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE)),
                (unsigned)((s->fmt & NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE) >> ctz32(NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE)),
                (unsigned)((s->fmt & NV_PAVS_VOICE_CFG_FMT_SAMPLES_PER_BLOCK) >> ctz32(NV_PAVS_VOICE_CFG_FMT_SAMPLES_PER_BLOCK)),
                s->rate, s->ea, s->vol0, s->vol1, s->bin0, s->bin1, s->addr,
                s->cls ? s->cls : "?", s->frames,
                sqrt(s->sq / s->frames) * 32768.0, (double)s->zc / s->frames);
        s->frames = 0; s->zc = 0; s->sq = 0;
    }
}

/* ============================================================
 * Ring monitor (RECOMP_APU_RING)
 *
 * A title that streams compressed audio decodes it on the CPU into a looping
 * PCM buffer voice and keeps writing ahead of the play cursor. If the writer
 * falls behind, the VP plays the previous lap's data again: no digital zero,
 * nothing a check on the mix can see, and only a stutter to the ear.
 *
 * Each looping PCM buffer is split into 1 KB blocks, and the samples the VP
 * fetches are hashed per block as it plays them. When the cursor leaves a
 * block it played whole, that hash is compared with the one from the
 * block's previous play. Once some block of a buffer has played differently
 * on two laps, the buffer is a ring (one loaded once and looped -- a sound
 * effect -- never changes and is never judged). In a ring, a non-silent
 * block that plays exactly as it did one lap before is a stale-lap replay.
 *
 * "lead" is how far ahead of the cursor the writer is: the blocks after the
 * one being entered whose memory has changed since they were last played,
 * in source frames.
 *
 *   [APU-RING] stale v=<voice> blk=<b>/<n> lap=<laps> ms=<wall ms>
 *       first 200 stale-lap replays
 *   [APU-RING] t=<s> v=<voice> bytes=<ring size> entries=<blocks played>
 *       stale=<this second> stale_total=<run> lead_min=<frames> lead_avg=<frames>
 *       once a VP second for each ring that played
 * ============================================================ */

#define RING_BLK      1024u
#define RING_MAX_BLKS 1024u

struct VpRing {
    uint32_t ba, bytes, nblk;
    uint32_t cur;                 /* block being played, ~0: none */
    uint32_t cur_frames;          /* frames of it played so far */
    uint64_t acc;                 /* hash of those frames */
    bool     acc_sound;
    uint32_t laps;
    bool     dynamic;
    uint32_t entries, stale, stale_total;
    uint32_t lead_min, lead_n;
    uint64_t lead_sum;
    uint64_t played[RING_MAX_BLKS];   /* hash of its last whole play */
    uint64_t mem[RING_MAX_BLKS];      /* memory hash when it was last entered */
    uint8_t  seen[RING_MAX_BLKS];     /* bit 0: played, bit 1: mem valid */
};
static struct VpRing *s_ring[MCPX_HW_MAX_VOICES];
static int s_ring_on = -1;
static bool s_fetch_diag;       /* a switch that looks at the samples fetched is on */
static unsigned s_ring_logged;
static unsigned s_ring_frames, s_ring_secs;

static uint64_t ring_hash_block(MCPXAPUState *d, uint32_t ba, uint32_t off,
                                uint32_t len)
{
    uint64_t h = 0x9E3779B97F4A7C15ull;
    while (len) {
        uint32_t lin = ba + off;
        uint32_t run = TARGET_PAGE_SIZE - lin % TARGET_PAGE_SIZE;
        if (run > len) run = len;
        const uint8_t *p = mcpx_apu_phys(
            get_data_ptr(d->regs[NV_PAPU_VPSGEADDR], 0xFFFFFFFF, lin));
        uint32_t i = 0;
        for (; i + 8 <= run; i += 8) {
            uint64_t w;
            memcpy(&w, p + i, 8);
            h = (h ^ w) * 0x100000001B3ull;
            h ^= h >> 29;
        }
        for (; i < run; i++)
            h = (h ^ p[i]) * 0x100000001B3ull;
        off += run;
        len -= run;
    }
    return h;
}

/* The cursor left block r->cur. */
static void ring_close_block(struct VpRing *r, uint32_t v, uint32_t frames_per_blk)
{
    uint32_t b = r->cur;
    if (b == ~0u || r->cur_frames < frames_per_blk)
        return;                              /* not played whole */
    if (r->seen[b] & 1) {
        if (r->acc != r->played[b]) {
            r->dynamic = true;
        } else if (r->dynamic && r->acc_sound) {
            r->stale++;
            r->stale_total++;
            if (s_ring_logged < 200) {
                s_ring_logged++;
                fprintf(stderr, "[APU-RING] stale v=%u blk=%u/%u lap=%u ms=%llu\n",
                        v, b, r->nblk, r->laps,
                        (unsigned long long)(qemu_clock_get_us(QEMU_CLOCK_REALTIME) / 1000));
            }
        }
    }
    r->played[b] = r->acc;
    r->seen[b] |= 1;
}

/* The VP fetched n frames of a looping PCM buffer voice, the first at
 * offset first; frames are frame_bytes apart in the buffer. */
static VP_DIAG void vp_ring_check(MCPXAPUState *d, uint32_t v, uint32_t ba,
                          uint32_t ebo, uint32_t frame_bytes, uint32_t first,
                          const float samples[][2], int n)
{
    struct VpRing *r;
    uint32_t bytes = (ebo + 1) * frame_bytes;
    uint32_t fpb;

    if (s_ring_on < 0)
        s_ring_on = apu_env_on("RECOMP_APU_RING");
    if (!s_ring_on || v >= MCPX_HW_MAX_VOICES || bytes < 2 * RING_BLK ||
        frame_bytes == 0 || RING_BLK % frame_bytes)
        return;
    fpb = RING_BLK / frame_bytes;
    r = s_ring[v];
    if (!r) {
        r = s_ring[v] = calloc(1, sizeof(*r));
        if (!r) return;
        r->ba = ~0u;
    }
    if (r->ba != ba || r->bytes != bytes) {   /* a new buffer on this voice */
        uint32_t keep_total = r->stale_total;
        memset(r, 0, sizeof(*r));
        r->ba = ba;
        r->bytes = bytes;
        r->nblk = bytes / RING_BLK;           /* a partial last block is skipped */
        if (r->nblk > RING_MAX_BLKS) r->nblk = RING_MAX_BLKS;
        r->cur = ~0u;
        r->lead_min = ~0u;
        r->stale_total = keep_total;
    }

    for (int i = 0; i < n; i++) {
        uint32_t b = (first + (uint32_t)i) / fpb;
        if (b != r->cur) {
            ring_close_block(r, v, fpb);
            if (b < r->cur && r->cur != ~0u)
                r->laps++;
            r->cur = b;
            r->cur_frames = 0;
            r->acc = 0x9E3779B97F4A7C15ull;
            r->acc_sound = false;
            if (b < r->nblk) {
                /* Entering b: the writer's lead, then b's memory hash. */
                uint64_t h = ring_hash_block(d, ba, b * RING_BLK, RING_BLK);
                r->entries++;
                if (r->dynamic) {
                    uint32_t k, lead = 0;
                    for (k = 1; k < r->nblk; k++) {
                        uint32_t bb = (b + k) % r->nblk;
                        if (!(r->seen[bb] & 2))
                            break;
                        if (ring_hash_block(d, ba, bb * RING_BLK, RING_BLK) == r->mem[bb])
                            break;
                        lead++;
                    }
                    lead *= fpb;
                    if (lead < r->lead_min) r->lead_min = lead;
                    r->lead_sum += lead;
                    r->lead_n++;
                }
                r->mem[b] = h;
                r->seen[b] |= 2;
            }
        }
        if (b >= r->nblk)
            continue;
        {
            uint32_t w[2];
            memcpy(w, samples[i], sizeof(w));
            r->acc = (r->acc ^ (((uint64_t)w[0] << 32) | w[1])) * 0x100000001B3ull;
            r->acc ^= r->acc >> 29;
            if (w[0] | w[1]) r->acc_sound = true;
            r->cur_frames++;
        }
    }
}

static void vp_ring_report(unsigned secs)
{
    if (s_ring_on <= 0) return;
    for (unsigned v = 0; v < MCPX_HW_MAX_VOICES; v++) {
        struct VpRing *r = s_ring[v];
        if (!r || !r->entries || !r->dynamic) {
            if (r) r->entries = 0;
            continue;
        }
        fprintf(stderr, "[APU-RING] t=%us v=%u bytes=%u entries=%u stale=%u"
                " stale_total=%u lead_min=%u lead_avg=%llu\n",
                secs, v, r->bytes, r->entries, r->stale, r->stale_total,
                r->lead_n ? r->lead_min : 0,
                (unsigned long long)(r->lead_n ? r->lead_sum / r->lead_n : 0));
        r->entries = 0;
        r->stale = 0;
        r->lead_min = ~0u;
        r->lead_sum = 0;
        r->lead_n = 0;
    }
}


/* ============================================================
 * Stream starvation monitor (RECOMP_APU_STARVE)
 *
 * A stream voice whose current SSL holds no segments plays nothing until the
 * title queues one (voice_get_samples, count == 0 on a persistent voice).
 * Counted per voice, with each starve spell's length in VP frames, and the
 * frames where the whole VP output was digital zero right after sound:
 *   [APU-STARVE] t=<s> v=<voice> frames=<starved> spells=<n> max=<frames>
 *   [APU-STARVE] t=<s> gaps=<silent frames after sound> gap_starving=<of
 *       them, frames with some stream voice starving>
 * ============================================================ */
static int s_starve_on = -1;
static uint32_t s_starve_frames[MCPX_HW_MAX_VOICES];
static uint32_t s_starve_spells[MCPX_HW_MAX_VOICES];
static uint32_t s_starve_run[MCPX_HW_MAX_VOICES];
static uint32_t s_starve_max[MCPX_HW_MAX_VOICES];
static uint32_t s_starve_this_frame;
static float s_vpeak_prev[MCPX_HW_MAX_VOICES], s_vpeak_cur[MCPX_HW_MAX_VOICES];
static uint8_t s_vwhy[MCPX_HW_MAX_VOICES];   /* 0 mixed, 1 paused, 2 inactive in fetch, 3 inactive after, 4 muted, 9 not visited */
static float s_vea[MCPX_HW_MAX_VOICES];
static int s_vcount[MCPX_HW_MAX_VOICES];
static unsigned s_gap_logs;
static uint32_t s_gap_frames, s_gap_starving, s_starve_vframes, s_starve_secs;
static uint32_t s_since_loud = 1000;
static int starve_on(void)
{
    if (s_starve_on < 0) {
        const char *e = getenv("RECOMP_APU_STARVE");
        s_starve_on = (e && *e && strcmp(e, "0")) ? 1 : 0;
    }
    return s_starve_on;
}
static void starve_mark(uint32_t v)
{
    if (!starve_on() || v >= MCPX_HW_MAX_VOICES) return;
    s_starve_frames[v]++;
    if (s_starve_run[v]++ == 0) s_starve_spells[v]++;
    if (s_starve_run[v] > s_starve_max[v]) s_starve_max[v] = s_starve_run[v];
    s_starve_this_frame++;
}
static void starve_fed(uint32_t v)
{
    if (v < MCPX_HW_MAX_VOICES) s_starve_run[v] = 0;
}
static VP_DIAG void starve_frame_end(float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME])
{
    bool loud = false;
    for (int b = 0; b < NUM_MIXBINS && !loud; b++)
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++)
            if (mixbins[b][i] != 0.0f) { loud = true; break; }
    /* a silent frame within 32 frames of sound counts as a gap frame */
    if (loud) {
        s_since_loud = 0;
    } else if (s_since_loud < 32) {
        if (s_since_loud == 0 && s_gap_logs < 80) {
            s_gap_logs++;
            fprintf(stderr, "[APU-GAP] #%u vframe=%u:", s_gap_logs, s_starve_vframes);
            for (unsigned v = 0; v < MCPX_HW_MAX_VOICES; v++)
                if (s_vpeak_prev[v] > 0.0f)
                    fprintf(stderr, " v%u(prev=%.4f why=%u ea=%.3f got=%d)", v,
                            s_vpeak_prev[v], s_vwhy[v], s_vea[v], s_vcount[v]);
            fprintf(stderr, "\n");
        }
        s_since_loud++;
        s_gap_frames++;
        if (s_starve_this_frame) s_gap_starving++;
    }
    s_starve_this_frame = 0;
    memcpy(s_vpeak_prev, s_vpeak_cur, sizeof(s_vpeak_prev));
    memset(s_vpeak_cur, 0, sizeof(s_vpeak_cur));
    memset(s_vwhy, 9, sizeof(s_vwhy));
    if (++s_starve_vframes % 1500) return;
    s_starve_secs++;
    for (unsigned v = 0; v < MCPX_HW_MAX_VOICES; v++) {
        if (!s_starve_frames[v]) continue;
        fprintf(stderr, "[APU-STARVE] t=%u v=%u frames=%u spells=%u max=%u\n",
                s_starve_secs, v, s_starve_frames[v], s_starve_spells[v], s_starve_max[v]);
        s_starve_frames[v] = s_starve_spells[v] = s_starve_max[v] = 0;
    }
    fprintf(stderr, "[APU-STARVE] t=%u gaps=%u gap_starving=%u\n",
            s_starve_secs, s_gap_frames, s_gap_starving);
    s_gap_frames = s_gap_starving = 0;
}

/* ============================================================
 * Sample fetching from voice buffers
 * ============================================================ */

/* A voice's registers (NV_PAVS_*), through the pointer r to them */
#define VR(off)        (r[(off) / 4])
#define VR_GET(off, m) ((VR(off) & (uint32_t)(m)) >> ctz32(m))

/* The voice's ADPCM block number `block`, decoded: 65 samples a channel,
 * side by side. raw, scratch: for a block too big to keep. */
static const int16_t *voice_adpcm_block(MCPXAPUState *d, uint16_t v, bool stream,
                                        hwaddr segment_offset, uint32_t ba,
                                        uint32_t block, uint32_t block_size,
                                        unsigned int channels, uint32_t *raw,
                                        int16_t *scratch)
{
    uint32_t linear_addr = block * block_size;
    const uint8_t *bytes;
    uint64_t key;

    if (stream) {
        hwaddr addr = segment_offset + linear_addr;
        bytes = mcpx_apu_phys_ft(addr);
        key = (uint64_t)addr;
    } else {
        linear_addr += ba;
        key = (1ull << 63) | (uint64_t)d->regs[NV_PAPU_VPSGEADDR] << 32 | linear_addr;
        if (linear_addr / TARGET_PAGE_SIZE
                == (linear_addr + block_size - 1) / TARGET_PAGE_SIZE) {
            /* h2nx: one page, one lookup */
            bytes = mcpx_apu_phys_ft(get_data_ptr(d->regs[NV_PAPU_VPSGEADDR],
                                                  0xFFFFFFFF, linear_addr));
        } else {
            for (uint32_t w = 0; w < block_size / 4; w++, linear_addr += 4)
                raw[w] = *(const uint32_t *)mcpx_apu_phys_ft(
                    get_data_ptr(d->regs[NV_PAPU_VPSGEADDR], 0xFFFFFFFF, linear_addr));
            bytes = (const uint8_t *)raw;
        }
    }
    key ^= (uint64_t)channels << 40;
    /* h2nx: a voice plays about half a block a frame, and each frame
     * decoded its block afresh: the last decoded block is kept per voice and
     * used again while its bytes are the same (compared in full, so a buffer
     * the title refilled is decoded anew). */
    if (block_size <= ADPCM_CACHE_BYTES) {
        struct AdpcmCache *ac = &s_adc[v];
        if (!(ac->key == key && ac->bytes == block_size
              && !memcmp(ac->raw, bytes, block_size))) {
            memcpy(ac->raw, bytes, block_size);
            vpk_adpcm(ac->dec, ac->raw, block_size, (int)channels);
            ac->key = key;
            ac->bytes = block_size;
        }
        return ac->dec;
    }
    if (bytes != (const uint8_t *)raw)
        memcpy(raw, bytes, block_size);
    vpk_adpcm(scratch, (const uint8_t *)raw, block_size, (int)channels);
    return scratch;
}

/* Up to want of the voice's source samples, the left channel's or the only
 * one's to l and, of a stereo voice, the right's to right. How many there
 * were: fewer at the end of a buffer or segment (the next call goes on from
 * there), -1 of a voice that has stopped, is paused or has run dry. */
static int voice_get_samples(MCPXAPUState *d, uint16_t v, float *restrict l,
                             float *restrict right, int want)
{
    assert(v < MCPX_HW_MAX_VOICES);
    uint32_t *r = voice_reg(d, v, 0);
    const uint32_t fmt = VR(NV_PAVS_VOICE_CFG_FMT);
    bool stereo = (fmt & NV_PAVS_VOICE_CFG_FMT_STEREO) != 0;
    unsigned int channels = stereo ? 2 : 1;
    unsigned int sample_size = VR_GET(NV_PAVS_VOICE_CFG_FMT, NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE);
    static const unsigned int container_sizes[4] = { 1, 2, 0, 4 };
    unsigned int container_size_index =
        VR_GET(NV_PAVS_VOICE_CFG_FMT, NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE);
    unsigned int container_size = container_sizes[container_size_index];
    bool stream = (fmt & NV_PAVS_VOICE_CFG_FMT_DATA_TYPE) != 0;
    bool loop = (fmt & NV_PAVS_VOICE_CFG_FMT_LOOP) != 0;
    uint32_t ebo = VR_GET(NV_PAVS_VOICE_PAR_NEXT, NV_PAVS_VOICE_PAR_NEXT_EBO);
    uint32_t cbo = VR_GET(NV_PAVS_VOICE_PAR_OFFSET, NV_PAVS_VOICE_PAR_OFFSET_CBO);
    uint32_t lbo = VR_GET(NV_PAVS_VOICE_CUR_PSH_SAMPLE, NV_PAVS_VOICE_CUR_PSH_SAMPLE_LBO);
    uint32_t ba = VR_GET(NV_PAVS_VOICE_CUR_PSL_START, NV_PAVS_VOICE_CUR_PSL_START_BA);
    unsigned int samples_per_block =
        1 + VR_GET(NV_PAVS_VOICE_CFG_FMT, NV_PAVS_VOICE_CFG_FMT_SAMPLES_PER_BLOCK);
    bool persist = (fmt & NV_PAVS_VOICE_CFG_FMT_PERSIST) != 0;

    int ssl_index = 0, ssl_seg = 0, page = 0, count = 0;
    int seg_len = 0, seg_cs = 0;
    hwaddr segment_offset = 0;
    uint32_t segment_length = 0;
    uint32_t block_size;

    VR(NV_PAVS_VOICE_PAR_STATE) &= ~(uint32_t)NV_PAVS_VOICE_PAR_STATE_NEW_VOICE;

    if (VR(NV_PAVS_VOICE_PAR_STATE) & NV_PAVS_VOICE_PAR_STATE_PAUSED) return -1;

    if (stream) {
        if (!persist) {
            int eacur = VR_GET(NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_EACUR);
            /* h2nx: xemu turns a stream without PERSIST off here unless
             * its envelope is in release (a FIXME there: "definitely not
             * before end of envelope"). Halo 2 starts such streams -- its
             * one-shot lines, voices 70-76 and 108-109 in Outskirts' first
             * minutes -- with the envelope in sustain, so each was turned
             * off at its first fetch and never heard (in play: hardly any Grunt
             * or Elite chatter). Such a stream now plays its data and stops
             * when that runs out (count 0 below); only one whose envelope is
             * off already is turned off here. RECOMP_APU_STREAM_XEMU=1: as
             * xemu. */
            static int xemu_rule = -1;
            if (xemu_rule < 0) xemu_rule = apu_env_on("RECOMP_APU_STREAM_XEMU") > 0;
            if (xemu_rule ? eacur < NV_PAVS_VOICE_PAR_STATE_EFCUR_RELEASE
                          : eacur == NV_PAVS_VOICE_PAR_STATE_EFCUR_OFF) {
                static int said;            /* h2nx: say so (20 at most) */
                if (said < 20) {
                    said++;
                    fprintf(stderr, "[APU] voice %u: a stream without PERSIST turned off at a fetch"
                            " (envelope state %d)\n", (unsigned)v, eacur);
                }
                voice_off(d, v);
                return -1;
            }
        }

        assert(!loop);
        ssl_index = d->vp.ssl[v].ssl_index;
        ssl_seg = d->vp.ssl[v].ssl_seg;
        page = d->vp.ssl[v].base[ssl_index] + ssl_seg;
        count = d->vp.ssl[v].count[ssl_index];

        if (count == 0) {
            voice_set_mask(d, v, NV_PAVS_VOICE_PAR_OFFSET,
                           NV_PAVS_VOICE_PAR_OFFSET_CBO, 0);
            d->vp.ssl[v].ssl_seg = 0;
            if (!persist) {
                d->vp.ssl[v].ssl_index = 0;
                voice_off(d, v);
            } else {
                set_notify_status(d, v, MCPX_HW_NOTIFIER_SSLA_DONE +
                                  d->vp.ssl[v].ssl_index,
                                  NV1BA0_NOTIFICATION_STATUS_DONE_SUCCESS);
            }
            if (ssl_trace_on() && s_ssl_lines < 8000 && !s_starve_run[v] && (int)v >= s_ssl_min_voice) {
                s_ssl_lines++;
                fprintf(stderr, "[APU-SSL] %lu ms v=%u dry ssl=%d\n",
                        (unsigned long)GetTickCount(), v, d->vp.ssl[v].ssl_index);
            }
            starve_mark(v);
            return -1;
        }
        starve_fed(v);

        hwaddr addr = d->regs[NV_PAPU_VPSSLADDR] + page * 8;
        segment_offset = *(const uint32_t *)mcpx_apu_phys_ft(addr);
        segment_length = *(const uint32_t *)mcpx_apu_phys_ft(addr + 4);
        assert(segment_offset != 0);
        assert(segment_length != 0);
        seg_len = (segment_length >> 0) & 0xffff;
        seg_cs = (segment_length >> 16) & 3;
        container_size_index = seg_cs;
        if (seg_cs == NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE_ADPCM) {
            sample_size = NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S24;
        }
        assert(seg_len > 0);
        ebo = seg_len - 1;
    }

    bool adpcm =
        (container_size_index == NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE_ADPCM);

    if (adpcm) {
        /* The block is 36 bytes per channel times the descriptor's 5-bit
         * samples-per-block field, read into the fixed buffers below. A
         * value past what they hold overran the stack. */
        if (samples_per_block > ADPCM_MAX_BLOCKS) {
            static int warned;
            if (!warned++)
                fprintf(stderr, "[APU] voice %u: ADPCM samples per block %u "
                        "is above %d; voice skipped\n",
                        v, samples_per_block, ADPCM_MAX_BLOCKS);
            return -1;
        }
        block_size = 36;
    } else {
        block_size = container_size;
    }
    block_size *= samples_per_block;

    /* h2nx: a run at a time -- to the end of an ADPCM block, or of the
     * page the samples are in -- instead of a sample at a time. */
    const uint32_t first = cbo;
    int sample_count = cbo > ebo ? 0 : (int)(ebo - cbo + 1 < (uint32_t)want ? ebo - cbo + 1 : (uint32_t)want);
    int done = 0;
    if (adpcm) {
        uint32_t raw[36 * ADPCM_MAX_BLOCKS / 4];
        int16_t scratch[65 * ADPCM_MAX_BLOCKS * 2];
        uint32_t block = cbo / ADPCM_SAMPLES_PER_BLOCK, at = cbo % ADPCM_SAMPLES_PER_BLOCK;
        for (; done < sample_count; block++, at = 0) {
            const int16_t *dec = voice_adpcm_block(d, v, stream, segment_offset, ba, block,
                                                   block_size, channels, raw, scratch);
            int run = (int)(ADPCM_SAMPLES_PER_BLOCK - at);
            if (run > sample_count - done)
                run = sample_count - done;
            if (stereo)
                vpk_s16x2(l + done, right + done, dec + at * 2, run);
            else
                vpk_s16(l + done, dec + at, run);
            done += run;
        }
    } else {
        const bool s16 = sample_size == NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S16
                         && block_size == 2 * channels;
        /* DirectSound's FXIN buffers, the effects' way back in: twelve or so
         * voices all the time in Halo 2, which went a sample at a time with
         * four lookups each */
        const bool s32 = (sample_size == NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S24
                          || sample_size == NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S32)
                         && container_size == 4 && block_size == 4 * channels;
        const int shift = sample_size == NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S24 ? 8 : 0;
        while (done < sample_count) {
            uint32_t off = (cbo + (uint32_t)done) * block_size;
            uint32_t left, bytes = 0xFFFFFFFFu;
            hwaddr addr;
            const uint8_t *p;
            int run;
            if (stream) {
                addr = segment_offset + off;
            } else {
                addr = get_data_ptr(d->regs[NV_PAPU_VPSGEADDR], 0xFFFFFFFF, ba + off);
                bytes = TARGET_PAGE_SIZE - (ba + off) % TARGET_PAGE_SIZE;
            }
            p = mcpx_apu_phys_run(addr, &left);
            if (left < bytes)
                bytes = left;
            run = s16 || s32 ? (int)(bytes / block_size) : 0;
            if (run > sample_count - done)
                run = sample_count - done;
            if (run > 0) {
                if (s32 && stereo)
                    vpk_s32x2(l + done, right + done, (const int32_t *)p, run, shift);
                else if (s32)
                    vpk_s32(l + done, (const int32_t *)p, run, shift);
                else if (stereo)
                    vpk_s16x2(l + done, right + done, (const int16_t *)p, run);
                else
                    vpk_s16(l + done, (const int16_t *)p, run);
                done += run;
                continue;
            }
            /* any other format, or a sample across two pages */
            for (unsigned int channel = 0; channel < channels; channel++) {
                const uint8_t *q = mcpx_apu_phys_ft(addr);
                float fval;
                switch (sample_size) {
                case NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_U8:
                    fval = uint8_to_float(*q);
                    break;
                case NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S16:
                    fval = int16_to_float(*(const int16_t *)q);
                    break;
                case NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S24:
                    fval = int24_to_float(*(const int32_t *)q);
                    break;
                case NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S32:
                    fval = int32_to_float(*(const int32_t *)q);
                    break;
                default:
                    fval = 0.0f;
                    break;
                }
                *(channel ? &right[done] : &l[done]) = fval;
                addr += container_size;
            }
            done++;
        }
    }
    cbo += (uint32_t)sample_count;

    /* the diagnosis switches want the two channels together */
    if (s_fetch_diag && sample_count > 0) {
        float pair[256][2];
        int n = sample_count < 256 ? sample_count : 256;
        uint32_t lin = adpcm ? (first / ADPCM_SAMPLES_PER_BLOCK) * block_size : first * block_size;
        hwaddr stat_addr = stream ? segment_offset + lin
                                  : get_data_ptr(d->regs[NV_PAPU_VPSGEADDR], 0xFFFFFFFF, ba + lin);
        for (int i = 0; i < n; i++) {
            pair[i][0] = l[i];
            pair[i][1] = stereo ? right[i] : l[i];
        }
        vp_stat_samples(v, (const float (*)[2])pair, n, stat_addr, fmt);
        if (!stream && loop && !adpcm)
            vp_ring_check(d, v, ba, ebo, block_size, first, (const float (*)[2])pair, n);
    }

    if (cbo >= ebo) {
        if (stream) {
            d->vp.ssl[v].ssl_seg += 1;
            cbo = 0;
            if (d->vp.ssl[v].ssl_seg < d->vp.ssl[v].count[ssl_index]) {
                /* Move to next segment */
            } else {
                int next_index = (ssl_index + 1) % 2;
                if (ssl_trace_on() && seg_len <= 400 && (int)v >= s_ssl_min_voice) {
                    static unsigned done_lines;
                    const int16_t *sp = (const int16_t *)mcpx_apu_phys(segment_offset);
                    int peak = 0;
                    for (int k = 0; sp && k < seg_len + 1; k++) {
                        int x = sp[k] < 0 ? -sp[k] : sp[k];
                        if (x > peak) peak = x;
                    }
                    if (done_lines++ < 6000)
                        fprintf(stderr, "[APU-SSL] %lu ms v=%u done off=%08X peak=%d\n",
                                (unsigned long)GetTickCount(), v,
                                (unsigned)segment_offset, peak);
                }
                d->vp.ssl[v].ssl_index = next_index;
                d->vp.ssl[v].ssl_seg = 0;
                set_notify_status(d, v, MCPX_HW_NOTIFIER_SSLA_DONE + ssl_index,
                                  NV1BA0_NOTIFICATION_STATUS_DONE_SUCCESS);
            }
        } else {
            if (loop) {
                cbo = lbo;
            } else {
                cbo = ebo;
                voice_off(d, v);
            }
        }
    }

    voice_set_mask(d, v, NV_PAVS_VOICE_PAR_OFFSET,
                   NV_PAVS_VOICE_PAR_OFFSET_CBO, cbo);
    return sample_count;
}

/* ============================================================
 * Voice resampling (linear interpolation in place of libsamplerate)
 *
 * libsamplerate is stubbed; voice_resample below interpolates linearly
 * between source frames at the pitch's ratio, keeping its position and
 * the last frame across calls in the voice's filter state.
 * ============================================================ */

#define RS_MAX_SRC (NUM_SAMPLES_PER_FRAME * 4 + 2)

static int voice_resample(MCPXAPUState *d, uint16_t v, float *l, float *right,
                          int want, uint64_t step, bool stereo)
{
    /* Linear interpolation in place of libsamplerate. step: the source
     * samples an output consumes, 0.919 for 44.1 kHz material at the 48 kHz
     * frame rate. Fetching one source sample per output, as the stub before
     * did, played everything a semitone and a half high, 8.8 % too fast --
     * and drained each stream buffer faster than the title filled it, which
     * is where the periodic dropouts came from.
     *
     * State per voice: the source sample rs_last, rs_next after it if it has
     * been fetched (rs_ahead), and the next output's position rs_pos counted
     * from rs_last, 32.32 fixed point. Source samples arrive from
     * voice_get_samples in the voice's own units; a shortfall (the voice
     * ended or its stream ran dry) returns the outputs that could be made,
     * and a fetch failure with nothing made is passed through as it was.
     *
     * h2nx: an output right on a source sample needs no other, and none
     * is fetched for it: at 48 kHz (step 1) a frame fetches its own 32
     * samples and not the next one. That matters for a voice that plays what
     * the effects program writes (DirectSound's FXIN buffers: Halo 2's reverb
     * and radio come back through twelve of them, 24-bit loops at step 1).
     * The program adds 32 samples a frame, after the voices; one fetched
     * ahead was still the loop's last lap, so the first sample of every 32
     * was wrong -- a buzz at 1,500 Hz on the reverb and the radio (heard in play, run
     * 50: "bitcrushed"). xemu fetches 32 at a time. */
    MCPXAPUVoiceFilter *f = &d->vp.filters[v];
    /* rs_last, rs_next or not, what is fetched, and one to read past it */
    float src[2][2 + RS_MAX_SRC + 1];
    uint64_t need;
    int got, out, total, in;
    bool begun = f->rs_have != 0;

    if (!begun) {
        /* the first output: on the first sample, the one after a silence */
        f->rs_last[0] = f->rs_last[1] = 0.0f;
        f->rs_ahead = 0;
        f->rs_pos = 1ull << 32;
        f->rs_have = 1;
    }

    /* The last source sample the next `want` outputs come at or before:
     * exactly what they need and no more, since what is fetched and not
     * needed is dropped or, above, not there yet. (Fetching
     * floor(rs_pos + n * step) over-read by up to one sample a frame: the
     * music came out 3 % fast.) A step above about 4.2 (a voice pitched more
     * than two octaves up) wants more than the 130-frame buffer holds over
     * 31 steps; make fewer outputs rather than lose source, so such a voice
     * comes out short (and late) each frame. */
    for (;;) {
        need = (f->rs_pos + (uint64_t)(want - 1) * step + 0xFFFFFFFFu) >> 32;
        if (need <= RS_MAX_SRC || want <= 1) break;
        want /= 2;
    }
    if (need > RS_MAX_SRC) need = RS_MAX_SRC;

    in = 1 + f->rs_ahead;               /* samples in hand */
    got = (int)need >= in ? voice_get_samples(d, v, src[0] + in, src[1] + in, (int)need + 1 - in) : 0;
    if (got < 0 && !begun) {
        f->rs_have = 0;
        return got;
    }
    if (got < 0) got = 0;
    total = in - 1 + got;               /* the last one there is */

    /* what can be made of what came */
    for (out = want; out > 0 && (int)((f->rs_pos + (uint64_t)(out - 1) * step + 0xFFFFFFFFu) >> 32) > total; out--)
        ;
    {
        uint64_t next = f->rs_pos + (uint64_t)out * step;
        in = (next >> 32) < (uint64_t)total ? (int)(next >> 32) : total;
        for (int ch = 0; ch < (stereo ? 2 : 1); ch++) {
            float *sp = src[ch];
            sp[0] = f->rs_last[ch];
            if (f->rs_ahead)
                sp[1] = f->rs_next[ch];
            sp[total + 1] = sp[total];  /* read, times 0, by an output on the last */
            vpk_lerp(ch ? right : l, sp, out, f->rs_pos, step);
            f->rs_last[ch] = sp[in];
            f->rs_next[ch] = sp[in + 1];
        }
        f->rs_ahead = in < total;
        f->rs_pos = next - ((uint64_t)in << 32);
    }
    if (!stereo) {
        f->rs_last[1] = f->rs_last[0];
        f->rs_next[1] = f->rs_next[0];
    }

    if (out == 0 && got == 0) {
        /* Nothing new and nothing left to interpolate: the voice has stopped
         * or its stream is empty. voice_process treats 0 as an underrun and
         * a negative as the end; the voice's active bit says which. */
        int active = voice_get_mask(d, v, NV_PAVS_VOICE_PAR_STATE,
                                    NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE);
        return active ? 0 : -1;
    }
    return out;
}

/* ============================================================
 * Voice processing (main per-voice function)
 * ============================================================ */

/* RECOMP_APU_ROUTE: a line whenever a voice's format, bins or volumes
 * change -- where each voice sends its sound. Capped at 4000 lines. */
static VP_DIAG void voice_route_line(MCPXAPUState *d, uint16_t v, bool multipass, float ea_value, float rate,
                             const int *bin, const uint16_t *vol)
{
    static unsigned route_lines;
    static uint32_t route_key[MCPX_HW_MAX_VOICES];
    if (route_lines < 4000) {
        uint32_t fmt = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT, 0xFFFFFFFFu);
        uint32_t fm = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_MISC, NV_PAVS_VOICE_CFG_MISC_FMODE);
        uint32_t fca = voice_get_mask(d, v, NV_PAVS_VOICE_TAR_FCA, 0xFFFFFFFFu);
        uint32_t fcb = voice_get_mask(d, v, NV_PAVS_VOICE_TAR_FCB, 0xFFFFFFFFu);
        uint32_t key = (fmt ^ fm << 28 ^ fca * 31u ^ fcb * 131u) * 2654435761u;
        for (int i = 0; i < 8; i++)
            key = (key ^ ((uint32_t)bin[i] << 12 ^ vol[i])) * 16777619u;
        if (key != route_key[v]) {
            route_key[v] = key;
            route_lines++;
            fprintf(stderr, "[APU-ROUTE] v=%u fmt=%08X mp=%d ea=%.2f rate=%.3f"
                    " bins/vol %u:%03X %u:%03X %u:%03X %u:%03X %u:%03X %u:%03X"
                    " %u:%03X %u:%03X hr=%u/%u fmode=%u fca=%08X fcb=%08X\n",
                    (unsigned)v, fmt, multipass, ea_value, rate,
                    bin[0], vol[0], bin[1], vol[1], bin[2], vol[2], bin[3], vol[3],
                    bin[4], vol[4], bin[5], vol[5], bin[6], vol[6], bin[7], vol[7],
                    (unsigned)d->vp.submix_headroom[bin[0]],
                    (unsigned)d->vp.submix_headroom[bin[1]], fm, fca, fcb);
        }
    }
}

/* The amplitude or filter envelope's value for this frame: voice_step_envelope,
 * with the two states a voice spends nearly all its time in here. */
static inline float voice_envelope(MCPXAPUState *d, uint16_t v, uint32_t *r, uint32_t reg_0,
                                   uint32_t reg_a, uint32_t rr_reg, uint32_t rr_mask,
                                   uint32_t lvl_reg, uint32_t lvl_mask,
                                   uint32_t count_mask, uint32_t cur_mask)
{
    uint32_t cur = VR_GET(NV_PAVS_VOICE_PAR_STATE, cur_mask);
    float e;
    if (cur == NV_PAVS_VOICE_PAR_STATE_EFCUR_OFF) {
        VR(NV_PAVS_VOICE_CUR_ECNT) &= ~count_mask;
        VR(lvl_reg) |= lvl_mask;                /* 0xFF */
        return 1.0f;
    }
    if (cur == NV_PAVS_VOICE_PAR_STATE_EFCUR_SUSTAIN) {
        uint32_t level = VR_GET(reg_a, NV_PAVS_VOICE_CFG_ENVA_EA_SUSTAINLEVEL);
        VR(NV_PAVS_VOICE_CUR_ECNT) &= ~count_mask;
        VR(lvl_reg) = (VR(lvl_reg) & ~lvl_mask) | ((level << ctz32(lvl_mask)) & lvl_mask);
        return level / 255.0f;
    }
    e = voice_step_envelope(d, v, reg_0, reg_a, rr_reg, rr_mask, lvl_reg, lvl_mask,
                            count_mask, cur_mask);
    return e < 0.0f ? 0.0f : e > 1.0f ? 1.0f : e;
}

/* The voice's low-pass, over one channel. */
static void voice_lowpass(MCPXAPUState *d, uint16_t v, uint32_t *r, int ch, unsigned int channels,
                          float *s, bool documented)
{
    MCPXAPUVoiceFilter *vf = &d->vp.filters[v];
    uint32_t w = VR(NV_PAVS_VOICE_TAR_FCA + (ch % channels) * 4);
    if (!documented) {
        /* h2nx: a stand-in, not the hardware's filter. xemu reads FC0 as
         * DirectSound documents it (2 sin(pi f / 48000) = 2^(FC0/4096): 0 is
         * 8 kHz, Halo 2's radio voices' 0xD540 1.2 kHz); without the effect
         * the DSP runs on those voices they sound muffled (heard in play, runs
         * 46-48). Until it runs, FC0 is taken as the cutoff's share of the
         * band: 0 open, the radio's 3.8 kHz, unity gain below it.
         * RECOMP_APU_FILTER_XEMU=1: the documented one. */
        int16_t fc = (int16_t)(w & 0xFFFF);
        float frac = powf(2.0f, fc / 4096.0f);
        float *z = vf->bq_z[ch], *k = vf->bq_c[ch];
        if (frac >= 0.9f) {                 /* open: as it came */
            z[0] = z[1] = 0.0f;
            vf->bq_key[ch] = -1;
            return;
        }
        if (vf->bq_key[ch] != (int32_t)(w & 0x7FFFFFFF)) {
            float hz = fmaxf(frac * 24000.0f, 20.0f);
            float damp = clampf((uint16_t)(w >> 16) / 32768.0f, 0.079407f, 1.0f);
            float qv = clampf(1.0f / damp, 0.5f, 8.0f);
            float w0 = 2.0f * 3.14159265f * hz / 48000.0f;
            float cw = cosf(w0), al = sinf(w0) / (2.0f * qv), a0 = 1.0f + al;
            k[0] = (1.0f - cw) * 0.5f / a0;            /* b0 */
            k[1] = (1.0f - cw) / a0;                   /* b1 */
            k[2] = k[0];                               /* b2 */
            k[3] = -2.0f * cw / a0;                    /* a1 */
            k[4] = (1.0f - al) / a0;                   /* a2 */
            vf->bq_key[ch] = (int32_t)(w & 0x7FFFFFFF);
        }
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            float x = s[i];
            float y = k[0] * x + z[0];
            z[0] = flush_to_zero(k[1] * x - k[3] * y + z[1]);
            z[1] = flush_to_zero(k[2] * x - k[4] * y);
            s[i] = fminf(fmaxf(y, -1.0f), 1.0f);
        }
        return;
    }
    if (!vf->svf[ch].made || vf->svf[ch].key != w) {
        sv_filter sv;
        setup_svf(&sv, clampf(powf(2, (int16_t)(w & NV_PAVS_VOICE_TAR_FCA_FC0) / 4096.0f), 0.003906f, 1.0f),
                  clampf((w >> 16) / (1.0f * 0x8000), 0.079407f, 1.0f), F_LP);
        vf->svf[ch].fc = sv.f;
        vf->svf[ch].q = sv.q;
        vf->svf[ch].qn = sv.qnrm;
        vf->svf[ch].key = w;
        vf->svf[ch].made = true;
    }
    vpk_svf1(s, &vf->svf[ch].b, &vf->svf[ch].l, vf->svf[ch].fc, vf->svf[ch].q, vf->svf[ch].qn);
}

/* A frame of the voice into its eight bins. Not inlined: in voice_process its
 * counters and pointers lived on the stack, and the level's division by
 * 2^headroom was waited for eight times a voice. */
static __attribute__((noinline)) void voice_mix(MCPXAPUState *d, MCPXAPUVoiceFilter *f,
                                                float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME],
                                                const float *left, const float *right, bool two, bool threed,
                                                float ea_value, const int bin[8], const uint16_t vol[8])
{
    unsigned mixes = 0;
    for (int b = 0; b < 8; b++) {
        int headroom = threed && b < 4 ? d->vp.hrtf_headroom : d->vp.submix_headroom[bin[b]];
        union { uint32_t u; float f; } down = { (uint32_t)(127 - headroom) << 23 };     /* 2^-headroom */
        float g = ea_value * (attenuate(vol[b]) * down.f);
        /* The volumes are target registers: the hardware moves the level
         * toward them rather than jumping. Stepping to each frame's level
         * every 32 samples turned a voice whose volume the title changes
         * every frame (an engine that follows the revs) into a buzz at the
         * frame rate. Ramp from the gain the last frame ended on. */
        float g0 = f->gain_valid ? f->gain_prev[b] : g;
        const float *s = two && (b & 1) ? right : left;
        f->gain_prev[b] = g;
        if (g0 != g)
            vpk_mix_ramp(mixbins[bin[b]], s, g0, (g - g0) / NUM_SAMPLES_PER_FRAME);
        else if (g != 0.0f)         /* h2nx: most of the eight are silent */
            vpk_mix(mixbins[bin[b]], s, g);
        else
            continue;
        mixes++;
    }
    f->gain_valid = true;
    s_cost_mixes += mixes;
    if (!mixes)
        s_cost_silent++;
}

/* h2nx: the two channels are apart (as the vector loops want them), and a
 * voice with one, as nearly all are, has one: left and right are then the
 * same array, filtered and mixed from once. */
static void voice_process(MCPXAPUState *d,
                          float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME],
                          float sample_buf[NUM_SAMPLES_PER_FRAME][2],
                          uint16_t v)
{
    assert(v < MCPX_HW_MAX_VOICES);
    uint32_t *r = voice_reg(d, v, 0);
    MCPXAPUVoiceFilter *f = &d->vp.filters[v];
    const bool threed = v < MCPX_HW_MAX_3D_VOICES;
    bool stereo = (VR(NV_PAVS_VOICE_CFG_FMT) & NV_PAVS_VOICE_CFG_FMT_STEREO) != 0;
    unsigned int channels = stereo ? 2 : 1;
    unsigned int output_channels = channels;
    bool paused = (VR(NV_PAVS_VOICE_PAR_STATE) & NV_PAVS_VOICE_PAR_STATE_PAUSED) != 0;
    float buf[4][NUM_SAMPLES_PER_FRAME] VPK_ALIGN;
    float *left = buf[0], *right = buf[stereo ? 1 : 0];

    struct McpxApuDebugVoice *dbg = &g_dbg.vp.v[v];
    dbg->active = true;
    dbg->stereo = stereo;
    dbg->paused = paused;

    s_vwhy[v] = 1; s_vcount[v] = 0;
    if (paused) return;

    /* Step filter envelope */
    float ef_value = voice_envelope(
        d, v, r, NV_PAVS_VOICE_CFG_ENV1, NV_PAVS_VOICE_CFG_ENVF,
        NV_PAVS_VOICE_CFG_MISC, NV_PAVS_VOICE_CFG_MISC_EF_RELEASERATE,
        NV_PAVS_VOICE_PAR_NEXT, NV_PAVS_VOICE_PAR_NEXT_EFLVL,
        NV_PAVS_VOICE_CUR_ECNT_EFCOUNT, NV_PAVS_VOICE_PAR_STATE_EFCUR);

    {
        int16_t p = (int16_t)VR_GET(NV_PAVS_VOICE_TAR_PITCH_LINK, NV_PAVS_VOICE_TAR_PITCH_LINK_PITCH);
        int8_t ps = (int8_t)VR_GET(NV_PAVS_VOICE_CFG_ENV0, NV_PAVS_VOICE_CFG_ENV0_EF_PITCHSCALE);
        float pitch = (p + ps * 32 * ef_value) / 4096.0f;
        if (f->rs_step == 0 || pitch != f->pitch_key) {
            double step = exp2(pitch);
            f->pitch_key = pitch;
            f->rs_step = (uint64_t)(step * 4294967296.0 + 0.5);
            f->rs_rate = (float)(1.0 / step);
        }
    }
    dbg->rate = f->rs_rate;

    /* Step amplitude envelope */
    float ea_value = voice_envelope(
        d, v, r, NV_PAVS_VOICE_CFG_ENV0, NV_PAVS_VOICE_CFG_ENVA,
        NV_PAVS_VOICE_TAR_LFO_ENV, NV_PAVS_VOICE_TAR_LFO_ENV_EA_RELEASERATE,
        NV_PAVS_VOICE_PAR_OFFSET, NV_PAVS_VOICE_PAR_OFFSET_EALVL,
        NV_PAVS_VOICE_CUR_ECNT_EACOUNT, NV_PAVS_VOICE_PAR_STATE_EACUR);

    bool multipass = (VR(NV_PAVS_VOICE_CFG_FMT) & NV_PAVS_VOICE_CFG_FMT_MULTIPASS) != 0;
    dbg->multipass = multipass;

    if (multipass) {
        /* Read from multipass bin */
        int mp_bin = VR_GET(NV_PAVS_VOICE_CFG_FMT, NV_PAVS_VOICE_CFG_FMT_MULTIPASS_BIN);
        dbg->multipass_bin = (uint8_t)mp_bin;
        memcpy(left, mixbins[mp_bin], sizeof(buf[0]));
        if (stereo)
            memcpy(right, left, sizeof(buf[0]));
        if (VR(NV_PAVS_VOICE_CFG_FMT) & NV_PAVS_VOICE_CFG_FMT_CLEAR_MIX)
            memset(&mixbins[mp_bin][0], 0, sizeof(mixbins[0]));
    } else {
        int empty = 0, have = 0;
        while (have < NUM_SAMPLES_PER_FRAME) {
            if (!(VR(NV_PAVS_VOICE_PAR_STATE) & NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE)) {
                s_vwhy[v] = 2;
                return;
            }
            int count = voice_resample(d, v, left + have, right + have,
                                       NUM_SAMPLES_PER_FRAME - have, f->rs_step, stereo);
            if (count < 0) { s_vcount[v] = -1 - have; break; }
            s_vcount[v] += count;
            /* An active voice that keeps producing nothing is an underrun,
             * not a reason to spin. Asking it again at once cannot change the
             * answer, and this loop holds d->lock: Burnout 3's vehicle select
             * sat here indefinitely while the title waited in voice_lock. */
            if (count == 0 && ++empty > 4) break;
            have += count;
        }
        if (have < NUM_SAMPLES_PER_FRAME) {
            memset(left + have, 0, (NUM_SAMPLES_PER_FRAME - have) * sizeof(float));
            if (stereo)
                memset(right + have, 0, (NUM_SAMPLES_PER_FRAME - have) * sizeof(float));
        }
    }

    s_vea[v] = ea_value;
    if (!(VR(NV_PAVS_VOICE_PAR_STATE) & NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE)) { s_vwhy[v] = 3; return; }

    /* Get volume bins */
    int bin[8];
    uint16_t vol[8];
    {
        uint32_t vbin = VR(NV_PAVS_VOICE_CFG_VBIN), fmt = VR(NV_PAVS_VOICE_CFG_FMT);
        uint32_t va = VR(NV_PAVS_VOICE_TAR_VOLA), vb = VR(NV_PAVS_VOICE_TAR_VOLB), vc = VR(NV_PAVS_VOICE_TAR_VOLC);
        bin[0] = vbin & 31;
        bin[1] = vbin >> 5 & 31;
        bin[2] = vbin >> 10 & 31;
        bin[3] = vbin >> 16 & 31;
        bin[4] = vbin >> 21 & 31;
        bin[5] = vbin >> 26 & 31;
        bin[6] = fmt & 31;
        bin[7] = fmt >> 5 & 31;
        if (threed) {
            bin[0] = d->vp.hrtf_submix[0];
            bin[1] = d->vp.hrtf_submix[1];
            bin[2] = d->vp.hrtf_submix[2];
            bin[3] = d->vp.hrtf_submix[3];
        }
        vol[0] = va >> 4 & 0xFFF;
        vol[1] = va >> 20;
        vol[2] = vb >> 4 & 0xFFF;
        vol[3] = vb >> 20;
        vol[4] = vc >> 4 & 0xFFF;
        vol[5] = vc >> 20;
        vol[6] = (uint16_t)((vc & 15) << 8 | (vb & 15) << 4 | (va & 15));
        vol[7] = (uint16_t)((vc >> 16 & 15) << 8 | (vb >> 16 & 15) << 4 | (va >> 16 & 15));
    }

    for (int i = 0; i < 8; i++) {
        dbg->bin[i] = (uint8_t)bin[i];
        dbg->vol[i] = vol[i];
    }
    if (s_vstat_on > 0) {
        s_vstat[v].ea = ea_value;
        s_vstat[v].rate = f->rs_rate;
        s_vstat[v].vol0 = vol[0]; s_vstat[v].vol1 = vol[1];
        s_vstat[v].bin0 = (uint8_t)bin[0]; s_vstat[v].bin1 = (uint8_t)bin[1];
    }
    static int route_on = -1;
    if (route_on < 0) route_on = apu_env_on("RECOMP_APU_ROUTE");
    if (route_on > 0)
        voice_route_line(d, v, multipass, ea_value, f->rs_rate, bin, vol);

    if (voice_should_mute(v)) { s_vwhy[v] = 4; return; }
    s_vwhy[v] = 0;

    /* Low-pass filter */
    int fmode = VR_GET(NV_PAVS_VOICE_CFG_MISC, NV_PAVS_VOICE_CFG_MISC_FMODE);
    bool lpf = threed || stereo ? fmode == 1 : (fmode & 1) != 0;
    static int xemu_filter = -1;
    if (xemu_filter < 0) {
        /* the documented one where the title's effects run, the stand-in
         * where they do not */
        const char *e = getenv("RECOMP_APU_FILTER_XEMU");
        xemu_filter = e && *e ? *e != '0' : mcpx_apu_dsp_on();
        fprintf(stderr, "[APU] voice low-pass: %s (RECOMP_APU_FILTER_XEMU)\n",
                xemu_filter ? "as documented (FC0 0 = 8 kHz)" : "stand-in, FC0 0 = open");
    }
    if (lpf) {
        voice_lowpass(d, v, r, 0, channels, left, xemu_filter);
        if (stereo)
            voice_lowpass(d, v, r, 1, channels, right, xemu_filter);
        s_cost_lowpass++;
    }

    /* HRTF processing for 3D voices. RECOMP_APU_HRTF=0 turns it off. */
    static int hrtf_on = -1;
    if (hrtf_on < 0) {
        const char *e = getenv("RECOMP_APU_HRTF");
        hrtf_on = !(e && e[0] == '0');
        fprintf(stderr, "[APU] HRTF filters %s (RECOMP_APU_HRTF)\n", hrtf_on ? "on" : "off");
    }
    if (threed && g_config.audio.hrtf && hrtf_on) {
        uint16_t hrtf_handle =
            (uint16_t)VR_GET(NV_PAVS_VOICE_CFG_HRTF_TARGET, NV_PAVS_VOICE_CFG_HRTF_TARGET_HANDLE);
        if (hrtf_handle != HRTF_NULL_HANDLE) {
            if (s_cost_on > 0) { s_cost_3d++; s_cost_settled += f->hrtf.settled != 0; }
            hrtf_filter_process(&f->hrtf, left, right, buf[2], buf[3]);
            left = buf[2];
            right = buf[3];
            output_channels = 2;
        }
    }

    voice_mix(d, f, mixbins, left, right, output_channels > 1, threed, ea_value, bin, vol);
    if (s_starve_on > 0) {
        float pk = 0.0f;
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            float a = fabsf(left[i]), b2 = fabsf(right[i]);
            if (a > pk) pk = a;
            if (b2 > pk) pk = b2;
        }
        s_vpeak_cur[v] = pk * ea_value;
    }

    /* VP monitor mix */
    if (d->monitor.point == MCPX_APU_DEBUG_MON_VP) {
        float g = 0.0f;
        for (int b = 0; b < 8; b++) {
            float hr = (float)(1 << d->vp.submix_headroom[bin[b]]);
            float bg = attenuate(vol[b]) / hr;
            if (bg > g) g = bg;
        }
        g *= ea_value;
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            sample_buf[i][0] += g * left[i];
            sample_buf[i][1] += g * right[i];
        }
    }
}

#ifdef APU_VP_REF
#include APU_VP_REF
#endif

/* ============================================================
 * VP Frame - Process all voice lists
 *
 * Simplified single-threaded version (no worker threads initially)
 * ============================================================ */

/* RECOMP_APU_TRACE: every 60 VP frames, each active voice's play offset and
 * end offset, in samples (CBO and EBO as the VP holds them). A title that
 * times video or game events off a voice's play position follows this
 * clock; set against the flip count it shows whether audio runs fast or
 * slow relative to the frames. */
static unsigned s_pos_frames;

static VP_DIAG void vp_trace_positions(MCPXAPUState *d)
{
    if (++s_pos_frames % 60)
        return;

    for (int list = 0; list < 3; list++) {
        uint32_t h = d->regs[voice_list_regs[list].top];
        for (int i = 0; h != 0xFFFF && i < MCPX_HW_MAX_VOICES; i++) {
            uint16_t v = (uint16_t)h;
            if (voice_get_mask(d, v, NV_PAVS_VOICE_PAR_STATE,
                               NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE))
                fprintf(stderr, "[APU] voice %u pos=%u/%u\n", (unsigned)v,
                        voice_get_mask(d, v, NV_PAVS_VOICE_PAR_OFFSET,
                                       NV_PAVS_VOICE_PAR_OFFSET_CBO),
                        voice_get_mask(d, v, NV_PAVS_VOICE_PAR_NEXT,
                                       NV_PAVS_VOICE_PAR_NEXT_EBO));
            h = voice_get_mask(d, v, NV_PAVS_VOICE_TAR_PITCH_LINK,
                               NV_PAVS_VOICE_TAR_PITCH_LINK_NEXT_VOICE_HANDLE);
        }
    }
}

void mcpx_apu_vp_frame(MCPXAPUState *d,
                        float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME])
{
    uint64_t cost_t0 = 0;
    if (s_cost_on < 0) {
        const char *e = getenv("RECOMP_APU_HRTF_EXACT");
        g_apu_hrtf_exact = e && e[0] == '1';
        s_cost_on = apu_env_on("RECOMP_PERF") > 0;
    }
    if (s_cost_on > 0) cost_t0 = cost_now();
    if (s_vstat_on < 0)
        vp_stat_init();
    if (s_ring_on < 0)
        s_ring_on = apu_env_on("RECOMP_APU_RING");
    s_fetch_diag = s_vstat_on > 0 || s_ring_on > 0 || s_vdump_voice != -1;
    vpk_adpcm_init();
    voice_array_check(d);
    memset(d->vp.sample_buf, 0, sizeof(d->vp.sample_buf));

    /* RECOMP_APU_LISTS=1 (diagnosis): every 3000 VP frames (2 s), each
     * list's active voices in processing order -- M<bin> a multipass voice
     * reading that bin, >31 a voice sending to the multipass bin */
    static int lists_on = -1;
    static unsigned lists_frame;
    int lists_now;
    if (lists_on < 0) lists_on = apu_env_on("RECOMP_APU_LISTS");
    lists_now = lists_on > 0 && (lists_frame++ % 3000u) == 0;
    for (int list = 0; list < 3; list++) {
        hwaddr top, current, next;
        char line[1600];
        int len = 0;
        top = voice_list_regs[list].top;
        current = voice_list_regs[list].current;
        next = voice_list_regs[list].next;

        d->regs[current] = d->regs[top];
        if (lists_now) {
            uint16_t lv = (uint16_t)d->regs[top];
            int k;
            for (k = 0; lv != 0xFFFF && k < MCPX_HW_MAX_VOICES && len < (int)sizeof line - 24; k++) {
                if (voice_get_mask(d, lv, NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE)) {
                    uint32_t fmt = voice_get_mask(d, lv, NV_PAVS_VOICE_CFG_FMT, 0xFFFFFFFFu);
                    uint32_t vbin = voice_get_mask(d, lv, NV_PAVS_VOICE_CFG_VBIN, 0xFFFFFFFFu);
                    int to31 = 0, b;
                    for (b = 0; b < 6; b++)
                        if (((vbin >> (b * 5)) & 0x1F) == 31) to31 = 1;
                    if ((fmt & 0x1F) == 31 || ((fmt >> 5) & 0x1F) == 31) to31 = 1;
                    if (fmt & NV_PAVS_VOICE_CFG_FMT_MULTIPASS)
                        len += snprintf(line + len, sizeof line - len, " %u:M%u", lv, (fmt >> 16) & 0x1F);
                    else
                        len += snprintf(line + len, sizeof line - len, " %u%s", lv, to31 ? ">31" : "");
                }
                lv = (uint16_t)voice_get_mask(d, lv, NV_PAVS_VOICE_TAR_PITCH_LINK,
                                              NV_PAVS_VOICE_TAR_PITCH_LINK_NEXT_VOICE_HANDLE);
            }
            fprintf(stderr, "[APU-LIST] %s:%s\n", list == 0 ? "2D" : list == 1 ? "3D" : "MP", line[0] && len ? line : " (none)");
        }

        for (int i = 0; d->regs[current] != 0xFFFF; i++) {
            if (i >= MCPX_HW_MAX_VOICES) {
                DPRINTF("Voice list contains invalid entry!\n");
                break;
            }

            uint16_t v = (uint16_t)d->regs[current];
            d->regs[next] = voice_get_mask(d, v, NV_PAVS_VOICE_TAR_PITCH_LINK,
                               NV_PAVS_VOICE_TAR_PITCH_LINK_NEXT_VOICE_HANDLE);

#if defined(__GNUC__)
            /* the next voice's registers and state, on their way while this
             * one plays: each voice's were waited for in turn */
            if (d->regs[next] < MCPX_HW_MAX_VOICES) {
                const MCPXAPUVoiceFilter *nf = &d->vp.filters[d->regs[next]];
                const uint8_t *nr = (const uint8_t *)voice_reg(d, (uint16_t)d->regs[next], 0);
                __builtin_prefetch(nr);
                __builtin_prefetch(nr + 64);
                __builtin_prefetch(&nf->rs_last);
                __builtin_prefetch(&nf->svf);
                __builtin_prefetch(&nf->gain_prev);
            }
#endif
            if (!voice_get_mask(d, v, NV_PAVS_VOICE_PAR_STATE,
                                NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE)) {
                /* One trap at a time: once the front end is trapped, a second
                 * idle voice in the same frame would overwrite FEDECPARAM
                 * before the ISR has read the first. The rest trap on later
                 * frames, after the ISR has resumed the front end. */
                if ((d->regs[NV_PAPU_FECTL] & NV_PAPU_FECTL_FEMETHMODE)
                        != NV_PAPU_FECTL_FEMETHMODE_TRAPPED)
                    fe_method(d, SE2FE_IDLE_VOICE, v);
            } else {
                /* Process voice directly (single-threaded) */
                voice_spin_lock(d, v);
#ifdef APU_VP_REF
                voice_check(d, mixbins, v);
#else
                voice_process(d, mixbins, d->vp.sample_buf, v);
#endif
                voice_spin_unlock(d, v);
                s_cost_voices++;
            }
            d->regs[current] = d->regs[next];
        }
    }

    if (s_cost_on > 0) {
        s_cost_ns += cost_now() - cost_t0;
        if (++s_cost_frames == 1500) {          /* 1500 VP frames: one second */
            fprintf(stderr, "[APU-COST] VP %.0f us a frame, %.1f voices, %.1f 3D (%.0f%% settled), %.1f low-pass, %.1f mixes, %.1f silent%s\n",
                    s_cost_ns / 1e3 / s_cost_frames,
                    (double)s_cost_voices / s_cost_frames, (double)s_cost_3d / s_cost_frames,
                    s_cost_3d ? 100.0 * s_cost_settled / s_cost_3d : 0.0,
                    (double)s_cost_lowpass / s_cost_frames, (double)s_cost_mixes / s_cost_frames, (double)s_cost_silent / s_cost_frames,
                    g_apu_hrtf_exact ? " (HRTF exact)" : "");
            s_cost_frames = s_cost_ns = s_cost_voices = s_cost_3d = s_cost_settled = s_cost_lowpass = s_cost_mixes = s_cost_silent = 0;
        }
    }
    if (starve_on())
        starve_frame_end(mixbins);
    if (s_vstat_on > 0)
        vp_trace_positions(d);
    if (s_vstat_on > 0 || s_vdump_voice != -1)
        vp_stat_report_now();
    if (s_ring_on > 0 && ++s_ring_frames % 1500 == 0)
        vp_ring_report(++s_ring_secs);

    /* VP monitor output */
    if (d->monitor.point == MCPX_APU_DEBUG_MON_VP) {
        int16_t isamp[NUM_SAMPLES_PER_FRAME * 2];
        src_float_to_short_array((float *)d->vp.sample_buf, isamp,
                                 NUM_SAMPLES_PER_FRAME * 2);
        int off = (d->ep_frame_div % 8) * NUM_SAMPLES_PER_FRAME;
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            d->monitor.frame_buf[off + i][0] += isamp[2 * i];
            d->monitor.frame_buf[off + i][1] += isamp[2 * i + 1];
        }
        memset(d->vp.sample_buf, 0, sizeof(d->vp.sample_buf));
        memset(mixbins, 0, sizeof(float) * NUM_MIXBINS * NUM_SAMPLES_PER_FRAME);
    }
}

/* ============================================================
 * VP Init / Finalize / Reset
 * ============================================================ */

void mcpx_apu_vp_init(MCPXAPUState *d)
{
    /* Single-threaded - no worker dispatch needed */
    (void)d;
}

/* Shutdown, after the frame thread has stopped: close the voice dumps, free
 * the ring monitors and clear the statistics, so a new instance reads the
 * switches again and starts from nothing. */
void mcpx_apu_vp_finalize(MCPXAPUState *d)
{
    (void)d;
    if (s_vdump)
        fclose(s_vdump);
    s_vdump = NULL;
    for (unsigned v = 0; v < MCPX_HW_MAX_VOICES; v++) {
        if (s_vdump_all[v])
            fclose(s_vdump_all[v]);
        s_vdump_all[v] = NULL;
        free(s_ring[v]);
        s_ring[v] = NULL;
    }
    memset(s_vdump_failed, 0, sizeof(s_vdump_failed));
    memset(s_vstat, 0, sizeof(s_vstat));
    s_vstat_on = -1;
    s_vdump_voice = -1;
    s_vstat_frames = s_vstat_secs = s_pos_frames = 0;
    s_ring_on = -1;
    s_ring_logged = 0;
    s_ring_frames = s_ring_secs = 0;
}

void mcpx_apu_vp_reset(MCPXAPUState *d)
{
    d->vp.ssl_base_page = 0;
    d->vp.hrtf_headroom = 0;
    memset(d->vp.ssl, 0, sizeof(d->vp.ssl));
    memset(d->vp.hrtf_submix, 0, sizeof(d->vp.hrtf_submix));
    memset(d->vp.submix_headroom, 0, sizeof(d->vp.submix_headroom));
    memset((void *)d->vp.voice_locked, 0, sizeof(d->vp.voice_locked));
    for (int v = 0; v < MCPX_HW_MAX_VOICES; v++) {
        hrtf_filter_init(&d->vp.filters[v].hrtf);
    }
}
