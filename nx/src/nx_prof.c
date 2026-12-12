/*
 * nx_prof.c -- a sampling profiler for the Linux build (no perf needed).
 *
 *   H2NX_PROF=<file>         record samples to <file> (and <file>.maps)
 *   H2NX_PROF_START_S=<s>    start this many seconds after launch (default 150)
 *   H2NX_PROF_SECS=<s>       sample for this long (default 15)
 *   H2NX_PROF_HZ=<n>         samples per CPU-second (default 1000)
 *
 * ITIMER_PROF counts the process's CPU time and interrupts whichever thread
 * is running with SIGPROF; the handler records that thread's id and program
 * counter. At the end the samples are written as "tid pc" lines in hex with
 * the process's memory map beside them; tools/prof_report.py names them.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>

#include "nx.h"

#define MAX_SAMPLES (1u << 20)

static struct { uint32_t tid; uintptr_t pc; } *s_samples;
static volatile uint32_t s_n;
static volatile int s_on;

static void on_prof(int sig, siginfo_t *si, void *ucv)
{
    ucontext_t *uc = (ucontext_t *)ucv;
    uint32_t i;
    uintptr_t pc = 0;
    (void)sig; (void)si;
    if (!s_on)
        return;
#if defined(__x86_64__)
    pc = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__)
    pc = (uintptr_t)uc->uc_mcontext.pc;
#endif
    i = __atomic_fetch_add(&s_n, 1, __ATOMIC_RELAXED);
    if (i < MAX_SAMPLES) {
        s_samples[i].tid = (uint32_t)syscall(SYS_gettid);
        s_samples[i].pc = pc;
    }
}

static void *prof_thread(void *arg)
{
    const char *path = (const char *)arg;
    const char *e;
    unsigned start = (e = getenv("H2NX_PROF_START_S")) ? (unsigned)atoi(e) : 150u;
    unsigned secs = (e = getenv("H2NX_PROF_SECS")) ? (unsigned)atoi(e) : 15u;
    unsigned hz = (e = getenv("H2NX_PROF_HZ")) ? (unsigned)atoi(e) : 1000u;
    struct itimerval it;
    char maps[1024];
    FILE *f, *m, *o;
    uint32_t i, n;
    if (hz < 10)
        hz = 10;
    sleep(start);
    memset(&it, 0, sizeof it);
    it.it_interval.tv_usec = it.it_value.tv_usec = (suseconds_t)(1000000u / hz);
    s_on = 1;
    setitimer(ITIMER_PROF, &it, NULL);
    fprintf(stderr, "[PROF] sampling for %u s at %u Hz\n", secs, hz);
    sleep(secs);
    s_on = 0;
    memset(&it, 0, sizeof it);
    setitimer(ITIMER_PROF, &it, NULL);
    n = s_n < MAX_SAMPLES ? s_n : MAX_SAMPLES;
    if ((f = fopen(path, "w")) != NULL) {
        for (i = 0; i < n; i++)
            fprintf(f, "%x %lx\n", s_samples[i].tid, (unsigned long)s_samples[i].pc);
        fclose(f);
    }
    snprintf(maps, sizeof maps, "%s.maps", path);
    if ((m = fopen("/proc/self/maps", "r")) != NULL && (o = fopen(maps, "w")) != NULL) {
        char line[1024];
        while (fgets(line, sizeof line, m))
            fputs(line, o);
        fclose(o);
    }
    if (m)
        fclose(m);
    {   /* thread ids and names, for the report */
        char tl[1024];
        DIR *d;
        struct dirent *de;
        snprintf(tl, sizeof tl, "%s.threads", path);
        if ((o = fopen(tl, "w")) != NULL && (d = opendir("/proc/self/task")) != NULL) {
            while ((de = readdir(d)) != NULL) {
                char cp[300], nm[64] = "";
                FILE *cf;
                if (de->d_name[0] == '.')
                    continue;
                snprintf(cp, sizeof cp, "/proc/self/task/%s/comm", de->d_name);
                if ((cf = fopen(cp, "r")) != NULL) {
                    if (fgets(nm, sizeof nm, cf))
                        nm[strcspn(nm, "\n")] = 0;
                    fclose(cf);
                }
                fprintf(o, "%s %s\n", de->d_name, nm);
            }
            closedir(d);
        }
        if (o)
            fclose(o);
    }
    fprintf(stderr, "[PROF] %u samples written to %s\n", n, path);
    return NULL;
}

void h2nx_prof_start(void)
{
    const char *path = getenv("H2NX_PROF");
    struct sigaction sa;
    pthread_t t;
    if (!path || !*path)
        return;
    s_samples = calloc(MAX_SAMPLES, sizeof *s_samples);
    if (!s_samples)
        return;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_prof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPROF, &sa, NULL);
    if (pthread_create(&t, NULL, prof_thread, (void *)path) == 0)
        pthread_detach(t);
}
