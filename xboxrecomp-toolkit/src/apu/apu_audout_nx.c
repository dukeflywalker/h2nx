/**
 * Nintendo Switch audio output: the xa2_* contract of apu_xaudio2.h on
 * libnx's audout.
 *
 * h2nx, after SSX3NX's Switch backend (its toolkit patch, apu_xaudio2.c,
 * GPL-3.0-only, itself after OpenTrickyNX): SDL's Switch audio driver keeps one
 * buffer at the device and waits for it to finish before taking the next,
 * which stutters. Here NX_BUFS device buffers stay queued. The APU frame
 * thread pushes each EP period into a ring (single producer); a feeder thread
 * refills every buffer the device releases from it (single consumer). A dry
 * ring holds the last sample and lets it decay instead of stepping to zero,
 * and sound coming back is cross-faded in over 2 ms.
 *
 * Pacing (mcpx_apu_pace_step) reads xa2_queued_samples: the ring's depth,
 * kept between the marks the buffer size and count give (21 to 43 ms). The
 * device's own NX_BUFS x NX_SAMPLES (128 ms) sit behind that: SSX3NX found
 * 4 x 512 ran dry and crackled while a game streamed music and speech from
 * the SD card.
 *
 * A buffer the device gives back is refilled when the ring can fill all of
 * it: the device has others to play meanwhile. Until run 64 it was refilled
 * at once with what there was and the rest faded out, a pop, whenever the
 * APU had been held up some 10 ms, with five full buffers still queued.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apu_xaudio2.h"

#if defined(__SWITCH__)
#include <switch.h>
#include <malloc.h>
#include <pthread.h>

#define NX_RATE        48000
#define NX_BUFS        6
#define NX_SAMPLES     1024                  /* per device buffer: 21.3 ms */
#define RING_FRAMES    16384u                /* power of two, ~340 ms */
#define PACE_BUF       256                   /* what xa2_get_buffer_size reports */

static int16_t g_ring[RING_FRAMES * 2];
static volatile uint32_t g_wr, g_rd;         /* frames, wrap freely */
static AudioOutBuffer g_buf[NX_BUFS];
static void *g_mem[NX_BUFS];
static pthread_t g_feeder;
static volatile int g_stop, g_on;
static int g_num_bufs = 8;
static volatile unsigned g_underruns;
static volatile uint64_t g_played;           /* frames taken off the ring */
static volatile int g_started;               /* sound has been submitted */
static int g_wait_max, g_gap_max;            /* ms, for xa2_nx_report */

static int env_int(const char *name, int def, int lo, int hi)
{
    const char *e = getenv(name);
    int v;
    if (!e || !*e) return def;
    v = atoi(e);
    return v < lo ? lo : v > hi ? hi : v;
}

static void fill(AudioOutBuffer *b)
{
    int16_t *out = (int16_t *)b->buffer;
    uint32_t rd = g_rd;
    uint32_t avail = __atomic_load_n(&g_wr, __ATOMIC_ACQUIRE) - rd;
    uint32_t take = avail < NX_SAMPLES ? avail : NX_SAMPLES, i;
    static float last[2], hold[2];
    static int starved, xf = 96;

    for (i = 0; i < take; i++) {
        uint32_t at = ((rd + i) & (RING_FRAMES - 1)) * 2;
        float l = g_ring[at], r = g_ring[at + 1];
        if (starved) { starved = 0; xf = 0; hold[0] = last[0]; hold[1] = last[1]; }
        if (xf < 96) {
            float f = (float)(++xf) / 96.0f;
            hold[0] *= 0.9917f; hold[1] *= 0.9917f;
            l = hold[0] + (l - hold[0]) * f;
            r = hold[1] + (r - hold[1]) * f;
        }
        last[0] = l; last[1] = r;
        out[i * 2] = (int16_t)l;
        out[i * 2 + 1] = (int16_t)r;
    }
    if (take < NX_SAMPLES) {
        starved = 1;
        for (; i < NX_SAMPLES; i++) {
            last[0] *= 0.9917f; last[1] *= 0.9917f;
            out[i * 2] = (int16_t)last[0];
            out[i * 2 + 1] = (int16_t)last[1];
        }
        if (g_started)
            __atomic_fetch_add(&g_underruns, 1, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&g_rd, rd + take, __ATOMIC_RELEASE);
    g_played += take;
    b->data_size = (u64)NX_SAMPLES * 2 * sizeof(int16_t);
    b->data_offset = 0;
}

#define NX_KEEP 2                             /* buffers left to play when a short one is better than none */

/* Until the ring holds a device buffer's worth, or the device is nearly out. */
static void wait_for_sound(void)
{
    int ms;
    for (ms = 0; ms < 100 && !g_stop && g_started; ms++) {
        u32 left = 0;
        if (xa2_queued_samples() >= NX_SAMPLES)
            break;
        if (R_FAILED(audoutGetAudioOutBufferCount(&left)) ? ms >= 40 : left <= NX_KEEP)
            break;
        svcSleepThread(1000000ll);
    }
    if (ms > __atomic_load_n(&g_wait_max, __ATOMIC_RELAXED))
        __atomic_store_n(&g_wait_max, ms, __ATOMIC_RELAXED);
}

/* For the [CPU] line: device buffers that were filled short, the longest wait
 * for one's worth of sound and the longest the APU went without making a
 * period (ms), since the last call. */
void xa2_nx_report(unsigned *dry, int *wait_ms, int *gap_ms)
{
    static unsigned seen;
    unsigned u = __atomic_load_n(&g_underruns, __ATOMIC_RELAXED);
    *dry = u - seen;
    seen = u;
    *wait_ms = __atomic_exchange_n(&g_wait_max, 0, __ATOMIC_RELAXED);
    *gap_ms = __atomic_exchange_n(&g_gap_max, 0, __ATOMIC_RELAXED);
}

static void *feeder(void *unused)
{
    (void)unused;
    { extern void xbox_nx_thread_name(const char *); xbox_nx_thread_name("AUDOUT"); }
    {   /* h2nx: a pthread starts on core 0 alone at the lowest priority,
         * behind the game thread; this one hands over a buffer every 21 ms
         * and must not be late. As the APU's (apu_core.c). */
        extern void xbox_switch_thread_core(int ideal);      /* win32_compat.c */
        extern void xbox_switch_host_priority(int priority);
        xbox_switch_thread_core(1);
        xbox_switch_host_priority(2 /* THREAD_PRIORITY_HIGHEST */);
    }
    while (!g_stop) {
        AudioOutBuffer *rel = NULL;
        u32 n = 0;
        if (R_FAILED(audoutWaitPlayFinish(&rel, &n, 100000000ull)) || !rel || !n)
            continue;
        wait_for_sound();
        fill(rel);
        audoutAppendAudioOutBuffer(rel);
    }
    return NULL;
}

int xa2_init(void)
{
    size_t bytes = ((size_t)NX_SAMPLES * 2 * sizeof(int16_t) + 0xFFF) & ~(size_t)0xFFF;
    int i;
    Result rc;

    if (g_on) return 1;
    g_num_bufs = env_int("RECOMP_AUDIO_BUF_COUNT", 8, 2, 16);
    rc = audoutInitialize();
    if (R_FAILED(rc)) {
        fprintf(stderr, "[AUDOUT] audoutInitialize failed: 0x%x\n", (unsigned)rc);
        return 0;
    }
    rc = audoutStartAudioOut();
    if (R_FAILED(rc)) {
        fprintf(stderr, "[AUDOUT] audoutStartAudioOut failed: 0x%x\n", (unsigned)rc);
        audoutExit();
        return 0;
    }
    for (i = 0; i < NX_BUFS; i++) {
        g_mem[i] = memalign(0x1000, bytes);
        if (!g_mem[i]) {
            fprintf(stderr, "[AUDOUT] out of memory\n");
            return 0;
        }
        memset(g_mem[i], 0, bytes);
        memset(&g_buf[i], 0, sizeof g_buf[i]);
        g_buf[i].buffer = g_mem[i];
        g_buf[i].buffer_size = bytes;
        g_buf[i].data_size = (u64)NX_SAMPLES * 2 * sizeof(int16_t);
        audoutAppendAudioOutBuffer(&g_buf[i]);
    }
    g_stop = 0;
    if (pthread_create(&g_feeder, NULL, feeder, NULL) != 0) {
        fprintf(stderr, "[AUDOUT] cannot start the feeder thread\n");
        return 0;
    }
    g_on = 1;
    fprintf(stderr, "[AUDOUT] audio on: %u Hz, %u channels, %d x %d-sample device buffers\n",
            (unsigned)audoutGetSampleRate(), (unsigned)audoutGetChannelCount(), NX_BUFS, NX_SAMPLES);
    return 1;
}

void xa2_shutdown(void)
{
    int i;
    if (!g_on) return;
    g_stop = 1;
    pthread_join(g_feeder, NULL);
    audoutStopAudioOut();
    audoutExit();
    for (i = 0; i < NX_BUFS; i++) {
        free(g_mem[i]);
        g_mem[i] = NULL;
    }
    g_on = 0;
    fprintf(stderr, "[AUDOUT] shut down (%u underruns)\n", g_underruns);
}

int xa2_is_active(void) { return g_on; }

/* One EP period into the ring. Dropped (whole) if it would overrun: pacing
 * keeps the ring far below its size. */
int xa2_submit_samples(const int16_t *samples, int num_samples)
{
    uint32_t wr = g_wr, rd, i;
    if (!g_on || num_samples <= 0) return 0;
    {
        static u64 last;
        u64 now = armGetSystemTick();
        int ms = last ? (int)(armTicksToNs(now - last) / 1000000u) : 0;
        last = now;
        if (ms > __atomic_load_n(&g_gap_max, __ATOMIC_RELAXED))
            __atomic_store_n(&g_gap_max, ms, __ATOMIC_RELAXED);
    }
    rd = __atomic_load_n(&g_rd, __ATOMIC_ACQUIRE);
    if (wr - rd + (uint32_t)num_samples > RING_FRAMES)
        return 0;
    for (i = 0; i < (uint32_t)num_samples; i++) {
        uint32_t at = ((wr + i) & (RING_FRAMES - 1)) * 2;
        g_ring[at] = samples[i * 2];
        g_ring[at + 1] = samples[i * 2 + 1];
    }
    __atomic_store_n(&g_wr, wr + (uint32_t)num_samples, __ATOMIC_RELEASE);
    g_started = 1;
    return 1;
}

int xa2_get_buffer_size(void) { return PACE_BUF; }
int xa2_get_buffer_count(void) { return g_num_bufs; }

int xa2_queued_samples(void)
{
    if (!g_on) return 0;
    return (int)(__atomic_load_n(&g_wr, __ATOMIC_ACQUIRE) - __atomic_load_n(&g_rd, __ATOMIC_ACQUIRE));
}

/* The frame thread is about to pause: the dry spell that follows is not an
 * underrun. */
void xa2_expect_drain(void) { g_started = 0; }

unsigned xa2_underruns(void) { return g_underruns; }

uint64_t xa2_samples_played(void) { return g_played; }

#endif /* __SWITCH__ */
