/**
 * Nintendo Switch presenter: the toolkit's framebuffer-window contract
 * (fb_present_sdl.c's) on libnx, without SDL video.
 *
 * h2nx, after SSX3NX's fb_present_nx.c (its toolkit patch, GPL-3.0-only,
 * itself after OpenTrickyNX): a double-buffered linear RGBA8888 framebuffer
 * on the default NWindow. Here the buffer is 854x480, the 640x480 frame
 * pillarboxed in it, and the display scales it to the screen (1280x720
 * handheld, 1920x1080 docked) -- no CPU scaling.
 *
 * The main thread services appletMainLoop() (HOME, sleep, the system asking
 * the program to close: a false return ends it) and shows the frames the
 * pushbuffer executor flips. The game runs on a thread of its own with a large
 * stack: lifted call chains are native call chains.
 *
 * The Vulkan renderer (nx/vk) takes the window at its first frame
 * (xbox_FramebufferHandOver) for its swapchain, and gives it back if that
 * fails (xbox_FramebufferTakeBack). From then on this presenter only services
 * the applet.
 */
#include <stdint.h>

#if defined(__SWITCH__)
#include <switch.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../kernel/guest_ptr.h"

#define FB_W 640u
#define FB_H 480u
#define WIN_W 854u           /* 16:9 at 480 lines; the frame sits in the middle */
#define WIN_H 480u

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cond = PTHREAD_COND_INITIALIZER;
static uint32_t s_frame[FB_W * FB_H];      /* the newest flipped frame, RGBA8888 */
static uint64_t s_frame_seq;
static volatile int s_running, s_guest_done, s_handed_over;

/* The program's last word before the system closes it (see the main loop). */
void xbox_nx_before_close(void) __attribute__((weak));
static uint32_t s_fb_va, s_fb_pitch;
static volatile uint32_t s_flips, s_draws;
static Framebuffer s_fb;
static int s_fb_open;

void xbox_FramebufferWindowSet(uint32_t fb_va, uint32_t pitch)
{
    s_fb_va = fb_va;
    if (pitch)
        s_fb_pitch = pitch;
}

void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }

void xbox_FramebufferWindowStart(void) {}

void xbox_FramebufferWindowSetTitle(const uint16_t *name, int max_chars)
{
    (void)name; (void)max_chars;
}

void xbox_FramebufferWindowFrameStats(uint32_t draws)
{
    __atomic_add_fetch(&s_flips, 1, __ATOMIC_RELAXED);
    s_draws = draws;
}

/* Guest A8R8G8B8 (bytes B, G, R, A) or R5G6B5 to RGBA8888, opaque. */
static void convert(const uint8_t *src, uint32_t pitch, uint32_t bpp)
{
    uint32_t x, y;
    for (y = 0; y < FB_H; y++) {
        const uint8_t *row = src + (size_t)y * pitch;
        uint32_t *out = s_frame + (size_t)y * FB_W;
        if (bpp == 4) {
            const uint32_t *in = (const uint32_t *)row;
            for (x = 0; x < FB_W; x++) {
                uint32_t v = in[x];
                out[x] = 0xFF000000u | (v & 0x0000FF00u) | ((v >> 16) & 0xFFu) | ((v & 0xFFu) << 16);
            }
        } else {
            const uint16_t *in = (const uint16_t *)row;
            for (x = 0; x < FB_W; x++) {
                uint32_t v = in[x];
                uint32_t r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
                out[x] = 0xFF000000u | ((b << 3 | b >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (r << 3 | r >> 2);
            }
        }
    }
}

/* Called by the pushbuffer executor when the title flips. */
void xbox_FramebufferWindowPresent(uint32_t fb_va, uint32_t pitch)
{
    uint32_t bpp = pitch / FB_W;
    if (!s_running || s_handed_over || !fb_va || (bpp != 2 && bpp != 4))
        return;
    pthread_mutex_lock(&s_lock);
    convert(XBOX_HOST(fb_va), pitch, bpp);
    s_frame_seq++;
    pthread_cond_signal(&s_cond);
    pthread_mutex_unlock(&s_lock);
}

static int fb_open(void)
{
    if (s_fb_open)
        return 1;
    if (R_FAILED(framebufferCreate(&s_fb, nwindowGetDefault(), WIN_W, WIN_H, PIXEL_FORMAT_RGBA_8888, 2))) {
        fprintf(stderr, "  [FBNX] framebufferCreate failed\n");
        return 0;
    }
    framebufferMakeLinear(&s_fb);
    s_fb_open = 1;
    return 1;
}

static void fb_close(void)
{
    if (s_fb_open) {
        framebufferClose(&s_fb);
        s_fb_open = 0;
    }
}

static void show(void)
{
    u32 stride;
    uint8_t *dst;
    uint32_t y, x0 = (WIN_W - FB_W) / 2;
    if (!s_fb_open)
        return;
    dst = (uint8_t *)framebufferBegin(&s_fb, &stride);
    if (!dst)
        return;
    pthread_mutex_lock(&s_lock);
    for (y = 0; y < WIN_H; y++) {
        uint32_t *row = (uint32_t *)(dst + (size_t)y * stride);
        memset(row, 0, x0 * 4);
        memcpy(row + x0, s_frame + (size_t)y * FB_W, FB_W * 4);
        memset(row + x0 + FB_W, 0, (WIN_W - x0 - FB_W) * 4);
    }
    pthread_mutex_unlock(&s_lock);
    framebufferEnd(&s_fb);
}

/* The Vulkan renderer's swapchain takes the window (nx/vk/vkr.c pr_start). */
int xbox_FramebufferHandOver(void)
{
    pthread_mutex_lock(&s_lock);
    s_handed_over = 1;
    pthread_mutex_unlock(&s_lock);
    /* the main loop closes the framebuffer at its next turn; wait for it */
    for (int i = 0; i < 200 && s_fb_open; i++)
        svcSleepThread(5000000ull);
    return !s_fb_open;
}

void xbox_FramebufferTakeBack(void)
{
    pthread_mutex_lock(&s_lock);
    s_handed_over = 0;
    pthread_mutex_unlock(&s_lock);
}

/* ── The guest thread ─────────────────────────────────────────────────── */

void xbox_nx_thread_name(const char *name);   /* below: CPU statistics */
static void cpu_stats_start(void);
static void sampler_start(void);  /* H2NX_SAMPLE */

static int (*s_guest_main)(void);
static volatile int s_guest_rc;

/* h2nx: the game itself, entered through xbox_guest_regs_call when the
 * guest registers live in CPU registers (xbox_guest_regs.h). */
static void *guest_body(void *arg)
{
    (void)arg;
    s_guest_rc = s_guest_main();
    return NULL;
}

static void *guest_thread(void *arg)
{
    extern void xbox_switch_thread_core(int ideal);   /* win32_compat.c */
    (void)arg;
    xbox_switch_thread_core(0);         /* the game thread: core 0 preferred */
    xbox_nx_thread_name("GAME");
#ifdef XBOX_GUEST_REGS_IN_CPU
    xbox_guest_regs_call(guest_body, NULL);
#else
    guest_body(NULL);
#endif
    s_guest_done = 1;
    pthread_mutex_lock(&s_lock);
    pthread_cond_signal(&s_cond);
    pthread_mutex_unlock(&s_lock);
    return NULL;
}

int xbox_HostWindowMain(int (*guest_main)(void))
{
    pthread_attr_t attr;
    pthread_t th;
    uint64_t shown = 0;

    s_guest_main = guest_main;
    s_running = 1;
    fb_open();
    /* The controllers: on the desktop the SDL window brings SDL's game
     * controller subsystem up with its video; here there is no SDL video, so
     * nothing did, SDL saw no controllers, and the title's USB pads reported
     * nothing pressed. Up now, on the main thread, before the game starts. */
    {
        extern void xbox_InputInit(void);   /* src/input/xinput_device.c */
        xbox_InputInit();
    }
    xbox_nx_thread_name("MAIN");
    cpu_stats_start();
    sampler_start();
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 16u << 20);
    if (pthread_create(&th, &attr, guest_thread, NULL) != 0) {
        fprintf(stderr, "  [FBNX] cannot start the game thread\n");
        return 1;
    }
    pthread_attr_destroy(&attr);

    /* Without the exit lock the system ends the program at once when the
     * user closes it from HOME (appletMainLoop never returns false), so the
     * close path below never ran and nothing could be saved. With it the
     * system asks first and waits up to 15 s (libnx applet.h). */
    appletLockExit();
    while (appletMainLoop() && !s_guest_done) {
        struct timespec ts;
        int fresh;
        if (s_handed_over) {
            fb_close();
            svcSleepThread(16000000ull);
            continue;
        }
        if (!s_fb_open)
            fb_open();
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 16000000;
        if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_mutex_lock(&s_lock);
        if (s_frame_seq == shown && !s_guest_done)
            pthread_cond_timedwait(&s_cond, &s_lock, &ts);
        fresh = s_frame_seq != shown;
        shown = s_frame_seq;
        pthread_mutex_unlock(&s_lock);
        if (fresh)
            show();
    }
    s_running = 0;
    fb_close();
    if (!s_guest_done) {
        /* The system asked the program to close (HOME, then close): end the
         * process at once, logs written first. Not exit(): libnx's teardown
         * under the still-running game threads faults (win32_compat.c
         * ExitProcess). xbox_nx_before_close, when the program has one,
         * writes what must outlive the run (h2nx: the pipeline cache). */
        if (xbox_nx_before_close)
            xbox_nx_before_close();
        fprintf(stderr, "  [FBNX] closed from the system\n");
        fflush(stdout);
        fflush(stderr);
        fsync(STDERR_FILENO);   /* the log device (nx_switch.c): out to the card */
        svcExitProcess();
    }
    appletUnlockExit();
    pthread_join(th, NULL);
    return s_guest_rc;
}

/* ── What the Vulkan renderer's swapchain path asks of a presenter ───── */

/* No gamma ramp (the renderer then leaves colours as they are), no text
 * overlay, no per-thread CPU statistics. */
const uint8_t *xbox_FramebufferGammaLut(void) { return NULL; }
unsigned xbox_FramebufferGammaSerial(void) { return 0; }
unsigned xbox_FramebufferGammaTexels(uint32_t *out256)
{
    unsigned i;
    for (i = 0; i < 256; i++)
        out256[i] = 0xFF000000u | i << 16 | i << 8 | i;
    return 256;
}
unsigned xbox_FramebufferOverlayPixels(uint32_t *rgba, int w, int h)
{
    (void)rgba; (void)w; (void)h;
    return 0;
}

/* ── CPU use (H2NX_CPU_STATS=1) ─────────────────────────────────────────
 * After SSX3NX's fb_present_nx.c (GPL-3.0-only). Every 2 s, one [CPU] line:
 * how busy each of the application's three cores was (from the kernel's
 * idle-thread time, readable only on the core itself, so the sampler visits
 * each core in turn), and the CPU time of each named thread
 * (xbox_nx_thread_name: GAME, EXEC, APU, ...) as a percentage of one core.
 * This says whether a slow frame is the game's own code, the pushbuffer
 * executor recording Vulkan draws, the pipeline compiler, or something else. */
#define NX_PROF_MAX 48
static struct { Handle h; char name[12]; u64 last; int dead; u64 io; } s_prof[NX_PROF_MAX];
static int s_nprof;
static pthread_mutex_t s_prof_lock = PTHREAD_MUTEX_INITIALIZER;

void xbox_nx_thread_name(const char *name)
{
    Handle h = threadGetCurHandle();
    int i;
    pthread_mutex_lock(&s_prof_lock);
    /* A thread named again (a CreateThread thread that says what it is) is
     * renamed; a dead thread's slot is reused. */
    for (i = 0; i < s_nprof && s_prof[i].h != h; i++)
        ;
    if (i == s_nprof)
        for (i = 0; i < s_nprof && !s_prof[i].dead; i++)
            ;
    if (i < NX_PROF_MAX) {
        if (i == s_nprof)
            s_nprof++;
        s_prof[i].h = h;
        snprintf(s_prof[i].name, sizeof s_prof[i].name, "%s", name);
        s_prof[i].last = 0;
        s_prof[i].dead = 0;
        s_prof[i].io = 0;
    }
    pthread_mutex_unlock(&s_prof_lock);
}

/* h2nx: time a thread spent in the title's file reads (kernel_file.c, at
 * each read), so the [READWAIT] line says which thread waited on the SD card:
 * the game's own thread (a frame late) or a loader beside it. */
static u64 s_io_other;
void xbox_nx_io_wait(u64 ticks)
{
    Handle h = threadGetCurHandle();
    int i, n = __atomic_load_n(&s_nprof, __ATOMIC_RELAXED);
    for (i = 0; i < n; i++)
        if (s_prof[i].h == h && !s_prof[i].dead) {
            __atomic_fetch_add(&s_prof[i].io, ticks, __ATOMIC_RELAXED);
            return;
        }
    __atomic_fetch_add(&s_io_other, ticks, __ATOMIC_RELAXED);
}

/* h2nx: while the pipeline compiler works (vkr.c pipe_worker; on != 0),
 * the threads that make the frames -- the game, the executor, the flip --
 * go one priority above the 0x3B everything else runs at, so the compiler
 * gets only the time they leave. 0x3B is the lowest an application may ask
 * for (a compiler at 0x3F stays where it was), and only there does Horizon
 * share a core by time slices, so outside a compile they stay at it. */
void xbox_nx_game_first(int on)
{
    static s32 prio[NX_PROF_MAX];         /* 0, or what to go back to */
    static int depth;
    int i;
    pthread_mutex_lock(&s_prof_lock);
    depth += on ? 1 : -1;
    if (depth == (on ? 1 : 0))
        for (i = 0; i < s_nprof; i++) {
            s32 now = 0;
            if (s_prof[i].dead || (strcmp(s_prof[i].name, "GAME") && strcmp(s_prof[i].name, "EXEC")
                                   && strcmp(s_prof[i].name, "RENDER") && strcmp(s_prof[i].name, "FLIP")))
                continue;
            if (!on) {
                if (prio[i])
                    svcSetThreadPriority(s_prof[i].h, (u32)prio[i]);
                prio[i] = 0;
            } else if (R_SUCCEEDED(svcGetThreadPriority(&now, s_prof[i].h)) && now > 0x3A
                       && R_SUCCEEDED(svcSetThreadPriority(s_prof[i].h, 0x3A)))
                prio[i] = now;
        }
    pthread_mutex_unlock(&s_prof_lock);
}

static u64 core_idle_ticks(int core)
{
    u64 idle = 0;
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1u << core);
    svcSleepThread(1000000ull);           /* rescheduled onto that core */
    if (svcGetCurrentProcessorNumber() != (u32)core)
        return ~0ull;
    if (R_FAILED(svcGetInfo(&idle, InfoType_IdleTickCount, INVALID_HANDLE, ~0ull)))
        return ~0ull;
    return idle;
}

static void *cpu_stats_thread(void *unused)
{
    u64 idle0[3], t0 = armGetSystemTick();
    int c;
    (void)unused;
    xbox_nx_thread_name("CPUSTATS");
    for (c = 0; c < 3; c++)
        idle0[c] = core_idle_ticks(c);
    for (;;) {
        u64 idle1[3], t1, dt;
        char line[640], *p = line;
        int busy[3];
        struct { char name[12]; u64 ticks; int n; u64 io; } agg[NX_PROF_MAX];
        int na = 0, i, k;
        svcSleepThread(2000000000ull);
        for (c = 0; c < 3; c++)
            idle1[c] = core_idle_ticks(c);
        t1 = armGetSystemTick();
        dt = t1 - t0 ? t1 - t0 : 1;
        for (c = 0; c < 3; c++) {
            if (idle0[c] == ~0ull || idle1[c] == ~0ull) {
                busy[c] = -1;            /* not readable */
            } else {
                busy[c] = 100 - (int)((idle1[c] - idle0[c]) * 100 / dt);
                if (busy[c] < 0) busy[c] = 0;
                if (busy[c] > 100) busy[c] = 100;
            }
            idle0[c] = idle1[c];
        }
        pthread_mutex_lock(&s_prof_lock);
        for (i = 0; i < s_nprof; i++) {
            u64 tk = 0;
            if (s_prof[i].dead)
                continue;
            if (R_FAILED(svcGetInfo(&tk, InfoType_ThreadTickCount, s_prof[i].h, ~0ull))) {
                s_prof[i].dead = 1;
                continue;
            }
            for (k = 0; k < na && strcmp(agg[k].name, s_prof[i].name); k++)
                ;
            if (k == na) {
                memcpy(agg[k].name, s_prof[i].name, sizeof agg[k].name);
                agg[k].ticks = 0; agg[k].n = 0; agg[k].io = 0; na++;
            }
            agg[k].io += __atomic_exchange_n(&s_prof[i].io, 0, __ATOMIC_RELAXED);
            if (s_prof[i].last)
                agg[k].ticks += tk - s_prof[i].last;
            agg[k].n++;
            s_prof[i].last = tk;
        }
        pthread_mutex_unlock(&s_prof_lock);
        t0 = t1;
        {   /* h2nx: frames presented since the last line (nx_vk_backend.c) */
            extern uint32_t h2nx_flip_count(void) __attribute__((weak));
            static uint32_t last_flips;
            uint32_t f = h2nx_flip_count ? h2nx_flip_count() : 0;
            if (h2nx_flip_count && last_flips)
                p += snprintf(p, sizeof line - (size_t)(p - line), "[FPS] %.1f  ",
                              (double)(f - last_flips) * 1e9 / (double)armTicksToNs(dt ? dt : 1) );
            last_flips = f;
        }
        {   /* h2nx: the clocks in force, every 10 s (read only: clkrst) */
            static int clk_ok = -1;
            static unsigned clk_tick;
            if (clk_ok < 0)
                clk_ok = R_SUCCEEDED(clkrstInitialize());
            if (clk_ok && clk_tick++ % 5 == 0) {
                static const PcvModuleId mods[3] = { PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC };
                u32 hz[3] = {0, 0, 0};
                int m;
                for (m = 0; m < 3; m++) {
                    ClkrstSession cs;
                    if (R_SUCCEEDED(clkrstOpenSession(&cs, mods[m], 3))) {
                        clkrstGetClockRate(&cs, &hz[m]);
                        clkrstCloseSession(&cs);
                    }
                }
                p += snprintf(p, sizeof line - (size_t)(p - line), "[CLK] cpu %u gpu %u mem %u MHz  ",
                              hz[0] / 1000000u, hz[1] / 1000000u, hz[2] / 1000000u);
            }
        }
        p += snprintf(p, sizeof line - (size_t)(p - line),
                      "[CPU] busy: core0 %d%% core1 %d%% core2 %d%% | threads (%% of a core):",
                      busy[0], busy[1], busy[2]);
        for (;;) {                       /* busiest first */
            int b = -1, pct;
            for (k = 0; k < na; k++)
                if (agg[k].n && (b < 0 || agg[k].ticks > agg[b].ticks))
                    b = k;
            if (b < 0)
                break;
            pct = (int)(agg[b].ticks * 100 / dt);
            if (agg[b].n > 1)
                p += snprintf(p, sizeof line - (size_t)(p - line), " %s(x%d) %d", agg[b].name, agg[b].n, pct);
            else
                p += snprintf(p, sizeof line - (size_t)(p - line), " %s %d", agg[b].name, pct);
            agg[b].n = 0;
            if ((size_t)(p - line) > sizeof line - 24)
                break;
        }
        {   /* h2nx: the title's file reads (kernel_file.c) */
            extern uint64_t g_xbox_io_reads, g_xbox_io_bytes, g_xbox_io_ticks, g_xbox_io_max;
            u64 n = __atomic_exchange_n(&g_xbox_io_reads, 0, __ATOMIC_RELAXED);
            u64 bytes = __atomic_exchange_n(&g_xbox_io_bytes, 0, __ATOMIC_RELAXED);
            u64 ticks = __atomic_exchange_n(&g_xbox_io_ticks, 0, __ATOMIC_RELAXED);
            u64 max = __atomic_exchange_n(&g_xbox_io_max, 0, __ATOMIC_RELAXED);
            if (n && (size_t)(p - line) < sizeof line - 80)
                p += snprintf(p, sizeof line - (size_t)(p - line), " | reads %llu, %.1f MB in %llu ms, longest %llu ms",
                         (unsigned long long)n, (double)bytes / 1048576.0,
                         (unsigned long long)(armTicksToNs(ticks) / 1000000u),
                         (unsigned long long)(armTicksToNs(max) / 1000000u));
        }
        {   /* h2nx: the sound's output (apu_audout_nx.c) */
            extern void xa2_nx_report(unsigned *dry, int *wait_ms, int *gap_ms) __attribute__((weak));
            unsigned dry;
            int wait_ms, gap_ms;
            if (xa2_nx_report && (size_t)(p - line) < sizeof line - 80) {
                xa2_nx_report(&dry, &wait_ms, &gap_ms);
                snprintf(p, sizeof line - (size_t)(p - line), " | sound: %u short, waited %d ms, gap %d ms",
                         dry, wait_ms, gap_ms);
            }
        }
        fprintf(stderr, "%s\n", line);
        {   /* h2nx: which threads waited on file reads (xbox_nx_io_wait) */
            char w[256], *q = w;
            u64 other = __atomic_exchange_n(&s_io_other, 0, __ATOMIC_RELAXED);
            for (k = 0; k < na; k++)
                if (agg[k].io && (size_t)(q - w) < sizeof w - 40)
                    q += snprintf(q, sizeof w - (size_t)(q - w), " %s%s %llu ms", q == w ? "" : ",",
                                  agg[k].name, (unsigned long long)(armTicksToNs(agg[k].io) / 1000000u));
            if (other && (size_t)(q - w) < sizeof w - 40)
                q += snprintf(q, sizeof w - (size_t)(q - w), " %sunnamed %llu ms", q == w ? "" : ",",
                              (unsigned long long)(armTicksToNs(other) / 1000000u));
            if (q != w)
                fprintf(stderr, "[READWAIT]%s\n", w);
        }
    }
    return NULL;
}

/* ── A sampling profiler on the console (H2NX_SAMPLE) ─────────────────────
 * perf runs only on the desktop, whose CPU and memory are nothing like the
 * console's A57s. H2NX_SAMPLE=GAME,EXEC,APU (or 1 for those three; any
 * names given to xbox_nx_thread_name) samples those threads
 * RECOMP_SAMPLE_HZ times a second (default 500): each is paused
 * (svcSetThreadActivity), its registers read (svcGetThreadContext3) and
 * resumed. The record is the PC, LR and the return addresses of up to 10
 * frame records (x29 chains: GCC keeps them on AArch64, and xbox_guest_regs.h
 * leaves x29 alone), as offsets into the .nro, which is the ELF linked at 0.
 * While a thread is paused this thread takes no locks and allocates nothing,
 * so a thread paused holding one cannot stall it. Written every 2 s to
 * h2nx_samples.bin beside the .nro; scripts/sample_report.py names them. */
#define SMP_MAX_THREADS 8
#define SMP_BUF (512u << 10)
static unsigned char *s_smp_buf;
static size_t s_smp_len;
static unsigned long s_smp_dropped;

static void smp_put(const void *p, size_t n)
{
    if (s_smp_len + n > SMP_BUF) {
        s_smp_dropped++;
        return;
    }
    memcpy(s_smp_buf + s_smp_len, p, n);
    s_smp_len += n;
}

static void *sampler_thread(void *arg)
{
    const char *want = (const char *)arg;
    struct { Handle h; char name[12]; int slot; u64 lo, hi; } t[SMP_MAX_THREADS];
    int nt = 0, nslots = 0, i;
    const char *e = getenv("RECOMP_SAMPLE_HZ");
    int hz = e && atoi(e) > 0 ? atoi(e) : 500;
    u64 base, t0 = armGetSystemTick(), last_write = t0, last_scan = 0;
    MemoryInfo mi;
    u32 pi;
    char path[512];
    FILE *f;
    extern int main(int, char **);
    const char *d = getenv("RECOMP_SYSTEM_DIR");

    svcSetThreadCoreMask(CUR_THREAD_HANDLE, 1, 1u << 1);    /* audio's core; never paused */
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x24);          /* ahead of the threads it samples */
    if (R_FAILED(svcQueryMemory(&mi, &pi, (u64)(uintptr_t)&main)))
        return NULL;
    base = mi.addr;
    snprintf(path, sizeof path, "%s/h2nx_samples.bin", d && *d ? d : "sdmc:/switch/h2nx");
    if (!(f = fopen(path, "wb")) || !(s_smp_buf = (unsigned char *)malloc(SMP_BUF))) {
        fprintf(stderr, "  [SAMPLE] cannot open %s\n", path);
        return NULL;
    }
    {
        /* main and this function: two places in the image, so the report
         * can tell a different build's symbols from this one's */
        u64 hdr[4] = { (u64)(uintptr_t)&main, base, (u64)hz, (u64)(uintptr_t)&sampler_thread };
        fwrite("H2SMP1\n", 1, 8, f);
        fwrite(hdr, sizeof hdr, 1, f);
    }
    fprintf(stderr, "  [SAMPLE] %s sampled %d times a second into %s (main %p, image at %llx)\n",
            want, hz, path, (void *)&main, (unsigned long long)base);
    for (;;) {
        u64 now = armGetSystemTick();
        u32 ms = (u32)(armTicksToNs(now - t0) / 1000000u);
        /* the threads asked for, as they appear (EXEC and APU start late) */
        if (now - last_scan > armNsToTicks(1000000000ull)) {
            last_scan = now;
            pthread_mutex_lock(&s_prof_lock);
            for (i = 0; i < s_nprof && nt < SMP_MAX_THREADS; i++) {
                const char *p = want;
                size_t ln = strlen(s_prof[i].name);
                int k, match = 0;
                if (s_prof[i].dead)
                    continue;
                for (k = 0; k < nt && t[k].h != s_prof[i].h; k++)
                    ;
                if (k < nt)
                    continue;
                while (p && *p && !match) {
                    match = !strncmp(p, s_prof[i].name, ln) && (p[ln] == ',' || !p[ln]);
                    p = strchr(p, ',');
                    if (p) p++;
                }
                if (!match)
                    continue;
                t[nt].h = s_prof[i].h;
                memcpy(t[nt].name, s_prof[i].name, sizeof t[nt].name);
                t[nt].slot = nslots++;
                t[nt].lo = t[nt].hi = 0;
                {
                    unsigned char rec[3] = { 1, (unsigned char)t[nt].slot, (unsigned char)ln };
                    smp_put(rec, 3);
                    smp_put(t[nt].name, ln);
                }
                nt++;
            }
            pthread_mutex_unlock(&s_prof_lock);
        }
        for (i = 0; i < nt; i++) {
            ThreadContext ctx;
            u32 rec[2 + 12];
            int n = 0, k;
            u64 fp;
            if (!t[i].h)
                continue;
            if (R_FAILED(svcSetThreadActivity(t[i].h, ThreadActivity_Paused))) {
                t[i].h = 0;              /* gone */
                continue;
            }
            if (R_SUCCEEDED(svcGetThreadContext3(&ctx, t[i].h))) {
                u64 a[12];
                a[n++] = ctx.pc.x;
                a[n++] = ctx.lr;
                if (ctx.sp < t[i].lo || ctx.sp >= t[i].hi) {
                    MemoryInfo sm;
                    t[i].lo = t[i].hi = 0;
                    if (R_SUCCEEDED(svcQueryMemory(&sm, &pi, ctx.sp)) && sm.type != MemType_Unmapped) {
                        t[i].lo = sm.addr;
                        t[i].hi = sm.addr + sm.size;
                    }
                }
                for (fp = ctx.fp; n < 12 && fp >= ctx.sp && fp >= t[i].lo && fp + 16 <= t[i].hi && !(fp & 7);) {
                    u64 prev = ((const u64 *)(uintptr_t)fp)[0];
                    a[n++] = ((const u64 *)(uintptr_t)fp)[1];
                    if (prev <= fp)
                        break;
                    fp = prev;
                }
                svcSetThreadActivity(t[i].h, ThreadActivity_Runnable);
                rec[0] = 2u | (u32)t[i].slot << 8 | (u32)n << 16;
                rec[1] = ms;
                for (k = 0; k < n; k++)
                    rec[2 + k] = a[k] >= base && a[k] - base < 0xFFFFFFFFull ? (u32)(a[k] - base) : 0xFFFFFFFFu;
                smp_put(rec, (size_t)(2 + n) * 4);
            } else {
                svcSetThreadActivity(t[i].h, ThreadActivity_Runnable);
            }
        }
        if (now - last_write > armNsToTicks(2000000000ull)) {   /* no thread is paused here */
            last_write = now;
            fwrite(s_smp_buf, 1, s_smp_len, f);
            fflush(f);
            s_smp_len = 0;
            if (s_smp_dropped) {
                fprintf(stderr, "  [SAMPLE] %lu samples dropped (buffer full)\n", s_smp_dropped);
                s_smp_dropped = 0;
            }
        }
        svcSleepThread(1000000000ull / (u64)hz);
    }
    return NULL;
}

static void sampler_start(void)
{
    const char *e = getenv("H2NX_SAMPLE");
    pthread_t th;
    if (!e || !*e || !strcmp(e, "0"))
        return;
    if (!strcmp(e, "1"))
        e = "GAME,EXEC,APU";
    if (pthread_create(&th, NULL, sampler_thread, (void *)e) == 0)
        pthread_detach(th);
}

/* Started by xbox_HostWindowMain when H2NX_CPU_STATS (or SSX3NX_CPU_STATS)
 * is 1. */
static void cpu_stats_start(void)
{
    const char *e = getenv("H2NX_CPU_STATS");
    pthread_t th;
    if (!e || !*e)
        e = getenv("SSX3NX_CPU_STATS");
    if (!e || e[0] != '1')
        return;
    if (pthread_create(&th, NULL, cpu_stats_thread, NULL) == 0) {
        pthread_detach(th);
        fprintf(stderr, "  [FBNX] CPU statistics every 2 s ([CPU] lines, H2NX_CPU_STATS)\n");
    }
}

#endif /* __SWITCH__ */
