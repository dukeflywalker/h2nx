/* nx_wide.h: the HUD and menus in widescreen (nx_wide.c). */
#ifndef H2NX_WIDE_H
#define H2NX_WIDE_H

#include "kernel/nv2a_backend.h"
#include "kernel/nv2a_backend_ext.h"
#include "vkr.h"

int  h2nx_wide(void);               /* the game runs in its widescreen mode */
void h2nx_wide_flip(void);          /* at each flip */
/* Does this draw belong to the 2D layer? Then st->squeeze* say where it goes. */
void h2nx_wide_program(VkrDrawState *st, const Nv2aSurface *s, const Nv2aXVsBatch *b);
void h2nx_wide_vertices(VkrDrawState *st, const Nv2aSurface *s, const Nv2aRenderState *rs,
                        const Nv2aTexture *tex, const VkrVertex *v, uint32_t n);
/* The open sea's grid of vertices, made wider: the constants to draw with, or NULL as they are. */
const float (*h2nx_wide_water(const Nv2aXVsBatch *b))[4];

#endif
