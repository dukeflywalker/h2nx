/*
 * nx_main.c -- h2nx's entry point on Linux (later also the Switch).
 *
 * The boot sequence, the toolkit settings and the GPU fence handlers follow
 * upstream's halo2-native-tu15/src/main.c (dalves408/halo2-recomp, GPL-3.0);
 * the Windows-only parts (the frame process, the vectored exception handler,
 * dbghelp, power throttling, the Direct3D 11 renderer) are replaced by POSIX
 * ones or left out. The toolkit's SDL window (video/fb_present_sdl.c) owns
 * the main thread and runs this boot sequence on a thread of its own.
 *
 * Frame rate: the game's own 30 fps (one frame for each of its 30 updates a
 * second, every second vblank), as on the Xbox. Upstream's default is 60 with
 * in-between frames; RECOMP_HALO2_SINGLE_VBLANK=1 asks for that frame target.
 *
 * Folders: the game files in H2NX_GAME_DIR (default game/, as upstream's
 * development tree) and saves in H2NX_DATA_DIR (default SaveData/), both
 * relative to the working directory, normally halo2-native-tu15/.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include "kernel/guest_ptr.h"   /* XBOX_HOST */
#include <errno.h>
#include <pthread.h>
#if !defined(__SWITCH__)
#include <signal.h>
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#if !defined(__SWITCH__)
#if defined(__APPLE__)
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif
#endif
#include <unistd.h>

#include <xbox/xboxrecomp.h>
#include <kernel/nv2a_backend.h>
#include <usb/ohci.h>
#include <kernel/nvnet.h>
#ifdef H2NX_VULKAN
#include "nx_render_thread.h"
#endif
#include <video/video_player.h>

#include "nx.h"

extern ptrdiff_t g_xbox_mem_offset;
extern MCPXAPUState *g_apu_state;   /* the toolkit's APU model (apu_mmio_hook.c reads it) */
#ifndef XBOX_GUEST_REGS_IN_CPU   /* else CPU registers and a block: xbox_guest_regs.h */
extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp;
extern RECOMP_TLS uint32_t g_ebx, g_esi, g_edi;
#endif

extern void xbe_entry_point(void);
extern int recomp_dispatch_init(void);
extern void xbox_path_init(const char *game_dir, const char *save_dir);
extern void xbox_path_set_ephemeral_cache_maps(int enable);
extern void xbox_path_set_in_memory_partitions(int enable);
extern void nv2a_pb_set_inline_packed_layout(int enable);
extern void xbox_IrqSafePoint(void);

#define H2_ENTRY_POINT          0x002DA9DEu  /* default.xbe, TU 1.5 (cert 0x803) */
#define H2_XBE_NAME             "default.xbe"

/* Halo 2's XDK Direct3D device and its completion fields (TU 1.5; main.c). */
#define H2_D3D_DEVICE_PTR       0x00411568u
#define H2_D3D_FENCE_GET_PTR    0x30u
#define H2_D3D_FENCE_EVENT      0x1DCCu
#define H2_D3D_FENCE_NOTIFY     5u

#define GUEST32(va) (*(volatile uint32_t *)((uintptr_t)XBOX_HOST((uint32_t)(va))))

static void set_default(const char *name, const char *value)
{
    if (!getenv(name))
        setenv(name, value, 1);
}

const char *h2nx_game_dir(void)
{
    const char *d = getenv("H2NX_GAME_DIR");
    return d && *d ? d : "game";
}

const char *h2nx_data_dir(void)
{
    const char *d = getenv("H2NX_DATA_DIR");
    return d && *d ? d : "SaveData";
}

/* ── GPU completion ────────────────────────────────────────────
 * The game learns that the GPU has passed a point from a semaphore word the
 * device names, and wakes on its fence event. With the toolkit's software
 * rasteriser every method has run by the time it is executed, so the value is
 * published at once. A GPU renderer will hold it until its work is done, as
 * bruteforce_d3d11_release() does upstream. */
static int h2_gpu_semaphore(uint32_t value)
{
    uint32_t device = GUEST32(H2_D3D_DEVICE_PTR);
    uint32_t address;
    if (!device)
        return 0;
    address = GUEST32(device + H2_D3D_FENCE_GET_PTR);
    if (address < 0x80000000u || address > 0x83FFFFFCu || (address & 3u))
        return 0;
#ifdef H2NX_VULKAN
    if (h2nx_rt_on()) {                 /* after the draws before it (nx_render_thread.c) */
        h2nx_rt_store((volatile uint32_t *)((uintptr_t)XBOX_HOST(address)), value);
        return 1;
    }
#endif
    __atomic_store_n((uint32_t *)((uintptr_t)XBOX_HOST(address)), value, __ATOMIC_SEQ_CST);
    return 1;
}

int h2_gpu_software_method(uint32_t value)
{
    uint32_t device;
    if (value != H2_D3D_FENCE_NOTIFY)
        return 0;
    device = GUEST32(H2_D3D_DEVICE_PTR);
    return device && xbox_KeSignalGuestEvent(device + H2_D3D_FENCE_EVENT);
}

/* The executor's: at once, or in order behind the draws RENDER has yet to do. */
static int h2_gpu_software_method_exec(uint32_t value)
{
#ifdef H2NX_VULKAN
    if (h2nx_rt_on()) {
        if (value != H2_D3D_FENCE_NOTIFY || !GUEST32(H2_D3D_DEVICE_PTR))
            return 0;
        h2nx_rt_notify(value);
        return 1;
    }
#endif
    return h2_gpu_software_method(value);
}

/* ── The frame's vblank wait (gen hand edit 17, main.c) ────────
 * The game's frame loop spins on the vblank count its vblank callback keeps at
 * 0x4922D0 until the frame's target. The callback signals, and the frame waits
 * here instead of spinning a core. The 2 ms timeout covers a missed signal. */
int g_halo2_single_vblank;          /* 0: the game's own 30 fps */
void h2_interp_set_enabled(int on); /* src/h2_interp.c */
int g_halo2_unlock_levels;          /* RECOMP_HALO2_UNLOCK_LEVELS=1 (tests) */

static pthread_mutex_t s_vbl_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_vbl_cv = PTHREAD_COND_INITIALIZER;
static int s_vbl_wait = -1;

void h2_vblank_signal(void)
{
    pthread_mutex_lock(&s_vbl_mu);
    pthread_cond_broadcast(&s_vbl_cv);
    pthread_mutex_unlock(&s_vbl_mu);
}

static uint64_t h2_vblank_count(void)
{
    volatile uint32_t *c = (volatile uint32_t *)((uintptr_t)XBOX_HOST(0x4922D0u));
    uint32_t hi, lo;
    do {
        hi = c[1];
        lo = c[0];
    } while (hi != c[1]);
    return ((uint64_t)hi << 32) | lo;
}

extern int g_rpz_on;                      /* h2nx: timing zones (kernel/recomp_perf.h) */
#if defined(__APPLE__)
#define C_NAME(s) "_" s                   /* Mach-O: a C name begins with _ */
#else
#define C_NAME(s) s
#endif
extern unsigned long long rpz_now_h(void) __asm__(C_NAME("rpz_now"));
extern void rpz_add_h(int zone, unsigned long long t) __asm__(C_NAME("rpz_add"));

volatile uint32_t g_h2nx_game_frames;  /* H2NX_LAT (nx_vk_backend.c): the game thread's frames */
void h2_vblank_wait(uint32_t target_lo, uint32_t target_hi)
{
    g_h2nx_game_frames++;
    int64_t target = (int64_t)(((uint64_t)target_hi << 32) | target_lo);
    if (s_vbl_wait < 0) {
        const char *e = getenv("RECOMP_HALO2_VBLANK_WAIT");
        s_vbl_wait = !(e && e[0] == '0');
        fprintf(stderr, "[FPS] frame waits for its vblank %s\n",
                s_vbl_wait ? "on a condition variable" : "by spinning (RECOMP_HALO2_VBLANK_WAIT=0)");
    }
    if (!s_vbl_wait)
        return;
    while ((int64_t)h2_vblank_count() < target) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 2 * 1000 * 1000;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        {
            unsigned long long w0 = g_rpz_on ? rpz_now_h() : 0;
            pthread_mutex_lock(&s_vbl_mu);
            pthread_cond_timedwait(&s_vbl_cv, &s_vbl_mu, &ts);
            pthread_mutex_unlock(&s_vbl_mu);
            if (w0) rpz_add_h(17, rpz_now_h() - w0);      /* RPZ_USER0: vblank_wait */
        }
        xbox_IrqSafePoint();
    }
}

int halo2_fps_current(int *auto_low)
{
    if (auto_low)
        *auto_low = 0;
    return g_halo2_single_vblank ? 60 : 30;
}

#if defined(__SWITCH__)
/* The console reports crashes through libnx's exception handler
 * (nx_switch.c); device registers are reached without faults (page map). */
static void install_fault_handler(void) {}
#else
/* ── Faults ────────────────────────────────────────────────────
 * Guest accesses to the APU, AC'97 and USB registers are trapped (the pages
 * are not mapped) and emulated by the toolkit. Anything else is a crash:
 * print the guest registers and die with the default action. */
static void h2nx_fault(int sig, siginfo_t *si, void *ucv)
{
#if defined(__APPLE__)
    extern char __executable_start __asm__("__mh_execute_header");
#else
    extern char __executable_start;
#endif
    uintptr_t rip = 0;
    if (xbox_PosixMmioFault(ucv, (uintptr_t)si->si_addr))
        return;
#if defined(__APPLE__) && defined(__aarch64__)
    rip = (uintptr_t)((ucontext_t *)ucv)->uc_mcontext->__ss.__pc;
#elif defined(__APPLE__)
    rip = (uintptr_t)((ucontext_t *)ucv)->uc_mcontext->__ss.__rip;
#elif defined(__x86_64__)
    rip = (uintptr_t)((ucontext_t *)ucv)->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__) && defined(__linux__)
    rip = (uintptr_t)((ucontext_t *)ucv)->uc_mcontext.pc;
#endif
    fprintf(stderr, "\n[CRASH] signal %d at host address %p (guest VA 0x%08llX)\n"
                    "[CRASH] host pc %p = exe+0x%llx (addr2line -f -e build-linux/h2nx 0x%llx)\n"
                    "[CRASH] guest eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X esp=%08X\n",
            sig, si->si_addr, (unsigned long long)((uintptr_t)xbox_HostToGuest((const void *)(si->si_addr))),
            (void *)rip, (unsigned long long)(rip - (uintptr_t)&__executable_start),
            (unsigned long long)(rip - (uintptr_t)&__executable_start),
            g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_esp);
#if defined(__linux__)
    {   /* which mapping the address is in, and its protection (or none) */
        FILE *m = fopen("/proc/self/maps", "r");
        char line[512];
        int found = 0;
        while (m && fgets(line, sizeof line, m)) {
            unsigned long long lo, hi;
            if (sscanf(line, "%llx-%llx", &lo, &hi) == 2 &&
                (uintptr_t)si->si_addr >= lo && (uintptr_t)si->si_addr < hi) {
                fprintf(stderr, "[CRASH] mapping: %s", line);
                found = 1;
            }
        }
        if (!found)
            fprintf(stderr, "[CRASH] mapping: none (address not mapped)\n");
        if (m)
            fclose(m);
    }
#endif
    signal(sig, SIG_DFL);
    raise(sig);
}

static void install_fault_handler(void)
{
    static uint8_t alt_stack[1 << 16];
    stack_t ss = { .ss_sp = alt_stack, .ss_size = sizeof alt_stack };
    struct sigaction sa;
    sigaltstack(&ss, NULL);
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = h2nx_fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
}
#endif /* !__SWITCH__ */

static int load_file(const char *path, void **out, size_t *out_n)
{
    FILE *f = fopen(path, "rb");
    long n;
    void *data;
    if (!f)
        return 0;
    if (fseek(f, 0, SEEK_END) || (n = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) ||
        !(data = malloc((size_t)n))) {
        fclose(f);
        return 0;
    }
    if (fread(data, 1, (size_t)n, f) != (size_t)n) {
        free(data);
        fclose(f);
        return 0;
    }
    fclose(f);
    *out = data;
    *out_n = (size_t)n;
    return 1;
}

/* Copy a folder tree (files and folders only). For the unlocked-levels saves. */
static int copy_tree(const char *from, const char *to)
{
    DIR *d = opendir(from);
    struct dirent *e;
    int ok = 1;
    if (!d)
        return 0;
    mkdir(to, 0755);
    while ((e = readdir(d)) != NULL) {
        char a[2048], b[2048];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(a, sizeof a, "%s/%s", from, e->d_name);
        snprintf(b, sizeof b, "%s/%s", to, e->d_name);
        if (stat(a, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            ok &= copy_tree(a, b);
        } else if (S_ISREG(st.st_mode)) {
            FILE *in = fopen(a, "rb"), *out = in ? fopen(b, "wb") : NULL;
            char buf[65536];
            size_t n;
            while (in && out && (n = fread(buf, 1, sizeof buf, in)) > 0)
                if (fwrite(buf, 1, n, out) != n)
                    ok = 0;
            if (!in || !out)
                ok = 0;
            if (in) fclose(in);
            if (out) fclose(out);
        }
    }
    closedir(d);
    return ok;
}

/* RECOMP_HALO2_UNLOCK_LEVELS=1 (tests, as upstream's halo2_debug_unlock_setup in
 * src/main.c): Select Level offers every campaign level, so a test can start at
 * The Armory instead of sitting through The Heretic's opening cutscene. Finishing
 * a level the player had not reached would record it, so the run keeps its saves
 * apart: RECOMP_SAVE_DIR (UDATA, TDATA, TitleCache) is <data>-unlocked, a copy of
 * the player's UDATA made the first time. The player's own saves are not opened. */
static void unlock_levels_setup(void)
{
    const char *on = getenv("RECOMP_HALO2_UNLOCK_LEVELS");
    char dir[1024], from[1024], to[1024];
    struct stat st;
    if (!on || *on != '1')
        return;
    g_halo2_unlock_levels = 1;
    if (getenv("RECOMP_SAVE_DIR") && *getenv("RECOMP_SAVE_DIR")) {
        fprintf(stderr, "[UNLOCK] all campaign levels unlocked (test); saves in RECOMP_SAVE_DIR %s\n",
                getenv("RECOMP_SAVE_DIR"));
        return;
    }
    snprintf(dir, sizeof dir, "%s-unlocked", h2nx_data_dir());
    if (stat(dir, &st) != 0) {
        mkdir(dir, 0755);
        snprintf(from, sizeof from, "%s/UDATA", h2nx_data_dir());
        snprintf(to, sizeof to, "%s/UDATA", dir);
        if (stat(from, &st) == 0 && !copy_tree(from, to))
            fprintf(stderr, "[UNLOCK] could not copy the profiles to %s\n", dir);
    }
    setenv("RECOMP_SAVE_DIR", dir, 1);
    fprintf(stderr, "[UNLOCK] all campaign levels unlocked (test); profiles and saves use the copy in %s\n", dir);
}

/* The boot sequence, on the toolkit's guest thread (xbox_HostWindowMain). */
static int guest_boot(void)
{
    void *xbe = NULL;
    size_t xbe_n = 0;
    char path[1024];

    snprintf(path, sizeof path, "%s/%s", h2nx_game_dir(), H2_XBE_NAME);
    if (!load_file(path, &xbe, &xbe_n)) {
        fprintf(stderr, "Cannot open %s (run from halo2-native-tu15/ after installer/tu15_install.py)\n", path);
        return 1;
    }
    printf("XBE loaded: %zu bytes\n", xbe_n);

    if (!xbox_MemoryLayoutInit(xbe, xbe_n)) {
        fputs("Failed to initialize the Xbox memory layout.\n", stderr);
        free(xbe);
        return 1;
    }
    g_xbox_mem_offset = xbox_GetMemoryOffset();
    printf("Xbox memory mapped. Offset: 0x%llX\n", (unsigned long long)g_xbox_mem_offset);
    install_fault_handler();
    h2nx_hooks_boot();

#ifdef H2NX_VULKAN
    h2nx_vk_install();                  /* RECOMP_GPU=cpu: the software rasteriser */
#endif
    nv2a_pb_set_semaphore_handler(h2_gpu_semaphore);
    nv2a_pb_set_software_method_handler(h2_gpu_software_method_exec);
    /* Halo 2's particle quads are 8-byte S32K inline vertices (main.c). */
    nv2a_pb_set_inline_packed_layout(getenv("RECOMP_INLINE_PACKED") ? atoi(getenv("RECOMP_INLINE_PACKED")) != 0 : 1);

    if (getenv("RECOMP_AC97_READY")) {
        g_apu_state = mcpx_apu_init_standalone((uint8_t *)xbox_GetMemoryBase());
        fprintf(stderr, "[BOOT] emulated APU %s\n", g_apu_state ? "up" : "FAILED to initialise");
    }

    xbox_kernel_init();
    mkdir(h2nx_data_dir(), 0755);
    xbox_path_set_ephemeral_cache_maps(1);
    xbox_path_set_in_memory_partitions(1);
    xbox_path_init(h2nx_game_dir(), h2nx_data_dir());
    xbox_kernel_bridge_init();
    h2nx_content_sign();
    xbox_OhciInit();
    xbox_NvnetInit();
    {   /* H2NX_TEST_SLOW_START=<ms> (test): start the game that much later than
         * the controller port, as a slow SD card does (issue 2: 6.4 s making the
         * cache maps). The pad must still arrive. */
        const char *e = getenv("H2NX_TEST_SLOW_START");
        int ms = e ? atoi(e) : 0;
        if (ms > 0 && ms <= 60000) {
            fprintf(stderr, "[BOOT] H2NX_TEST_SLOW_START: the game starts %d ms after the controller port\n", ms);
            {
                struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
                nanosleep(&ts, NULL);
            }
        }
    }

    g_esp = XBOX_STACK_TOP;
    if (!recomp_dispatch_init())
        fprintf(stderr, "[BOOT] flat dispatch unavailable; indirect calls use the binary search\n");
    xbox_WatchdogStart();
    h2nx_snap_start();
    h2nx_stall_watch_start();
#if !defined(__SWITCH__) && !defined(__APPLE__)     /* nx_prof.c is Linux's */
    h2nx_prof_start();
#endif

    printf("Entry point: 0x%08X, ESP: 0x%08X\nStarting game...\n", H2_ENTRY_POINT, g_esp);
    fflush(stdout);
    xbe_entry_point();

    printf("Game returned.\n");
    xbox_kernel_shutdown();
    xbox_MemoryLayoutShutdown();
    free(xbe);
    return 0;
}


int main(int argc, char **argv)
{
    const char *single_vblank;

#if defined(__SWITCH__)
    /* the .nro's folder as the working folder, the log, "h2nx env.txt" */
    h2nx_switch_init(argc, argv);
    {   extern void h2nx_switch_language(void);   /* nx_switch.c */
        h2nx_switch_language();
    }
#else
    (void)argc; (void)argv;
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    {   /* the in-game h2nx Settings page's file: H2NX_SETTINGS_FILE, else the working folder */
        extern void h2nx_settings_start(const char *dir);
        h2nx_settings_start(".");
    }
#endif
    single_vblank = getenv("RECOMP_HALO2_SINGLE_VBLANK");
    printf("=== h2nx: Halo 2 (TU 1.5), static recompilation ===\n");

    g_halo2_single_vblank = single_vblank && strcmp(single_vblank, "1") == 0;
    /* Smooth motion between the game's 30 Hz updates (src/h2_interp.c) goes
     * with the 60 fps frame target and only with it: at 30 fps every frame is
     * an update, and the blend would only show each a frame late.
     * RECOMP_HALO2_INTERP=0/1 overrides (tests). */
    h2_interp_set_enabled(g_halo2_single_vblank);
    unlock_levels_setup();
    {   /* H2NX_MEM_LIVE (desktop tests): nx_memlive.c */
        extern void nx_memlive_start(void);
        nx_memlive_start();
    }

    /* upstream main.c's toolkit settings, unchanged */
    set_default("RECOMP_VBLANK", "paced");
#if defined(__SWITCH__)
    /* The console's widescreen setting: the game's own 16:9 mode (nx_wide.c).
     * =0 is the 4:3 picture. */
    set_default("RECOMP_VIDEO_WIDESCREEN", "1");
#endif
    set_default("RECOMP_PB_EXEC", "1");
    set_default("RECOMP_PB_WALK", "dma");
    set_default("RECOMP_PFB_FLUSH_WAIT", "1");
    /* h2nx: ARRAY_ELEMENT16/32 words a run at a time (nv2a_pb_exec_index_run),
     * not each through the method dispatch: about half of all pushbuffer words,
     * and the option was never set (console run 31, 2026-12-07). */
    set_default("RECOMP_PB_INDEX_RUNS", "1");
    set_default("RECOMP_NV2A_IDLE_WAIT", "1");
    set_default("RECOMP_PROGRAM_NEAR_ZERO", "1");
    set_default("RECOMP_AC97_READY", "1");
    set_default("RECOMP_TITLE_KEVENTS", "1");
    set_default("RECOMP_DISPATCH_GATE", "1");
    set_default("RECOMP_USB", "1");
    set_default("RECOMP_USB_PADS", "4");
    set_default("RECOMP_AUDIO_BUF_COUNT", "8");
    set_default("RECOMP_HEAP_RECLAIM", "1");
    set_default("RECOMP_CONTIG_AVOID_IMAGE", "1");
    /* h2nx: a window by default (the toolkit's SDL window, fb_present_sdl.c;
     * on the Switch, the screen: fb_present_nx.c) */
    set_default("RECOMP_FB_WINDOW", "1");
    /* h2nx: reserve the guest's whole 4 GB at start, so the fixed windows
     * (0x80000000, 0xF0000000, the device apertures) cannot be taken by the
     * window's libraries first (xbox_memory_layout.c). */
    set_default("RECOMP_GUEST_WINDOW", "1");
    /* h2nx: no MSAA in the Vulkan renderer (vkr.c RECOMP_MSAA, 1 = off): a
     * depth buffer shared by zeta address must have one sample count for every
     * target, and the Switch has no time to spare for it. */
    set_default("RECOMP_MSAA", "1");

    fprintf(stderr, "[FPS] %s\n", g_halo2_single_vblank
            ? "frame target one vblank (RECOMP_HALO2_SINGLE_VBLANK=1)"
            : "the game's own 30 fps: one frame per update");
    return xbox_HostWindowMain(guest_boot);
}
