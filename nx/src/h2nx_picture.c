/* h2nx: the h2nx Settings picture's pieces that need no game (h2nx, GPL-3.0). The picture itself is in
 * assets/settings-picture; scripts/picture_bake.py turns it into the texture unpacked here, and
 * nx/src/h2nx_menu.c gives it to the Settings screen. Layouts: docs/SWITCH.md, "The Settings screen's
 * pictures". */
#include "h2nx_picture.h"

#include <string.h>
#include <zlib.h>

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

uint32_t h2nx_d3d_argb_format(const uint8_t soldier_header[20], unsigned log2w, unsigned log2h)
{
    uint32_t f = rd32(soldier_header + 12);
    f &= ~0x0FFFFF00u;                               /* format, levels, U and V sizes */
    return f | 0x06u << 8 | 1u << 16 | (log2w & 0xFu) << 20 | (log2h & 0xFu) << 24;
}

void h2nx_bitmap_record(uint8_t rec[0x74], const uint8_t soldier[0x74], int16_t w, int16_t h, uint32_t tex_va)
{
    memcpy(rec, soldier, 0x74);
    wr16(rec + 0x04, (uint16_t)w);
    wr16(rec + 0x06, (uint16_t)h);
    wr16(rec + 0x0C, 11);                            /* Halo's a8r8g8b8 */
    /* swizzled; not compressed or linear, and not streamed: with 0x200 the texture fetch (0x0012F800) may put
     * an entry of its cache in +0x50; without it, it takes +0x50 as it is */
    wr16(rec + 0x0E, (uint16_t)((rd16(soldier + 0x0E) & ~0x212u) | 0x08u));
    rec[0x14] = 0;                                   /* no levels past the first */
    memset(rec + 0x28, 0xFF, 12);                    /* no handles into that cache (the soldier's are its own) */
    wr32(rec + 0x50, tex_va);
    wr32(rec + 0x70, 0x7FFFFFFFu);                   /* compared (signed) with the counter at 0x4F2D58 */
}

int h2nx_picture_unpack(const uint8_t *pack, size_t len, uint8_t *pixels, size_t cap)
{
    uLongf got = (uLongf)cap;
    if (!pack || !len || !pixels || cap < H2NX_PICTURE_BYTES)
        return -1;
    if (uncompress(pixels, &got, pack, (uLong)len) != Z_OK || got != H2NX_PICTURE_BYTES)
        return -1;
    return 0;
}
