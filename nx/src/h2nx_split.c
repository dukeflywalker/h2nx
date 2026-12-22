/* h2nx_split.c: two-player split screen in widescreen.
 *
 * With two players and the console's widescreen setting on, Halo 2 puts the
 * two views side by side (the game's view builder, retail 0x2234e0 in
 * halo2-decompiled, GPL-3.0-or-later; title update 1.5: sub_00229EF0), each
 * the screen's full height: on the stretched 16:9 picture a tall 8:9 slice
 * whose camera keeps a whole screen's angle up and down (retail 0x2f800's
 * factor 0.8 for a view half as wide, against 0.785 for one player), so a
 * player sees about two thirds of what a 4:3 television showed across.
 *
 * Here each of the two views is made as wide across as one player's 4:3 view
 * and about a sixth taller than 4:3 (H2NX_SPLIT=43: exactly 4:3), in the middle of
 * the screen with black above and below. The rectangles are the game's own
 * (retail 0x2f6b0: the outer one to the screen's edges, the inner one 4 in
 * at the inside edges); the projection takes its shape from them (retail
 * 0x2fb70), and the angle is set so that the width across stays 4:3's.
 * Nothing of the game's draws above and below the views any more, so the
 * frame's full-screen pass fills there with black first (as the game draws
 * the bar between the views, retail 0x13e635), under the HUD and the
 * chapter titles.
 *
 * The HUD has three layouts, for the whole screen, half and a quarter of it,
 * and the game tells them apart by the view's size (retail 0x13a690: under 640
 * across and under 480 high is a quarter). The shorter views would get the
 * quarter's, which leaves out the rows of bullets in the magazine: they are
 * still halves, so they keep the layout the game gives its own.
 *
 * Off unless a line in h2nx env.txt turns it on. (On the Switch the reshaped views left out the players' arms and
 * pieces of the level until the lighting buffer was made the frame's height: vkr.c vkr_offscreen_use, 2026-12-22.)
 *   H2NX_SPLIT=1     the taller 4:3-wide views
 *   H2NX_SPLIT=43    each view exactly 4:3
 *   no line, or 0    the game's own tall halves
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "h2nx_split.h"

#define HALF_FACTOR 0.8f        /* retail 0x2f800: the camera's angle for a view half as wide (ratio 50) */
#define FULL_FACTOR 0.785f      /* and for one player's view, 4:3 */

int h2nx_split_mode(const char *env)
{
    if (!env || !*env || strcmp(env, "0") == 0)
        return H2NX_SPLIT_GAME;
    if (strcmp(env, "43") == 0)
        return H2NX_SPLIT_43;
    return H2NX_SPLIT_TALL;
}

#define SIDE_BY_SIDE 0x00010002u /* the grid: 2 across, 1 down */

int h2nx_split_shape(int mode, uint32_t count, uint32_t grid, H2nxRect *outer, H2nxRect *inner,
                     float *angle, float *scale)
{
    int w = outer->right - outer->left, old_h = outer->bottom - outer->top, h, top;
    float want;
    if (mode == H2NX_SPLIT_GAME || count != 2 || grid != SIDE_BY_SIDE)
        return 0;
    /* on the 16:9 picture a rectangle of the game's 640x480 is a third wider than it is in numbers: w by w
     * is 4:3, and 7/6 of that high is the taller one; the top and bottom on multiples of 8, whole pixels at
     * every scale the picture is drawn at (0.5 to 2.25 a unit: a half pixel left a line of the last frame
     * between the view and the black, seen on the PC at 1280x720) */
    h = mode == H2NX_SPLIT_43 ? w : (w * 7 + 3) / 6;
    if (w <= 0 || h >= old_h || !(*angle > 0.0f))
        return 0;
    top = (outer->top + (old_h - h) / 2 + 4) / 8 * 8;
    h = old_h - 2 * (top - outer->top);
    if (h <= 0)
        return 0;
    inner->top = (int16_t)(top + (inner->top - outer->top));
    inner->bottom = (int16_t)(top + h - (outer->bottom - inner->bottom));
    outer->top = (int16_t)top;
    outer->bottom = (int16_t)(top + h);
    /* one player's 4:3 view across (the angle up and down on a 4:3 screen), so up and down h/w of that */
    want = 2.0f * atanf(tanf(*angle / HALF_FACTOR * FULL_FACTOR * 0.5f) * (float)h / (float)w);
    *scale *= want / *angle;
    *angle = want;
    return 1;
}

int h2nx_split_bars(uint32_t count, uint32_t layout, const H2nxRect *view, H2nxRect bars[2])
{
    if (!view || count != 2 || layout == 1 || (view->top <= 0 && view->bottom >= 480))
        return 0;
    bars[0] = (H2nxRect){ 0, 0, view->top, 640 };
    bars[1] = (H2nxRect){ view->bottom, 0, 480, 640 };
    return 2;
}

int h2nx_split_half(const H2nxRect *now, const H2nxRect *view)
{
    return view && now->top == view->top && now->bottom == view->bottom
        && now->right - now->left == view->right - view->left;
}

#ifndef H2NX_TEST
#include "recomp_types.h"
#include "h2nx_guest.h"

#define VIEW_COUNT  0x4C686Cu   /* retail g_4ba04c: the frame's views, as the divider reads them */
#define VIEW_LAYOUT 0x4C6868u   /* retail g_4ba048 */
#define DRAWN_VIEW  0x4C65F0u   /* retail g_4b9dd0: the outer rectangle of the view being drawn */
#define RECT_FILL   0x0013EB30u /* interface_rectangle_fill (retail 0x13c050): the rectangle in ecx, the colour in eax */

static H2nxRect s_view;         /* the last view reshaped */
static int s_have;

static float rdf(uint32_t va) { uint32_t v = MEM32(va); float f; memcpy(&f, &v, 4); return f; }
static void wrf(uint32_t va, float f) { uint32_t v; memcpy(&v, &f, 4); ST32(va, v); }
static H2nxRect rdr(uint32_t va) { return (H2nxRect){ SMEM16(va), SMEM16(va + 2), SMEM16(va + 4), SMEM16(va + 6) }; }
static void wrr(uint32_t va, H2nxRect r)
{
    ST16(va, r.top); ST16(va + 2, r.left); ST16(va + 4, r.bottom); ST16(va + 6, r.right);
}

/* The view record (retail s_223080): the view at +0x80, its angle and scale at +0x28 and +0x2C, the outer and
 * inner rectangles at +0x30 and +0x38; the game copies the view to +0xC after this. (The view builder's layout,
 * its 2 for side by side, is gone by then: the function keeps the view's span in its place.) */
void h2nx_split_view(uint32_t rec, uint32_t count, uint32_t grid)
{
    static int mode = -1, told;
    H2nxRect outer, inner;
    float angle, scale;
    if (mode < 0) {
        mode = h2nx_split_mode(getenv("H2NX_SPLIT"));
        fprintf(stderr, "[SPLIT] two players side by side: %s\n", mode == H2NX_SPLIT_GAME ? "the game's tall halves"
                : mode == H2NX_SPLIT_43 ? "each view 4:3" : "each view 4:3 across and a sixth taller");
    }
    if (mode == H2NX_SPLIT_GAME || count != 2 || grid != SIDE_BY_SIDE)
        return;
    outer = rdr(rec + 0xB0);
    inner = rdr(rec + 0xB8);
    angle = rdf(rec + 0xA8);
    scale = rdf(rec + 0xAC);
    if (!h2nx_split_shape(mode, count, grid, &outer, &inner, &angle, &scale))
        return;
    wrr(rec + 0xB0, outer);
    wrr(rec + 0xB8, inner);
    wrf(rec + 0xA8, angle);
    wrf(rec + 0xAC, scale);
    s_view = outer;
    s_have = 1;
    if (told < 2) {
        told++;
        fprintf(stderr, "[SPLIT] view %u: %d,%d..%d,%d (inside %d,%d..%d,%d), angle %.1f degrees\n", MEM32(rec + 4),
                outer.left, outer.top, outer.right, outer.bottom, inner.left, inner.top, inner.right, inner.bottom,
                (double)(angle * 57.29578f));
    }
}

int h2nx_split_hud_half(void)
{
    H2nxRect now;
    if (!s_have)
        return 0;
    now = rdr(DRAWN_VIEW);
    return h2nx_split_half(&now, &s_view);
}

void h2nx_split_fill(void)
{
    static uint32_t rect;
    H2nxRect bars[2];
    int n = h2nx_split_bars(MEM32(VIEW_COUNT), MEM32(VIEW_LAYOUT), s_have ? &s_view : NULL, bars), i;
    if (n && !rect)
        rect = h2nx_galloc(8);
    for (i = 0; i < n && rect; i++) {
        wrr(rect, bars[i]);
        h2nx_gcall(RECT_FILL, 0xFF000000u, rect, 0, 0, NULL);
    }
}
#endif
