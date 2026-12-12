/*
 * host_sampler.c - a sampling profiler for the thread that runs the game
 * (Linux desktop only; h2nx).
 *
 * RECOMP_SAMPLE=<file> [RECOMP_SAMPLE_HZ=<n>, default 1000]: a timer on the
 * calling thread's own CPU time interrupts it n times a second of that time;
 * each interrupt records the interrupted address and its callers
 * (backtrace(), from the unwind tables). A writer thread appends the records
 * to <file> once a second, so a run that is killed keeps what it had.
 * File: "HSM2" and the u64 run-time address of
 * host_sampler_start_this_thread, then records: u32 frame count, u32 ms
 * since the start, then that many u64 addresses, the first being the
 * interrupted instruction, the rest return addresses. <file>.maps: the
 * process's mappings, rewritten every 10 s (for shared libraries).
 * scripts/sample_report.py names them.
 *
 * perf would do this better; it is not installed on the bring-up machine.
 * backtrace() is not async-signal-safe; it is primed once before the timer
 * starts (its lazy load is the unsafe part), which is the usual workable
 * shortcut for a debugging profiler.
 */
#if defined(__linux__)
#define _GNU_SOURCE
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#define HS_FRAMES 32
#define HS_SLOTS  (1u << 16)

typedef struct {
    volatile uint32_t ready;
    uint32_t n, ms;                   /* frames; ms since the sampler started */
    uint64_t pc[HS_FRAMES];
} HsSample;

static HsSample *s_ring;
static volatile uint32_t s_head;      /* next slot the handler fills */
static uint32_t s_tail;               /* next slot the writer takes */
static FILE *s_out;
static volatile uint32_t s_dropped;
static struct timespec s_t0;
static char s_maps_path[512];

static void hs_handler(int sig, siginfo_t *si, void *uc_)
{
    ucontext_t *uc = (ucontext_t *)uc_;
    uint32_t i = __atomic_fetch_add(&s_head, 1, __ATOMIC_RELAXED);
    HsSample *s;
    void *bt[HS_FRAMES];
    int n, k;
    (void)sig; (void)si;
    if (i - __atomic_load_n(&s_tail, __ATOMIC_ACQUIRE) >= HS_SLOTS) {
        __atomic_fetch_add(&s_dropped, 1, __ATOMIC_RELAXED);
        return;
    }
    s = &s_ring[i & (HS_SLOTS - 1)];
    {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        s->ms = (uint32_t)((ts.tv_sec - s_t0.tv_sec) * 1000 + (ts.tv_nsec - s_t0.tv_nsec) / 1000000);
    }
#if defined(__x86_64__)
    s->pc[0] = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__)
    s->pc[0] = (uint64_t)uc->uc_mcontext.pc;
#else
    s->pc[0] = 0;
#endif
    /* backtrace from here: [0] this handler, [1] the signal trampoline,
     * [2] the interrupted function (== pc[0]'s), then its callers */
    n = backtrace(bt, HS_FRAMES);
    s->n = 1;
    for (k = 3; k < n && s->n < HS_FRAMES; k++)
        s->pc[s->n++] = (uint64_t)(uintptr_t)bt[k];
    __atomic_store_n(&s->ready, 1, __ATOMIC_RELEASE);
}

static void *hs_writer(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t head = __atomic_load_n(&s_head, __ATOMIC_ACQUIRE);
        while (s_tail != head) {
            HsSample *s = &s_ring[s_tail & (HS_SLOTS - 1)];
            if (!__atomic_load_n(&s->ready, __ATOMIC_ACQUIRE))
                break;              /* still being filled */
            fwrite(&s->n, 4, 1, s_out);
            fwrite(&s->ms, 4, 1, s_out);
            fwrite(s->pc, 8, s->n, s_out);
            s->ready = 0;
            __atomic_store_n(&s_tail, s_tail + 1, __ATOMIC_RELEASE);
        }
        fflush(s_out);
        {   /* the process's mappings, for the libraries loaded since */
            static unsigned tick;
            if (tick++ % 10 == 0) {
                FILE *in = fopen("/proc/self/maps", "r"), *out = fopen(s_maps_path, "w");
                char buf[4096];
                size_t k;
                while (in && out && (k = fread(buf, 1, sizeof buf, in)) > 0)
                    fwrite(buf, 1, k, out);
                if (in) fclose(in);
                if (out) fclose(out);
            }
        }
        sleep(1);
    }
    return NULL;
}

/* Called on the thread to profile. */
void host_sampler_start_this_thread(void)
{
    const char *path = getenv("RECOMP_SAMPLE");
    const char *hz_s = getenv("RECOMP_SAMPLE_HZ");
    long hz = hz_s ? strtol(hz_s, NULL, 10) : 1000;
    struct sigaction sa;
    struct sigevent sev;
    struct itimerspec its;
    timer_t timer;
    pthread_t th;
    void *prime[4];

    if (!path || !*path)
        return;
    if (hz < 10 || hz > 20000)
        hz = 1000;
    s_ring = (HsSample *)calloc(HS_SLOTS, sizeof *s_ring);
    s_out = fopen(path, "wb");
    if (!s_ring || !s_out) {
        fprintf(stderr, "[SAMPLE] cannot start (%s)\n", path);
        return;
    }
    {   /* header: "HSMP", then this function's run-time address -- the
         * executable is position-independent; the report finds the load
         * offset from it and the symbol table */
        uint64_t self = (uint64_t)(uintptr_t)&host_sampler_start_this_thread;
        fwrite("HSM2", 1, 4, s_out);
        fwrite(&self, 8, 1, s_out);
    }
    snprintf(s_maps_path, sizeof s_maps_path, "%s.maps", path);
    clock_gettime(CLOCK_MONOTONIC, &s_t0);
    backtrace(prime, 4);            /* load the unwinder now, not in the handler */
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = hs_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPROF, &sa, NULL);
    memset(&sev, 0, sizeof sev);
    sev.sigev_notify = SIGEV_THREAD_ID;
    sev.sigev_signo = SIGPROF;
    sev._sigev_un._tid = (pid_t)syscall(SYS_gettid);
    if (timer_create(CLOCK_THREAD_CPUTIME_ID, &sev, &timer) != 0) {
        perror("[SAMPLE] timer_create");
        return;
    }
    pthread_create(&th, NULL, hs_writer, NULL);
    pthread_detach(th);
    memset(&its, 0, sizeof its);
    its.it_interval.tv_nsec = 1000000000L / hz;
    its.it_value = its.it_interval;
    timer_settime(timer, 0, &its, NULL);
    fprintf(stderr, "[SAMPLE] game thread sampled at %ld Hz of its CPU time into %s\n", hz, path);
}
#else
void host_sampler_start_this_thread(void) {}
#endif
