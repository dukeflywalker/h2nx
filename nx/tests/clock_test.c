/* Tests for the handheld 60 GPU clock rule (nx/src/h2nx_clock.c), run on the
 * PC by scripts/test-settings.sh. */
#include <stdio.h>
#include <string.h>

#include "../src/h2nx_clock.h"

static int s_fail, s_pass;

#define CHECK(cond) do { if (cond) s_pass++; else { s_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define HH   307200000u   /* handheld's own GPU speed */
#define B384 384000000u
#define DOCK 768000000u

static H2nxGpuClock fresh(void)
{
    H2nxGpuClock s;
    memset(&s, 0, sizeof s);
    return s;
}

/* Handheld at 60: from the handheld speed up to the boost. */
static void test_raises_in_handheld(void)
{
    H2nxGpuClock s = fresh();
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, HH, B384) == B384);
    CHECK(s.raised == 1);
    CHECK(s.was_hz == HH);
}

/* Already at the boost: nothing to do. */
static void test_holds(void)
{
    H2nxGpuClock s = fresh();
    h2nx_gpu_clock_step(&s, 1, 0, HH, B384);
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, B384, B384) == 0);
    CHECK(s.raised == 1);
}

/* Back to 30: the speed that was there before is put back. */
static void test_restores(void)
{
    H2nxGpuClock s = fresh();
    h2nx_gpu_clock_step(&s, 1, 0, HH, B384);
    CHECK(h2nx_gpu_clock_step(&s, 0, 0, B384, B384) == HH);
    CHECK(s.raised == 0);
    CHECK(h2nx_gpu_clock_step(&s, 0, 0, HH, B384) == 0);
}

/* Docked: the system owns the clocks; nothing is set or put back there, and
 * undocking at 60 raises again. */
static void test_docked_left_alone(void)
{
    H2nxGpuClock s = fresh();
    h2nx_gpu_clock_step(&s, 1, 0, HH, B384);
    CHECK(h2nx_gpu_clock_step(&s, 1, 1, DOCK, B384) == 0);
    CHECK(s.raised == 0);
    CHECK(h2nx_gpu_clock_step(&s, 0, 1, DOCK, B384) == 0);
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, HH, B384) == B384);
}

/* Something else (an overclocking tool) already has it at or above the boost:
 * left alone, and not "put back" later. */
static void test_faster_already(void)
{
    H2nxGpuClock s = fresh();
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, 460800000u, B384) == 0);
    CHECK(s.raised == 0);
    CHECK(h2nx_gpu_clock_step(&s, 0, 0, 460800000u, B384) == 0);
}

/* The system put its own speed back (after sleep, say): raised again at 60,
 * and at 30 nothing is set over it. */
static void test_system_reset(void)
{
    H2nxGpuClock s = fresh();
    h2nx_gpu_clock_step(&s, 1, 0, HH, B384);
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, HH, B384) == B384);
    CHECK(s.was_hz == HH);
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, B384, B384) == 0);
    s = fresh();
    h2nx_gpu_clock_step(&s, 1, 0, HH, B384);
    CHECK(h2nx_gpu_clock_step(&s, 0, 0, HH, B384) == 0);
    CHECK(s.raised == 0);
}

/* Another program (a clock tool's profile) puts its speed back every time: after three resets in a row with no
 * check finding the boost held, the speed is left to it, and tried again the next time 60 is chosen. */
static void test_yields_to_another_tool(void)
{
    H2nxGpuClock s = fresh();
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, HH, B384) == B384);   /* raised */
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, HH, B384) == B384);   /* reset 1: raised again */
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, HH, B384) == B384);   /* reset 2 */
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, HH, B384) == 0);      /* reset 3: theirs */
    CHECK(s.yielded == 1);
    CHECK(s.raised == 0);
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, HH, B384) == 0);      /* left alone while 60 lasts */
    CHECK(h2nx_gpu_clock_step(&s, 0, 0, HH, B384) == 0);      /* 30: nothing of ours to put back */
    CHECK(s.yielded == 0);
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, HH, B384) == B384);   /* 60 again: tried again */
}

/* One reset now and then (the system at a level's start, run 148) is raised again each time: a check that finds
 * the boost held starts the count again. */
static void test_occasional_resets_kept_raised(void)
{
    H2nxGpuClock s = fresh();
    int i;
    h2nx_gpu_clock_step(&s, 1, 0, HH, B384);
    for (i = 0; i < 5; i++) {
        CHECK(h2nx_gpu_clock_step(&s, 1, 0, HH, B384) == B384);  /* reset, raised again */
        CHECK(h2nx_gpu_clock_step(&s, 1, 0, B384, B384) == 0);   /* held */
    }
    CHECK(s.yielded == 0);
    CHECK(h2nx_gpu_clock_step(&s, 0, 0, B384, B384) == HH);      /* and put back after */
}

/* Docked clears it: undocking with 60 on raises again. */
static void test_docking_clears_yield(void)
{
    H2nxGpuClock s = fresh();
    int i;
    for (i = 0; i < 4; i++)
        h2nx_gpu_clock_step(&s, 1, 0, HH, B384);
    CHECK(s.yielded == 1);
    h2nx_gpu_clock_step(&s, 1, 1, DOCK, B384);
    CHECK(s.yielded == 0);
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, HH, B384) == B384);
}

/* A slower speed someone chose (a battery-saving tool) comes back after 60. */
static void test_restores_slower_choice(void)
{
    H2nxGpuClock s = fresh();
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, 230400000u, B384) == B384);
    CHECK(h2nx_gpu_clock_step(&s, 0, 0, B384, B384) == 230400000u);
}

/* Off (boost 0) or the speed unreadable (0): nothing is set. */
static void test_off_or_unread(void)
{
    H2nxGpuClock s = fresh();
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, HH, 0) == 0);
    CHECK(s.raised == 0);
    CHECK(h2nx_gpu_clock_step(&s, 1, 0, 0, B384) == 0);
    CHECK(s.raised == 0);
}

/* The boost asked for in h2nx env.txt, in MHz: handheld speeds Nintendo's own
 * games use, 307 to 460; 0 turns it off; anything else is the default 384. */
static void test_boost_from_text(void)
{
    CHECK(h2nx_gpu_boost_hz(NULL) == B384);
    CHECK(h2nx_gpu_boost_hz("") == B384);
    CHECK(h2nx_gpu_boost_hz("0") == 0);
    CHECK(h2nx_gpu_boost_hz("384") == B384);
    CHECK(h2nx_gpu_boost_hz("460") == 460800000u);
    CHECK(h2nx_gpu_boost_hz("307") == 0);       /* handheld's own: nothing to raise */
    CHECK(h2nx_gpu_boost_hz("768") == B384);    /* docked speeds are not for handheld */
    CHECK(h2nx_gpu_boost_hz("400") == B384);    /* not one of the speeds */
    CHECK(h2nx_gpu_boost_hz("abc") == B384);
}

int main(void)
{
    test_raises_in_handheld();
    test_holds();
    test_restores();
    test_docked_left_alone();
    test_faster_already();
    test_system_reset();
    test_yields_to_another_tool();
    test_occasional_resets_kept_raised();
    test_docking_clears_yield();
    test_restores_slower_choice();
    test_off_or_unread();
    test_boost_from_text();
    printf("clock tests: %d passed, %d failed\n", s_pass, s_fail);
    return s_fail != 0;
}
