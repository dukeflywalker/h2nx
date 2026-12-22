/* The GPU speed for handheld 60 (h2nx_clock.c): a rule with no system calls,
 * so it can be tested on the PC (nx/tests/clock_test.c). nx_vk_backend.c
 * reads the speed, asks this rule, and sets what it answers. */
#ifndef H2NX_CLOCK_H
#define H2NX_CLOCK_H

#include <stdint.h>

typedef struct {
    int raised;         /* this program set the boost and it has not been put back */
    uint32_t was_hz;    /* the speed before it, to put back */
    int resets;         /* checks in a row that found the boost put back by someone else */
    int yielded;        /* left to another program (a clock tool's profile) until 60 is chosen again */
} H2nxGpuClock;

/* want: handheld 60 is in force. docked: on the TV, where the system owns the
 * clocks. now_hz: the speed read just now (0: could not be read). boost_hz:
 * the speed for handheld 60 (0: off). Returns the speed to set, or 0. Put
 * back by someone else three checks in a row, the speed is left to them
 * (yielded) until 60 is chosen again or the console is docked. */
uint32_t h2nx_gpu_clock_step(H2nxGpuClock *s, int want, int docked, uint32_t now_hz, uint32_t boost_hz);

/* The boost speed from a setting's text in MHz (NULL: the default, 384). */
uint32_t h2nx_gpu_boost_hz(const char *mhz);

#endif
