/*
 * h2nx_cpu_nx.c -- the processor's speed on the Switch.
 *
 * While the game starts, before its first picture: the system's own boost
 * mode, which Nintendo's games use to load (the CPU at 1785 MHz, the graphics
 * chip at its lowest: nothing is drawn yet).
 *
 * While it plays, only if the player chose it in the start menu: 1224 or
 * 1785 MHz instead of 1020, both speeds the system itself uses. Looked at
 * every two seconds, since the system puts its own back after sleep, and left
 * alone if something else keeps putting another speed there (h2nx_clock.c's
 * rules, the same as for the graphics chip at handheld 60).
 */
#if defined(__SWITCH__)
#include <switch.h>
#include <pthread.h>
#include <stdio.h>

#include "h2nx_clock.h"

static H2nxGpuClock s_clk;
static ClkrstSession s_cs;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t s_want;
static int s_ok, s_boost;

void h2nx_boot_boost(int on)
{
    if (on == s_boost)
        return;
    s_boost = on;
    appletSetCpuBoostMode(on ? ApmCpuBoostMode_FastLoad : ApmCpuBoostMode_Normal);
    fprintf(stderr, "[CPU] boost for loading %s\n", on ? "on" : "off");
}

static void follow(int want)
{
    u32 now = 0, set, after = 0;
    pthread_mutex_lock(&s_lock);
    if (s_ok && !s_boost && R_SUCCEEDED(clkrstGetClockRate(&s_cs, &now)) &&
        (set = h2nx_gpu_clock_step(&s_clk, want, 0, now, s_want)) != 0) {
        Result r = clkrstSetClockRate(&s_cs, set);
        clkrstGetClockRate(&s_cs, &after);
        fprintf(stderr, "[CPU] %u -> %u MHz: %s, now %u MHz\n", now / 1000000u, set / 1000000u,
                R_SUCCEEDED(r) ? "set" : "refused", after / 1000000u);
        if (R_FAILED(r))
            s_ok = 0;
    }
    pthread_mutex_unlock(&s_lock);
}

static void *watch(void *unused)
{
    (void)unused;
    while (s_ok) {
        svcSleepThread(2000000000ll);
        follow(1);
    }
    return NULL;
}

void h2nx_cpu_start(int mhz)
{
    pthread_t th;
    if (!mhz)
        return;
    s_want = (uint32_t)mhz * 1000000u;
    s_ok = R_SUCCEEDED(clkrstInitialize()) && R_SUCCEEDED(clkrstOpenSession(&s_cs, PcvModuleId_CpuBus, 3));
    if (!s_ok || pthread_create(&th, NULL, watch, NULL) != 0) {
        fprintf(stderr, "[CPU] the speed can't be set: the system's own\n");
        s_ok = 0;
        return;
    }
    pthread_detach(th);
}

/* The program is closing: the speed it found. */
void h2nx_cpu_at_close(void)
{
    if (s_want)
        follow(0);
}
#endif
