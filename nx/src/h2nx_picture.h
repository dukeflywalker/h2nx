/* h2nx: the h2nx Settings picture's pieces that need no game (h2nx_picture.c). */
#ifndef H2NX_PICTURE_H
#define H2NX_PICTURE_H

#include <stddef.h>
#include <stdint.h>

#define H2NX_PICTURE_SIZE  512                                  /* the texture is square */
#define H2NX_PICTURE_BYTES (H2NX_PICTURE_SIZE * H2NX_PICTURE_SIZE * 4u)

/* a D3D texture's Format word for our texture: the soldier's header (Common, Data, Lock, Format, Size) with
 * swizzled A8R8G8B8 (0x06), one level and 2^log2w x 2^log2h; its DMA, border and dimension bits kept */
uint32_t h2nx_d3d_argb_format(const uint8_t soldier_header[20], unsigned log2w, unsigned log2h);

/* our bitmap record (s_type_7ba8e9, 0x74 bytes) from the soldier's: w x h menu units on screen, no extra
 * levels, a8r8g8b8, swizzled (not compressed, linear or streamed), no texture cache handles, its texture
 * tex_va, and a last-used frame no counter reaches, so the game never loads it */
void h2nx_bitmap_record(uint8_t rec[0x74], const uint8_t soldier[0x74], int16_t w, int16_t h, uint32_t tex_va);

/* the baked texture (pack, len) unpacked into pixels: 0, or -1 when it is damaged, or not exactly
 * H2NX_PICTURE_BYTES, or cap is smaller */
int h2nx_picture_unpack(const uint8_t *pack, size_t len, uint8_t *pixels, size_t cap);

#endif
