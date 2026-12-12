/*
 * MCPX APU State Structures (adapted from xemu)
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

#pragma once

#include "apu_shim.h"
#include "apu_regs.h"
#include "apu_debug.h"
#include "apu_vp_kern.h"            /* the inner loops */

#include "dsp/dsp.h"     /* the GP and EP: DSPState */

/* ============================================================
 * SVF (State Variable Filter) - from vp/svf.h
 * ============================================================ */

#define flush_to_zero(x) (x)
#define F_LP 1
#define F_HP 2
#define F_BP 3
#define F_BR 4
#define F_AP 5
#define F_R  1

typedef struct {
    float f;
    float q;
    float qnrm;
    float h;
    float b;
    float l;
    float p;
    float n;
    float *op;
} sv_filter;

static inline void setup_svf(sv_filter *sv, float fc, float q, int t) {
    sv->f = fc;
    sv->q = q;
    sv->qnrm = (float)sqrt(sv->q / 2.0 + 0.01);
    switch (t) {
    case F_LP: sv->op = &(sv->l); break;
    case F_HP: sv->op = &(sv->h); break;
    case F_BP: sv->op = &(sv->b); break;
    case F_BR: sv->op = &(sv->n); break;
    default:   sv->op = &(sv->p); break;
    }
}

static inline float run_svf(sv_filter *sv, float in) {
    float out;
    in = sv->qnrm * in;
    for (int i = 0; i < F_R; i++) {
        sv->b = flush_to_zero(sv->b - sv->b * sv->b * sv->b * 0.001f);
        sv->h = flush_to_zero(in - sv->l - sv->q * sv->b);
        sv->b = sv->b + sv->f * sv->h;
        sv->l = flush_to_zero(sv->l + sv->f * sv->b);
        sv->n = sv->l + sv->h;
        sv->p = sv->l - sv->h;
        out = *(sv->op);
        in = out;
    }
    return out;
}

/* ============================================================
 * HRTF Filter - from vp/hrtf.h
 * ============================================================ */

#define HRTF_SAMPLES_PER_FRAME  NUM_SAMPLES_PER_FRAME
#define HRTF_NUM_TAPS           31
#define HRTF_MAX_DELAY_SAMPLES  42
#define HRTF_PARAM_SMOOTH_ALPHA 0.01f
/* h2nx: a frame's filter reads this far back: the taps, the delay and one
 * for its fraction, rounded up to whole vectors */
#define HRTF_HIST               76
/* the taps as they are kept: last first, with a zero either side (hrtf_fold) */
#define HRTF_KEPT               (HRTF_NUM_TAPS + 2)
#define HRTF_FOLD_TAPS          (HRTF_NUM_TAPS + 1)

typedef struct {
    int settled;    /* h2nx: smoothing no longer changes the parameters */
    bool mono;      /* h2nx: both ears hear one source, hist[0]: hist[1] is old */
    float itd_cur;
    float itd_tar;
    float cur[2][HRTF_KEPT];
    float tar[2][HRTF_KEPT];
    /* each channel's last HRTF_HIST samples, oldest first, and room for the
     * frame's own after them */
    float hist[2][HRTF_HIST + HRTF_SAMPLES_PER_FRAME];
} HrtfFilter;

static inline void hrtf_filter_init(HrtfFilter *f) {
    memset(f, 0, sizeof(*f));
}

static inline void hrtf_filter_clear_history(HrtfFilter *f) {
    memset(f->hist, 0, sizeof(f->hist));
    f->mono = false;
}

static inline void
hrtf_filter_set_target_params(HrtfFilter *f, float hrir_coeff[2][HRTF_NUM_TAPS],
                              float itd) {
    f->itd_tar = fmaxf(-(float)HRTF_MAX_DELAY_SAMPLES,
                        fminf(itd, (float)HRTF_MAX_DELAY_SAMPLES));
    f->settled = 0;
    for (int ch = 0; ch < 2; ch++) {
        float *tar = f->tar[ch] + HRTF_NUM_TAPS;    /* tar[-k]: tap k */
        float s = 0.0f;
        for (int k = 0; k < HRTF_NUM_TAPS; k++) {
            s += fabsf(hrir_coeff[ch][k]);
        }
        /* h2nx: was `break`, which left the right channel's targets
         * unset whenever the left's needed no normalising */
        if (s == 0.0f)
            s = 1.0f;
        for (int k = 0; k < HRTF_NUM_TAPS; k++) {
            tar[-k] = hrir_coeff[ch][k] / s;
        }
    }
}

static inline float hrtf_filter_smooth_param(float cur, float tar) {
    return cur + HRTF_PARAM_SMOOTH_ALPHA * (tar - cur);
}

/* h2nx: once a step changes nothing (a float approach stalls short of
 * its target and stays there), later steps would change nothing either
 * until new targets arrive: skip them. The output is the same. */
static inline void hrtf_filter_step_parameters(HrtfFilter *f) {
    int changed = 0;
    if (f->settled)
        return;
    for (int ch = 0; ch < 2; ch++) {
        for (int k = 1; k <= HRTF_NUM_TAPS; k++) {
            float n = hrtf_filter_smooth_param(f->cur[ch][k], f->tar[ch][k]);
            changed |= n != f->cur[ch][k];
            f->cur[ch][k] = n;
        }
    }
    {
        float n = hrtf_filter_smooth_param(f->itd_cur, f->itd_tar);
        changed |= n != f->itd_cur;
        f->itd_cur = n;
    }
    f->settled = !changed;
}

/* h2nx: n of hrtf_filter_step_parameters' steps at once. Each step moves
 * a value alpha of the way to its target, so n of them leave (1-alpha)^n of
 * the gap. Settled once nothing is left to move by a float's worth. */
static inline void hrtf_filter_advance(HrtfFilter *f, int n)
{
    static float keep[HRTF_SAMPLES_PER_FRAME + 1];
    int still = 0;
    float kn;
    if (f->settled || n <= 0)
        return;
    if (n > HRTF_SAMPLES_PER_FRAME)
        n = HRTF_SAMPLES_PER_FRAME;
    if (keep[n] == 0.0f)
        keep[n] = powf(1.0f - HRTF_PARAM_SMOOTH_ALPHA, (float)n);
    kn = keep[n];
    for (int ch = 0; ch < 2; ch++) {
        float *cc = f->cur[ch];
        const float *ct = f->tar[ch];
        for (int k = 0; k < HRTF_KEPT; k++) {
            float g = cc[k] - ct[k];
            int far = fabsf(g) > 1e-7f;
            cc[k] = ct[k] + (far ? g * kn : 0.0f);
            still |= far;
        }
    }
    {
        float g = f->itd_cur - f->itd_tar;
        if (fabsf(g) > 1e-4f) { f->itd_cur = f->itd_tar + g * kn; still = 1; }
        else f->itd_cur = f->itd_tar;
    }
    f->settled = !still;
}

/* h2nx: with one delay and one set of taps for a whole frame the delay's
 * fraction folds into the taps --
 * sum_k c[k] (w0 r[-k] + f r[-k-1]) = sum_j r[-j] (w0 c[j] + f c[j-1]) --
 * 32 of them, oldest sample first in hr, and a whole delay in di. The HRTF
 * was the audio thread's largest cost, and the audio thread a whole core
 * in Halo 2 combat on the Switch (run 22, 2026-12-07). */
static inline void hrtf_fold(const HrtfFilter *f, float hr[2][HRTF_FOLD_TAPS], int di[2])
{
    for (int ch = 0; ch < 2; ch++) {
        const float *c = f->cur[ch];
        float d = f->itd_cur * (ch == 0 ? +1.0f : -1.0f);
        if (d < 0.0f) d = 0.0f;
        di[ch] = (int)d;
        float fr = d - di[ch], w0 = 1.0f - fr;
        for (int j = 0; j < HRTF_FOLD_TAPS; j++)
            hr[ch][j] = c[j] * w0 + c[j + 1] * fr;
    }
}

/* g_apu_hrtf_exact (RECOMP_APU_HRTF_EXACT=1, apu_vp.c): the per-sample
 * smoothing and delay of xemu's. Otherwise a moving source is filtered as at
 * the frame's start and as at its end (a frame's smoothing later), each
 * sample a straight blend of the two: in combat every source moves, and the
 * per-sample path was a whole core on the Switch (run 23). Against the exact
 * path, a source moving every 3 frames differs by 45 dB below the signal
 * (desktop test, 2026-12-07). */
extern int g_apu_hrtf_exact;

/* in: the two ears' source, the same array for one. */
static inline void hrtf_filter_process(HrtfFilter *f,
                                       const float *in0, const float *in1,
                                       float *out0, float *out1) {
    float h0[2][HRTF_FOLD_TAPS] VPK_ALIGN, h1[2][HRTF_FOLD_TAPS] VPK_ALIGN;
    float *out[2] = { out0, out1 };
    const float *at[2];             /* the frame's first sample */
    int d0[2], d1[2];
    bool one = in0 == in1;

    if (!one && f->mono)
        memcpy(f->hist[1], f->hist[0], HRTF_HIST * sizeof(float));
    f->mono = one;
    memcpy(f->hist[0] + HRTF_HIST, in0, HRTF_SAMPLES_PER_FRAME * sizeof(float));
    if (!one)
        memcpy(f->hist[1] + HRTF_HIST, in1, HRTF_SAMPLES_PER_FRAME * sizeof(float));
    at[0] = f->hist[0] + HRTF_HIST;
    at[1] = one ? at[0] : f->hist[1] + HRTF_HIST;

    if (f->settled) {
        hrtf_fold(f, h0, d0);
        for (int ch = 0; ch < 2; ch++)
            vpk_fir32(out[ch], at[ch] - d0[ch] - (HRTF_FOLD_TAPS - 1), h0[ch]);
    } else if (!g_apu_hrtf_exact) {
        hrtf_fold(f, h0, d0);
        hrtf_filter_advance(f, HRTF_SAMPLES_PER_FRAME);
        hrtf_fold(f, h1, d1);
        for (int ch = 0; ch < 2; ch++) {
            if (d0[ch] == d1[ch]) {
                for (int j = 0; j < HRTF_FOLD_TAPS; j++)
                    h1[ch][j] -= h0[ch][j];
                vpk_fir32_move(out[ch], at[ch] - d0[ch] - (HRTF_FOLD_TAPS - 1), h0[ch], h1[ch]);
            } else {
                float y1[HRTF_SAMPLES_PER_FRAME] VPK_ALIGN;
                vpk_fir32(out[ch], at[ch] - d0[ch] - (HRTF_FOLD_TAPS - 1), h0[ch]);
                vpk_fir32(y1, at[ch] - d1[ch] - (HRTF_FOLD_TAPS - 1), h1[ch]);
                for (int n = 0; n < HRTF_SAMPLES_PER_FRAME; n++)
                    out[ch][n] += (n + 1) * (1.0f / HRTF_SAMPLES_PER_FRAME) * (y1[n] - out[ch][n]);
            }
        }
    } else {
        for (int n = 0; n < HRTF_SAMPLES_PER_FRAME; n++) {
            hrtf_filter_step_parameters(f);
            for (int ch = 0; ch < 2; ch++) {
                const float *c = f->cur[ch] + HRTF_NUM_TAPS;    /* c[-k]: tap k */
                float d = f->itd_cur * (ch == 0 ? +1.0f : -1.0f), y = 0.0f;
                if (d < 0.0f) d = 0.0f;
                int di = (int)d;
                float fr = d - di;
                const float *r = at[ch] + n - di;
                for (int k = 0; k < HRTF_NUM_TAPS; k++)
                    y += c[-k] * (r[-k] * (1.0f - fr) + r[-k - 1] * fr);
                out[ch][n] = y;
            }
        }
    }

    memmove(f->hist[0], f->hist[0] + HRTF_SAMPLES_PER_FRAME, HRTF_HIST * sizeof(float));
    if (!one)
        memmove(f->hist[1], f->hist[1] + HRTF_SAMPLES_PER_FRAME, HRTF_HIST * sizeof(float));
}

/* ============================================================
 * ADPCM Decoder - from vp/adpcm.h
 * ============================================================ */

static inline int adpcm_decode_block(int16_t *outbuf, const uint8_t *inbuf,
                                      size_t inbufsize, int channels) {
    #define ADPCM_CLIP(data, mn, mx) \
        if ((data) > (mx)) data = mx; \
        else if ((data) < (mn)) data = mn;

    static const uint16_t step_table[89] = {
        7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,
        34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,
        157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,
        724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,
        3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,
        15289,16818,18500,20350,22385,24623,27086,29794,32767
    };
    static const int index_table[] = { -1, -1, -1, -1, 2, 4, 6, 8 };

    int samples = 1, chunks;
    int32_t pcmdata[2];
    int8_t index[2];

    if (inbufsize < (uint32_t)channels * 4) return 0;

    for (int ch = 0; ch < channels; ch++) {
        *outbuf++ = pcmdata[ch] = (int16_t)(inbuf[0] | (inbuf[1] << 8));
        /* The fourth header byte is RESERVED, not validated: the MCPX does not
         * refuse a block over it, and titles ship blocks where it is non-zero
         * (Jet Set Radio Future ends every ADPCM buffer in a 0x08 pad, and
         * 3.5-4.4% of its blocks were silenced by this test). The step index
         * is clamped for the same reason -- and it must be clamped, not
         * trusted, because step_table has 89 entries. Refusing either returned
         * 0 AFTER the first sample of each channel had been written. */
        index[ch] = (int8_t)inbuf[2];
        ADPCM_CLIP(index[ch], 0, 88);
        inbufsize -= 4;
        inbuf += 4;
    }

    chunks = (int)(inbufsize / (channels * 4));
    samples += chunks * 8;

    while (chunks--) {
        for (int ch = 0; ch < channels; ++ch) {
            for (int i = 0; i < 4; ++i) {
                int step = step_table[index[ch]], delta = step >> 3;
                if (*inbuf & 1) delta += (step >> 2);
                if (*inbuf & 2) delta += (step >> 1);
                if (*inbuf & 4) delta += step;
                if (*inbuf & 8) delta = -delta;
                pcmdata[ch] += delta;
                index[ch] += index_table[*inbuf & 0x7];
                ADPCM_CLIP(index[ch], 0, 88);
                ADPCM_CLIP(pcmdata[ch], -32768, 32767);
                outbuf[i * 2 * channels] = (int16_t)pcmdata[ch];

                step = step_table[index[ch]]; delta = step >> 3;
                if (*inbuf & 0x10) delta += (step >> 2);
                if (*inbuf & 0x20) delta += (step >> 1);
                if (*inbuf & 0x40) delta += step;
                if (*inbuf & 0x80) delta = -delta;
                pcmdata[ch] += delta;
                index[ch] += index_table[(*inbuf >> 4) & 0x7];
                ADPCM_CLIP(index[ch], 0, 88);
                ADPCM_CLIP(pcmdata[ch], -32768, 32767);
                outbuf[(i * 2 + 1) * channels] = (int16_t)pcmdata[ch];
                inbuf++;
            }
            outbuf++;
        }
        outbuf += channels * 7;
    }
    #undef ADPCM_CLIP
    return samples;
}

/* ============================================================
 * VP State (from vp/vp.h)
 * ============================================================ */

typedef struct MCPXAPUState MCPXAPUState;

typedef struct MCPXAPUVPSSLData {
    uint32_t base[MCPX_HW_SSLS_PER_VOICE];
    uint8_t count[MCPX_HW_SSLS_PER_VOICE];
    int ssl_index;
    int ssl_seg;
} MCPXAPUVPSSLData;

typedef struct MCPXAPUVoiceFilter {
    uint16_t voice;
    float resample_buf[NUM_SAMPLES_PER_FRAME * 2];
    SRC_STATE *resampler;
    /* Linear-interpolation resampler state (voice_resample): the source
     * sample the next output comes at or after, the one after it if that has
     * been fetched (rs_ahead), and where the output is from the first on. */
    float rs_last[2], rs_next[2];
    uint64_t rs_pos;            /* 32.32 fixed point */
    int   rs_ahead;
    int   rs_have;
    float pitch_key;            /* the pitch rs_step was made from */
    uint64_t rs_step;           /* source samples an output, 32.32 */
    float rs_rate;
    /* the low-pass: each channel's state (run_svf's b and l) and its
     * coefficients, made from the FC word svf_key */
    struct {
        float b, l, fc, q, qn;
        uint32_t key;
        bool made;
    } svf[2];
    /* h2nx: the DLS2 low-pass as a biquad (apu_vp.c voice_lowpass):
     * per channel its state (z1, z2), its coefficients and what they were
     * made from (the FC word, -1 none yet) */
    float bq_z[2][2];
    float bq_c[2][5];
    int32_t bq_key[2];
    HrtfFilter hrtf;
    float gain_prev[8];     /* each bin's gain at the end of the last frame */
    bool gain_valid;
} MCPXAPUVoiceFilter;

typedef struct VoiceWorkItem {
    int voice;
    int list;
} VoiceWorkItem;

typedef struct VoiceWorker {
    QemuThread thread;
    float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];
    float sample_buf[NUM_SAMPLES_PER_FRAME][2];
    VoiceWorkItem queue[MCPX_HW_MAX_VOICES];
    int queue_len;
} VoiceWorker;

typedef struct VoiceWorkDispatch {
    QemuMutex lock;
    int num_workers;
    VoiceWorker *workers;
    bool workers_should_exit;
    QemuCond work_pending;
    uint64_t workers_pending;
    QemuCond work_finished;
    float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];
    VoiceWorkItem queue[MCPX_HW_MAX_VOICES];
    int queue_len;
} VoiceWorkDispatch;

typedef struct MCPXAPUVPState {
    MemoryRegion mmio;
    VoiceWorkDispatch voice_work_dispatch;
    MCPXAPUVoiceFilter filters[MCPX_HW_MAX_VOICES];

    int ssl_base_page;
    MCPXAPUVPSSLData ssl[MCPX_HW_MAX_VOICES];
    uint8_t hrtf_headroom;
    uint8_t hrtf_submix[4];
    uint8_t submix_headroom[NUM_MIXBINS];
    float sample_buf[NUM_SAMPLES_PER_FRAME][2];
    volatile uint8_t voice_locked[MCPX_HW_MAX_VOICES];
    volatile LONG voice_spin[MCPX_HW_MAX_VOICES];   /* see voice_spin_lock */

    struct {
        int current_entry;
        struct {
            float hrir[2][HRTF_NUM_TAPS];
            float itd;
        } entries[HRTF_ENTRY_COUNT];
    } hrtf;

    uint32_t inbuf_sge_handle;
    uint32_t outbuf_sge_handle;
} MCPXAPUVPState;

/* ============================================================
 * GP/EP State (from dsp/gp_ep.h)
 * ============================================================ */

typedef struct MCPXAPUGPState {
    bool realtime;
    MemoryRegion mmio;
    DSPState *dsp;
    uint32_t regs[0x10000];
} MCPXAPUGPState;

typedef struct MCPXAPUEPState {
    bool realtime;
    MemoryRegion mmio;
    DSPState *dsp;
    uint32_t regs[0x10000];
} MCPXAPUEPState;

/* ============================================================
 * Main APU State (from apu_int.h)
 * ============================================================ */

struct MCPXAPUState {
    /*< private >*/
    PCIDevice parent_obj;
    /*< public >*/

    bool exiting;
    bool set_irq;

    QemuThread apu_thread;
    QemuMutex lock;
    QemuCond cond;
    QemuCond idle_cond;
    bool pause_requested;
    bool is_idle;

    MemoryRegion *ram;
    uint8_t *ram_ptr;
    MemoryRegion mmio;

    MCPXAPUVPState vp;
    MCPXAPUGPState gp;
    MCPXAPUEPState ep;

    uint32_t regs[0x20000];

    /* The sequencer's sample counter (what XGSCNT reads back). Resets when
     * the title writes XGSCNT; advances 48 kHz while the sequencer runs. */
    uint64_t sample_count;

    int ep_frame_div;
    int sleep_acc_us;
    int frame_count;
    int64_t frame_count_time_ms;
    int64_t next_frame_time_us;
    int pace_q_seen;            /* device queue at the last pacing decision */
    int64_t pace_drain_us;      /* when that queue last fell or sat below high */
    bool pace_stalled;          /* device stopped consuming: host-clock pacing,
                                 * periods dropped (mcpx_apu_pace_step) */
    bool seq_ran;               /* the VP has rendered since the sequencer last
                                 * stayed off (mcpx_apu_frame_kind) */
    bool seq_off;               /* the sequencer reads off; since seq_off_us */
    int64_t seq_off_us;

    struct {
        struct {
            int backoff, ok, speedup;
        } pacing;
        struct {
            int64_t last_us;
            int64_t min_us, max_us, sum_us;
            int count;
        } deviation;
        int queued_bytes_min, queued_bytes_max;
        int64_t queued_bytes_sum;
        int queued_bytes_count;
    } throttle;

    struct {
        McpxApuDebugMonitorPoint point;
        int16_t frame_buf[256][2];
        void *stream; /* SDL_AudioStream* - stubbed */
        int queued_bytes_low, queued_bytes_high;
    } monitor;
};

/* ============================================================
 * Forward declarations for APU sub-module functions
 * ============================================================ */

/* VP functions */
void mcpx_apu_vp_init(MCPXAPUState *d);
void mcpx_apu_vp_finalize(MCPXAPUState *d);
void mcpx_apu_vp_frame(MCPXAPUState *d, float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME]);
void mcpx_apu_vp_reset(MCPXAPUState *d);

/* DSP functions (stubbed) */
void mcpx_apu_dsp_init(MCPXAPUState *d);
void mcpx_apu_dsp_finalize(MCPXAPUState *d);
void mcpx_apu_update_dsp_preference(MCPXAPUState *d);
void mcpx_apu_dsp_frame(MCPXAPUState *d, float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME]);
void mcpx_apu_dsp_ack_poll(MCPXAPUState *d);
/* The title's DSP programs (apu_gpep.c) */
int mcpx_apu_dsp_on(void);
int mcpx_apu_dsp_running(MCPXAPUState *d);
void mcpx_apu_dsp_rst_write(MCPXAPUState *d, int ep, uint32_t val);
uint32_t mcpx_apu_dsp_reg_read(uint32_t addr);
void mcpx_apu_dsp_reg_write(MCPXAPUState *d, uint32_t addr, uint32_t val);
void mcpx_apu_gpep_init(MCPXAPUState *d);
void mcpx_apu_gpep_poll(MCPXAPUState *d);
int mcpx_apu_gpep_frame(MCPXAPUState *d, float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME]);

/* Monitor (host output): call after each 32-sample frame; on the last frame
 * of an EP period it adds the software mixer and test tone to frame_buf and
 * hands those 256 samples to the device. */
void mcpx_apu_monitor_frame(MCPXAPUState *d);

/* Frame-thread pacing at an EP-period boundary: 0 = render the next period
 * now, else microseconds to wait before asking again. See apu_core.c. */
int64_t mcpx_apu_pace_step(MCPXAPUState *d, int64_t now_us);
/* The period pace_step admitted was rendered: spend its credit. A pass that
 * renders nothing (front end trapped) spends none. */
void mcpx_apu_pace_rendered(MCPXAPUState *d);

/* What the frame thread does with the next 32-sample frame, from SECTL and
 * FECTL: render it through the VP, nothing while the front end is trapped or
 * the sequencer is briefly stopped, or a lightweight frame (software mixer and
 * test tone only). See apu_core.c. */
enum {
    APU_FRAME_RENDER,
    APU_FRAME_TRAPPED,
    APU_FRAME_HELD,
    APU_FRAME_LIGHT,
};
int mcpx_apu_frame_kind(MCPXAPUState *d, int64_t now_us);

/* Host starvation accounting (RECOMP_AUDIO_HOST; see apu_core.c). The
 * deficit is the wall clock since the baseline, in samples, less what the
 * device consumed; ref is the part of it already accounted for, as
 * reported loss or as jitter and clock drift. Only a device that ran dry
 * (its queue seen empty: an underrun) can have inserted silence, so a rise
 * with no dry spell behind it is the device's clock, never loss. */
typedef struct {
    int64_t  t0_us;             /* baseline wall time */
    uint64_t played0;           /* device samples consumed at the baseline */
    int64_t  deficit;           /* at the last step, samples */
    double   ref;               /* deficit accounted for, samples */
    int64_t  ref_us;            /* last step */
    int      dry;               /* ran dry since the last report */
} ApuStarve;
void apu_starve_rebase(ApuStarve *s, int64_t now_us, uint64_t played);
/* One submit: the samples of silence the device inserted since the last
 * report, once they exceed `jitter` (one device buffer), else 0. `dry`: the
 * device ran dry since the previous step. */
int64_t apu_starve_step(ApuStarve *s, int64_t now_us, uint64_t played,
                        int jitter, int dry);

/* Debug globals */
extern MCPXAPUState *g_state;
extern struct McpxApuDebug g_dbg, g_dbg_cache;
extern int g_dbg_voice_monitor;
extern uint64_t g_dbg_muted_voices[4];

/* RECOMP_APU_TRACE: idle-voice traps against the frames that ran. Traps are
 * counted under the APU lock, the rest by the frame thread. */
typedef struct {
    unsigned traps;             /* front-end traps latched (fe_method) */
    unsigned se_frames;         /* VP/DSP frames run (se_frame), cumulative */
    unsigned fe_trapped_frames; /* frames that found FECTL trapped */
} ApuIrqStats;
extern ApuIrqStats apu_irq_stats;
