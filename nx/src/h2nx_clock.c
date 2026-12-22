/* The GPU speed for handheld 60 (h2nx_clock.h).
 *
 * Handheld, the system runs the GPU at 307.2 MHz. At 60 frames a second the
 * busiest views (Delta Halo's towers, run 140) drew in 15 to 19 ms there,
 * over the 16.7 a frame has; 384 MHz, a handheld speed Nintendo's own games
 * use, gives a fifth more. Raised only while handheld 60 is in force, and
 * put back after. Docked the system owns the clocks and nothing is touched.
 * A speed already at or above the boost (an overclocking tool) is left as it
 * is and never "put back". */
#include "h2nx_clock.h"

#include <stdlib.h>

uint32_t h2nx_gpu_clock_step(H2nxGpuClock *s, int want, int docked, uint32_t now_hz, uint32_t boost_hz)
{
    if (docked) {               /* docking set the system's own speed; undocking sets handheld's again */
        s->raised = s->resets = s->yielded = 0;
        return 0;
    }
    if (!boost_hz || !now_hz)
        return 0;
    if (want) {
        if (now_hz >= boost_hz) {
            s->resets = 0;      /* held (or faster already) */
            return 0;
        }
        if (s->yielded)
            return 0;
        if (s->raised && ++s->resets >= 3) {
            s->yielded = 1;     /* a clock tool puts its own back each time (run 149): theirs, no fight */
            s->raised = 0;
            return 0;
        }
        if (!s->raised)
            s->was_hz = now_hz;
        s->raised = 1;          /* again after the system put its own back (sleep, say): was_hz kept */
        return boost_hz;
    }
    s->resets = s->yielded = 0;
    if (!s->raised)
        return 0;
    s->raised = 0;
    return now_hz == boost_hz ? s->was_hz : 0;   /* someone else changed it since: theirs stays */
}

uint32_t h2nx_gpu_boost_hz(const char *mhz)
{
    static const uint32_t speeds[] = { 307200000u, 384000000u, 460800000u };
    char *end;
    long v;
    unsigned i;
    if (!mhz || !*mhz)
        return 384000000u;
    v = strtol(mhz, &end, 10);
    if (*end)
        return 384000000u;
    if (v == 0)
        return 0;
    for (i = 0; i < sizeof speeds / sizeof speeds[0]; i++)
        if (speeds[i] / 1000000u == (uint32_t)v)
            return i == 0 ? 0 : speeds[i];   /* 307: handheld's own, nothing to raise */
    return 384000000u;
}
