/*
 * nx_switch.c -- the Nintendo Switch host layer (first thing in main()).
 *
 *  - The .nro's folder becomes the working folder, so game/ and SaveData/
 *    are found beside it (sdmc:/switch/h2nx/game/default.xbe).
 *  - Output: to the PC when started with nxlink (nxlink -s h2nx.nro),
 *    else to h2nx.log beside the .nro, flushed every second.
 *  - "h2nx env.txt" beside the .nro: KEY=VALUE lines (# comments) set
 *    before anything reads them, for trying settings without a rebuild.
 *  - A crash writes the faulting thread's registers to the log (libnx's
 *    exception handler), with addresses relative to the program for
 *    aarch64-none-elf-addr2line or h2nx.sym.
 *  - The screen does not dim while the game runs.
 */
#if defined(__SWITCH__)
#include <netinet/in.h>   /* nxlink's host address */
#include <switch.h>
#include <sys/iosupport.h> /* devoptab_list: stdout and stderr to the log */
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nx.h"
#include "h2nx_settings.h"
#include "h2nx_start.h"
#include "h2nx_start_nx.h"

static char s_dir[512] = "sdmc:/switch/h2nx";
static int s_nxlink = -1;
static void log_commit(void);

/* ── Crash report ──────────────────────────────────────────────────────── */

extern char __start__[];
/* the guest registers: per thread (recomp_types.h's RECOMP_TLS) */
#ifndef XBOX_GUEST_REGS_IN_CPU   /* else CPU registers and a block: xbox_guest_regs.h */
extern __thread uint32_t g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_esp;
#endif

alignas(16) u8 __nx_exception_stack[0x8000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

void __libnx_exception_handler(ThreadExceptionDump *ctx)
{
    uintptr_t base = (uintptr_t)__start__;
    int i;
    fprintf(stderr, "\n[CRASH] exception 0x%x: pc %p (+0x%lx), lr +0x%lx, far %p, esr 0x%x\n",
            (unsigned)ctx->error_desc, (void *)ctx->pc.x, (unsigned long)(ctx->pc.x - base),
            (unsigned long)(ctx->lr.x - base), (void *)ctx->far.x, (unsigned)ctx->esr);
    for (i = 0; i < 29; i += 4)
        fprintf(stderr, "[CRASH] x%-2d %016lx %016lx %016lx %016lx\n", i,
                (unsigned long)ctx->cpu_gprs[i].x, (unsigned long)(i + 1 < 29 ? ctx->cpu_gprs[i + 1].x : 0),
                (unsigned long)(i + 2 < 29 ? ctx->cpu_gprs[i + 2].x : 0),
                (unsigned long)(i + 3 < 29 ? ctx->cpu_gprs[i + 3].x : 0));
    fprintf(stderr, "[CRASH] sp %016lx; guest eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X esp=%08X\n",
            (unsigned long)ctx->sp.x, g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_esp);
    fprintf(stderr, "[CRASH] program base %p: aarch64-none-elf-addr2line -f -e h2nx.elf 0x%lx\n",
            (void *)base, (unsigned long)(ctx->pc.x - base));
    log_commit();
}

/* ── Log ───────────────────────────────────────────────────────────────── */

/* stdout and stderr both go to h2nx.log through one descriptor. Opening the
 * file twice (a freopen per stream) does not work here: the SD card's file
 * system refuses a second write handle to an open file, so the second
 * freopen failed and every stderr line was lost. After SSX3NX's nx_platform.c
 * (GPL-3.0-only): the two streams are unbuffered and write through a devoptab
 * into one buffer in memory; a thread writes that out to the card every
 * second, and a crash, an exit or a full buffer write it out at once. */
#define LOG_BUF_SIZE (64 << 10)

static int s_log_fd = -1;
static Mutex s_log_mx;
static char s_log_buf[LOG_BUF_SIZE];
static size_t s_log_len;

static void log_out_locked(void)
{
    if (s_log_len && s_log_fd >= 0)
        write(s_log_fd, s_log_buf, s_log_len);
    s_log_len = 0;
}

static ssize_t log_write_r(struct _reent *r, void *fd, const char *ptr, size_t len)
{
    (void)r; (void)fd;
    mutexLock(&s_log_mx);
    if (s_log_len + len > LOG_BUF_SIZE)
        log_out_locked();
    if (len > LOG_BUF_SIZE) {
        write(s_log_fd, ptr, len);
    } else {
        memcpy(s_log_buf + s_log_len, ptr, len);
        s_log_len += len;
    }
    mutexUnlock(&s_log_mx);
    return (ssize_t)len;
}

/* Out to the card now. Also the crash report's: if the crashed thread holds
 * the lock, what is in memory is lost rather than the report waiting forever. */
static void log_commit(void)
{
    int tries;
    for (tries = 0; tries < 50; tries++) {
        if (mutexTryLock(&s_log_mx)) {
            log_out_locked();
            mutexUnlock(&s_log_mx);
            break;
        }
        svcSleepThread(1000000ull);
    }
    if (s_log_fd >= 0)
        fsync(s_log_fd);
}

static int log_fsync_r(struct _reent *r, void *fd)
{
    (void)r; (void)fd;
    log_commit();
    return 0;
}

static const devoptab_t s_log_dev = { .name = "log", .write_r = log_write_r, .fsync_r = log_fsync_r };

static void *log_flusher(void *unused)
{
    (void)unused;
    for (;;) {
        svcSleepThread(1000000000ull);
        log_commit();
    }
    return NULL;
}

static void log_open(void)
{
    char path[640], prev[640];

    if (__nxlink_host.s_addr) {
        /* started over the network: output goes back to nxlink on the PC */
        if (R_SUCCEEDED(socketInitializeDefault()) && nxlinkStdio() >= 0) {
            s_nxlink = 1;
            setvbuf(stdout, NULL, _IOLBF, 0);
            setvbuf(stderr, NULL, _IOLBF, 0);
            return;
        }
    }
    s_nxlink = 0;
    mutexInit(&s_log_mx);
    /* the previous run's log stays as h2nx.prev.log: a crash is often
     * followed by a start that would write over its log */
    snprintf(path, sizeof path, "%s/h2nx.log", s_dir);
    snprintf(prev, sizeof prev, "%s/h2nx.prev.log", s_dir);
    remove(prev);
    rename(path, prev);
    s_log_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (s_log_fd < 0)
        return;
    devoptab_list[STD_OUT] = &s_log_dev;
    devoptab_list[STD_ERR] = &s_log_dev;
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
}

/* The thread that writes the log out every second. Not in log_open: after
 * the installation's screen, which can end the program by returning to the
 * Homebrew Menu, and no thread of ours may outlive that. */
static void log_start_flusher(void)
{
    pthread_t th;
    if (s_nxlink == 0 && s_log_fd >= 0 && pthread_create(&th, NULL, log_flusher, NULL) == 0)
        pthread_detach(th);
}

/* ── Settings file ─────────────────────────────────────────────────────── */

static void env_file(void)
{
    char path[640], line[512];
    FILE *f;
    int n = 0;
    snprintf(path, sizeof path, "%s/h2nx env.txt", s_dir);
    if (!(f = fopen(path, "r")))
        return;
    while (fgets(line, sizeof line, f)) {
        char *k = line, *v, *e;
        while (*k == ' ' || *k == '\t')
            k++;
        if (*k == '#' || !(v = strchr(k, '=')))
            continue;
        *v++ = 0;
        for (e = v + strlen(v); e > v && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '); )
            *--e = 0;
        for (e = k + strlen(k); e > k && (e[-1] == ' ' || e[-1] == '\t'); )
            *--e = 0;
        if (*k) {
            setenv(k, v, 1);
            fprintf(stderr, "[ENV] %s=%s\n", k, v);
            n++;
        }
    }
    fclose(f);
    fprintf(stderr, "[ENV] %d setting(s) from %s\n", n, path);
}

/* The game's language: the Switch's own, unless "h2nx env.txt" sets RECOMP_XC_LANGUAGE (the Xbox's numbers:
 * 1 English, 2 Japanese, 3 German, 4 French, 5 Spanish, 6 Italian, 7 Korean, 8 Chinese). The disc has those
 * eight; a Switch in another language (Dutch, Portuguese, Russian) gets English. Halo 2 reads it at start. */
void h2nx_switch_language(void)
{
    static const struct { SetLanguage sw; int xbox; const char *name; } map[] = {
        { SetLanguage_ENUS, 1, "English" }, { SetLanguage_ENGB, 1, "English" },
        { SetLanguage_JA, 2, "Japanese" },  { SetLanguage_DE, 3, "German" },
        { SetLanguage_FR, 4, "French" },    { SetLanguage_FRCA, 4, "French" },
        { SetLanguage_ES, 5, "Spanish" },   { SetLanguage_ES419, 5, "Spanish" },
        { SetLanguage_IT, 6, "Italian" },   { SetLanguage_KO, 7, "Korean" },
        { SetLanguage_ZHTW, 8, "Chinese" }, { SetLanguage_ZHHANT, 8, "Chinese" },
        { SetLanguage_ZHCN, 8, "Chinese" }, { SetLanguage_ZHHANS, 8, "Chinese" },
    };
    u64 code = 0;
    SetLanguage lang = SetLanguage_ENUS;
    char v[4];
    unsigned i;
    int xbox = 1;
    const char *name = "another (English)";
    if (getenv("RECOMP_XC_LANGUAGE")) {
        fprintf(stderr, "[BOOT] language: RECOMP_XC_LANGUAGE=%s from the settings\n", getenv("RECOMP_XC_LANGUAGE"));
        return;
    }
    if (R_FAILED(setInitialize()))
        return;
    if (R_SUCCEEDED(setGetSystemLanguage(&code)) && R_SUCCEEDED(setMakeLanguage(code, &lang)))
        for (i = 0; i < sizeof map / sizeof map[0]; i++)
            if (map[i].sw == lang) {
                xbox = map[i].xbox;
                name = map[i].name;
                break;
            }
    setExit();
    snprintf(v, sizeof v, "%d", xbox);
    setenv("RECOMP_XC_LANGUAGE", v, 1);
    fprintf(stderr, "[BOOT] language: the Switch's is %s, so Halo 2's is %d\n", name, xbox);
}

void h2nx_switch_init(int argc, char **argv)
{
    char nro_dir[512];
    /* argv[0] is the .nro's path (sdmc:/switch/h2nx/h2nx.nro) */
    if (argc > 0 && argv[0] && strchr(argv[0], '/')) {
        snprintf(s_dir, sizeof s_dir, "%s", argv[0]);
        *strrchr(s_dir, '/') = 0;
    }
    snprintf(nro_dir, sizeof nro_dir, "%s", s_dir);
    start_data_dir(nro_dir, s_dir, sizeof s_dir);
    mkdir(s_dir, 0755);         /* new when the .nro is in /switch itself */
    chdir(s_dir);
    /* the renderer keeps its pipeline cache here (nx/vk/vkr.c pcache_load) */
    setenv("RECOMP_SYSTEM_DIR", s_dir, 0);
    log_open();
    fprintf(stderr, "=== h2nx on the Switch: %s (%s) ===\n", s_dir,
            s_nxlink ? "log to nxlink" : "log to h2nx.log");
    env_file();
    /* the disc image or the installed game, and the start menu when there is
     * something to ask or to say (h2nx_start_nx.c) */
    if (!h2nx_start_menu(s_dir, nro_dir)) {
        log_commit();
        exit(0);
    }
    log_start_flusher();
    /* the in-game h2nx Settings page's file, under what h2nx env.txt set */
    h2nx_settings_start(s_dir);
    /* no dimming or auto-sleep while the game runs (no touch or button
     * press reaches the system while a pad is all that is used) */
    appletSetMediaPlaybackState(true);
}
#endif
