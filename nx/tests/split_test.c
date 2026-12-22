/* Two-player split screen in widescreen: each player's view made 4:3 across, or 4:3 and a sixth taller
 * (nx/src/h2nx_split.c). Run by scripts/test-settings.sh. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "../src/h2nx_split.h"

static int s_pass, s_fail;
#define CHECK(c) do { if (c) s_pass++; else { s_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define NEAR(a, b) (fabsf((a) - (b)) < 1e-4f)

static const float DEG = 3.14159265f / 180.0f;
static const float SRC = 70.0f * 3.14159265f / 180.0f;  /* the camera's own angle, before the game's factor */

/* the view grid as the game lays it in memory: two shorts, across then down (retail 0x2f600) */
#define GRID(x, y) ((uint32_t)(x) | (uint32_t)(y) << 16)
#define SIDE_BY_SIDE GRID(2, 1)

static int same(H2nxRect a, H2nxRect b) { return a.top == b.top && a.left == b.left && a.bottom == b.bottom && a.right == b.right; }

/* the left player's view as the game makes it: the screen's left half to the edges, the inside 4 in */
static void left_view(H2nxRect *outer, H2nxRect *inner, float *angle, float *scale)
{
    *outer = (H2nxRect){ 0, 0, 480, 320 };
    *inner = (H2nxRect){ 24, 32, 456, 316 };
    *angle = SRC * 0.8f;            /* the game's factor for a view half as wide (retail 0x2f800) */
    *scale = 0.8f;
}

/* taller (the default): 320 across and about 7/6 of that high, in the middle, its edges on multiples of 8 so that
 * they are whole pixels at every scale the picture is drawn at (0.5 to 2.25); the inside margins kept */
static void test_tall(void)
{
    H2nxRect o, i;
    float a, s;
    left_view(&o, &i, &a, &s);
    CHECK(h2nx_split_shape(H2NX_SPLIT_TALL, 2, SIDE_BY_SIDE, &o, &i, &a, &s) == 1);
    CHECK(same(o, (H2nxRect){ 56, 0, 424, 320 }));
    CHECK(same(i, (H2nxRect){ 80, 32, 400, 316 }));
    /* as wide across as one player's 4:3 view (the camera's angle times 0.785), so taller up and down */
    float want = 2.0f * atanf(tanf(SRC * 0.785f * 0.5f) * 368.0f / 320.0f);
    CHECK(NEAR(a, want));
    CHECK(a > SRC * 0.8f);
    CHECK(NEAR(s, 0.8f * want / (SRC * 0.8f)));
}

/* exactly 4:3: 320 by 320, in the middle; one player's 4:3 view */
static void test_four_three(void)
{
    H2nxRect o, i;
    float a, s;
    left_view(&o, &i, &a, &s);
    CHECK(h2nx_split_shape(H2NX_SPLIT_43, 2, SIDE_BY_SIDE, &o, &i, &a, &s) == 1);
    CHECK(same(o, (H2nxRect){ 80, 0, 400, 320 }));
    CHECK(same(i, (H2nxRect){ 104, 32, 376, 316 }));
    CHECK(NEAR(a, SRC * 0.785f));
    CHECK(NEAR(s, 0.785f));
}

/* the right player: the same up and down, left and right as they were */
static void test_right_player(void)
{
    H2nxRect o = { 0, 320, 480, 640 }, i = { 24, 324, 456, 608 };
    float a = SRC * 0.8f, s = 0.8f;
    CHECK(h2nx_split_shape(H2NX_SPLIT_TALL, 2, SIDE_BY_SIDE, &o, &i, &a, &s) == 1);
    CHECK(same(o, (H2nxRect){ 56, 320, 424, 640 }));
    CHECK(same(i, (H2nxRect){ 80, 324, 400, 608 }));
}

/* one player, three or four, top and bottom (a 4:3 screen), or the game's own shape: untouched */
static void test_untouched(void)
{
    static const struct { int mode; uint32_t count, grid; } c[] = {
        { H2NX_SPLIT_TALL, 1, GRID(1, 1) }, { H2NX_SPLIT_TALL, 3, GRID(2, 2) }, { H2NX_SPLIT_TALL, 4, GRID(2, 2) },
        { H2NX_SPLIT_TALL, 2, GRID(1, 2) }, { H2NX_SPLIT_GAME, 2, SIDE_BY_SIDE }, { H2NX_SPLIT_43, 2, GRID(1, 2) },
        { H2NX_SPLIT_TALL, 1, SIDE_BY_SIDE },
    };
    unsigned k;
    for (k = 0; k < sizeof c / sizeof c[0]; k++) {
        H2nxRect o, i, o0, i0;
        float a, s;
        left_view(&o, &i, &a, &s);
        o0 = o; i0 = i;
        CHECK(h2nx_split_shape(c[k].mode, c[k].count, c[k].grid, &o, &i, &a, &s) == 0);
        CHECK(same(o, o0) && same(i, i0) && a == SRC * 0.8f && s == 0.8f);
    }
}

/* a view already no taller than the new shape (not the game's split): left as it is */
static void test_already_short(void)
{
    H2nxRect o = { 100, 0, 400, 320 }, i = { 104, 32, 396, 316 }, o0 = o, i0 = i;
    float a = 50.0f * DEG, s = 0.8f;
    CHECK(h2nx_split_shape(H2NX_SPLIT_TALL, 2, SIDE_BY_SIDE, &o, &i, &a, &s) == 0);
    CHECK(same(o, o0) && same(i, i0) && a == 50.0f * DEG);
}

/* H2NX_SPLIT: 0 the game's own, 43 exactly 4:3, unset or anything else the taller one */
static void test_mode(void)
{
    CHECK(h2nx_split_mode(NULL) == H2NX_SPLIT_GAME);      /* the game's own unless h2nx env.txt asks */
    CHECK(h2nx_split_mode("") == H2NX_SPLIT_GAME);
    CHECK(h2nx_split_mode("0") == H2NX_SPLIT_GAME);
    CHECK(h2nx_split_mode("43") == H2NX_SPLIT_43);
    CHECK(h2nx_split_mode("tall") == H2NX_SPLIT_TALL);
    CHECK(h2nx_split_mode("1") == H2NX_SPLIT_TALL);
}

/* the black above and below the two views, for the frame's full-screen pass (count and layout as the game's
 * divider has them, retail 0x13e635: layout 1 is top and bottom) */
static void test_bars(void)
{
    H2nxRect bars[2], view = { 56, 0, 424, 320 };
    CHECK(h2nx_split_bars(2, 2, &view, bars) == 2);
    CHECK(same(bars[0], (H2nxRect){ 0, 0, 56, 640 }));
    CHECK(same(bars[1], (H2nxRect){ 424, 0, 480, 640 }));
    CHECK(h2nx_split_bars(1, 0, &view, bars) == 0);     /* one view: a cutscene in co-op */
    CHECK(h2nx_split_bars(2, 1, &view, bars) == 0);     /* top and bottom */
    CHECK(h2nx_split_bars(3, 2, &view, bars) == 0);
    CHECK(h2nx_split_bars(2, 2, NULL, bars) == 0);      /* no view reshaped */
    view = (H2nxRect){ 0, 0, 480, 320 };
    CHECK(h2nx_split_bars(2, 2, &view, bars) == 0);     /* the game's own tall halves */
}

/* the HUD's layout (retail 0x13a690: a view under 640 across and under 480 high is a quarter of the screen, whose
 * layout leaves out the rows of bullets in the magazine): a view made shorter here is still one of two halves */
static void test_hud_half(void)
{
    H2nxRect view = { 56, 320, 424, 640 }, now = { 56, 0, 424, 320 };
    CHECK(h2nx_split_half(&now, &view) == 1);           /* the left player's, the right one's reshaped last */
    CHECK(h2nx_split_half(&view, &view) == 1);
    CHECK(h2nx_split_half(&now, NULL) == 0);            /* no view reshaped */
    now = (H2nxRect){ 0, 0, 240, 320 };
    CHECK(h2nx_split_half(&now, &view) == 0);           /* a quarter: three or four players after two */
    now = (H2nxRect){ 0, 0, 480, 320 };
    CHECK(h2nx_split_half(&now, &view) == 0);           /* the game's own half: its own answer */
    now = (H2nxRect){ 0, 0, 480, 640 };
    CHECK(h2nx_split_half(&now, &view) == 0);           /* the whole screen */
    now = (H2nxRect){ 56, 0, 424, 640 };
    CHECK(h2nx_split_half(&now, &view) == 0);           /* as high, but the whole width */
}

int main(void)
{
    test_tall();
    test_four_three();
    test_right_player();
    test_untouched();
    test_already_short();
    test_mode();
    test_bars();
    test_hud_half();
    printf("split: %d passed, %d failed\n", s_pass, s_fail);
    return s_fail ? 1 : 0;
}
