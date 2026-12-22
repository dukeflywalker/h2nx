/* vkr_offscreen_test.c: the frame-wide offscreen target (Halo 2's lighting buffer) and the depth it shares
 * with the frame, whatever part of it is drawn into first. Draws on this PC's GPU.
 *
 * The game draws depth while it draws the lighting buffer, then draws the frame where the depth is EQUAL. The
 * two share one depth image only while they are the same size (vkr_use_zeta), so a lighting buffer made at the
 * height of the first clip (split screen: a player's view that ends above the screen's bottom) lost whatever
 * was drawn that way: the players' arms and pieces of the floor. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkr.h"

#define W 640
#define H 480
#define ZETA 0x83500000u
#define ZM 16777215.0f

static int s_pass, s_fail;
static uint8_t s_px[W * H * 4];

static void check(int ok, const char *what)
{
    if (ok) { s_pass++; return; }
    s_fail++;
    printf("FAIL: %s\n", what);
}

/* A rectangle at a quarter of the depth range, red. */
static void rect(VkrContext *c, float x0, float y0, float x1, float y1, uint32_t func, int write)
{
    const float xy[4][2] = { {x0, y0}, {x1, y0}, {x1, y1}, {x0, y1} };
    const uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    VkrVertex v[4];
    VkrDrawState st;
    int i;
    memset(v, 0, sizeof v);
    memset(&st, 0, sizeof st);
    for (i = 0; i < 4; i++) {
        v[i].pos[0] = xy[i][0]; v[i].pos[1] = xy[i][1]; v[i].pos[2] = 0.25f * ZM; v[i].pos[3] = 1.0f;
        v[i].d0[0] = 1.0f; v[i].d0[3] = 1.0f;
    }
    st.depth_test = 1; st.depth_write = write; st.depth_func = func; st.write_mask = 0xF;
    vkr_draw(c, v, 4, idx, 6, &st);
}

/* One view: its lighting (depth written), then the frame where the depth is EQUAL. */
static void view(VkrContext *c, uint32_t light, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    vkr_offscreen_use(c, light, x + w, y + h, W, 1.0f, ZM);
    vkr_use_zeta(c, ZETA);
    vkr_set_scissor(c, x, y, w, h);
    rect(c, (float)x, (float)y, (float)(x + w), (float)(y + h), 0x203, 1);
    vkr_offscreen_done(c);
    vkr_use_zeta(c, ZETA);
    vkr_set_scissor(c, x, y, w, h);
    rect(c, (float)x, (float)y, (float)(x + w), (float)(y + h), 0x202, 0);
}

static void frame_begin(VkrContext *c)
{
    const float black[4] = { 0, 0, 0, 1 };
    vkr_offscreen_done(c);
    vkr_use_zeta(c, ZETA);
    vkr_set_scissor(c, 0, 0, W, H);
    vkr_clear(c, black, 1, 1.0f);
}

static int red(int x, int y) { return s_px[(y * W + x) * 4 + 2] > 200; }

int main(void)
{
    VkrContext *c;
    VkrTex *a, *b;
    setenv("RECOMP_MSAA", "0", 1);      /* as Halo 2 runs; a multisampled frame shares no depth with a target */
    c = vkr_create();
    if (!c || !vkr_set_target(c, W, H, ZM)) {
        printf("no Vulkan device\n");
        return 1;
    }
    /* two players side by side, each view 56 lines in from the top and bottom */
    frame_begin(c);
    view(c, 0x82C1B000u, 0, 56, 320, 368);
    view(c, 0x82C1B000u, 320, 56, 320, 368);
    check(vkr_read_back(c, s_px), "read back (side by side)");
    check(red(160, 400), "player 1's view keeps what the lighting pass's depth lets through");
    check(red(480, 400), "player 2's view does too");
    check(!red(160, 30) && !red(160, 450), "nothing above or below the views");

    /* three or four players: the top views are drawn first, and end at half the height */
    frame_begin(c);
    view(c, 0x82D00000u, 0, 0, 320, 240);
    view(c, 0x82D00000u, 320, 0, 320, 240);
    view(c, 0x82D00000u, 0, 240, 320, 240);
    check(vkr_read_back(c, s_px), "read back (quarters)");
    check(red(160, 120), "the top left view is drawn");
    check(red(480, 120), "the top right view is drawn");
    check(red(160, 360), "the bottom left view is drawn");
    check(!red(480, 360), "the empty quarter stays black");

    /* smaller surfaces at one address (the glow's 128x128 and 160x120) stay apart */
    vkr_offscreen_use(c, 0x82B1B000u, 128, 128, 128, 1.0f, ZM);
    rect(c, 0, 0, 128, 128, 0x207, 0);
    vkr_offscreen_done(c);
    a = vkr_offscreen_tex(c, 0x82B1B000u);
    vkr_offscreen_use(c, 0x82B1B000u, 160, 120, 160, 1.0f, ZM);
    rect(c, 0, 0, 160, 120, 0x207, 0);
    vkr_offscreen_done(c);
    b = vkr_offscreen_tex(c, 0x82B1B000u);
    check(a && b && a != b, "two sizes at one address are two pictures");

    printf("offscreen: %d passed, %d failed\n", s_pass, s_fail);
    vkr_destroy(c);
    return s_fail != 0;
}
