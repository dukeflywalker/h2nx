/* h2nx_split.h: two-player split screen in widescreen (h2nx_split.c). */
#ifndef H2NX_SPLIT_H
#define H2NX_SPLIT_H

#include <stdint.h>

/* the game's short rectangle (halo2-decompiled include/camera_storage.h short_rectangle2d) */
typedef struct { int16_t top, left, bottom, right; } H2nxRect;

enum { H2NX_SPLIT_GAME, H2NX_SPLIT_43, H2NX_SPLIT_TALL };

/* H2NX_SPLIT's value: none or "0" the game's own, "43" exactly 4:3, else the taller one. */
int h2nx_split_mode(const char *env);

/* One view of a frame's views (count as the game's view builder has it; grid, the views across and down as
 * two shorts in a word, as retail 0x2f600 makes it): for two players side by side (2 across, 1 down: the
 * widescreen split) the view's rectangles and angle made 4:3 across, or that and a sixth taller, in the
 * middle of the screen. 1 if changed. */
int h2nx_split_shape(int mode, uint32_t count, uint32_t grid, H2nxRect *outer, H2nxRect *inner,
                     float *angle, float *scale);

/* The black above and below the two views (view: the last one reshaped, or NULL), drawn over what the game left
 * there: count and layout as the game's divider has them (retail 0x13e635; layout 1 is top and bottom). How many
 * bars, 0 or 2. */
int h2nx_split_bars(uint32_t count, uint32_t layout, const H2nxRect *view, H2nxRect bars[2]);

/* Whether the view being drawn (now) is one made shorter here (view: the last one, or NULL), so half of the
 * screen to the HUD, as the game's own split is, though it is under 480 high. */
int h2nx_split_half(const H2nxRect *now, const H2nxRect *view);

/* Hand hook 44 (sub_00229A90, retail 0x223080): the view record at rec, once the game has filled it. */
void h2nx_split_view(uint32_t rec, uint32_t count, uint32_t grid);
/* Hand hook 45 (sub_0002C770, retail 0x2c790): the frame's full-screen pass, before its HUD. */
void h2nx_split_fill(void);
/* Hand hook 46 (sub_0013D170, retail 0x13a690): the HUD's layout for the view being drawn; 1: half the screen. */
int h2nx_split_hud_half(void);

#endif
