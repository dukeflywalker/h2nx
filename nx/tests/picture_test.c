/* The h2nx Settings picture's pieces that need no game: its D3D format word, its bitmap record, and the
 * unpacking of the baked texture (nx/src/h2nx_picture.c). Run by scripts/test-settings.sh, with the baked
 * texture's path as its argument. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/h2nx_picture.h"

static int s_pass, s_fail;
#define CHECK(c) do { if (c) s_pass++; else { s_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

/* the soldier's Format word with A8R8G8B8 (swizzled, 0x06), one level and our size; DMA, border and the
 * dimensions kept */
static void test_format(void)
{
    uint8_t head[20] = {0};
    wr32(head + 12, 0x08820229u);
    CHECK(h2nx_d3d_argb_format(head, 9, 9) == 0x09910629u);
    wr32(head + 12, 0x09810E29u);                  /* the soldier's own (run on the PC, docs/SWITCH.md) */
    CHECK(h2nx_d3d_argb_format(head, 9, 9) == 0x09910629u);
    CHECK(h2nx_d3d_argb_format(head, 8, 7) == 0x07810629u);
}

/* the soldier's record with our size, no extra levels, a8r8g8b8 (11), swizzled and not compressed, linear or
 * streamed (0x200: the texture fetch, 0x0012F800, then takes +0x50 as it is), no texture cache handles
 * (+0x28, +0x2c, +0x30: -1), our texture, and always taken as loaded; every other byte as it was */
static void test_record(void)
{
    uint8_t soldier[0x74], rec[0x74];
    int i;
    memset(soldier, 0xAB, sizeof soldier);
    soldier[0x0E] = 0x12;                          /* compressed, linear */
    soldier[0x0F] = 0x02;
    h2nx_bitmap_record(rec, soldier, 300, 193, 0x80123000u);
    CHECK(rd16(rec + 0x04) == 300);
    CHECK(rd16(rec + 0x06) == 193);
    CHECK(rd16(rec + 0x0C) == 11);
    CHECK(rd16(rec + 0x0E) == 0x0008);
    CHECK(rec[0x14] == 0);
    CHECK(rd32(rec + 0x28) == 0xFFFFFFFFu && rd32(rec + 0x2C) == 0xFFFFFFFFu && rd32(rec + 0x30) == 0xFFFFFFFFu);
    CHECK(rd32(rec + 0x50) == 0x80123000u);
    CHECK(rd32(rec + 0x70) == 0x7FFFFFFFu);
    for (i = 0; i < 0x74; i++) {
        if ((i >= 4 && i < 8) || (i >= 0x0C && i < 0x10) || i == 0x14 || (i >= 0x28 && i < 0x34) ||
            (i >= 0x50 && i < 0x54) || i >= 0x70)
            continue;
        if (rec[i] != 0xAB) {
            CHECK(rec[i] == 0xAB);
            break;
        }
    }
}

static uint8_t *read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *b = NULL;
    long n;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0 && (b = malloc((size_t)n)) &&
        fread(b, 1, (size_t)n, f) != (size_t)n) {
        free(b);
        b = NULL;
    }
    *len = b ? (size_t)n : 0;
    fclose(f);
    return b;
}

/* the baked texture fills exactly 1 MiB; a damaged one, or too little room, fails */
static void test_unpack(const char *path)
{
    size_t len = 0, i, lit = 0;
    uint8_t *pack = read_all(path, &len), *px = malloc(H2NX_PICTURE_BYTES);
    CHECK(pack != NULL && px != NULL);
    if (!pack || !px)
        return;
    CHECK(h2nx_picture_unpack(pack, len, px, H2NX_PICTURE_BYTES) == 0);
    for (i = 3; i < H2NX_PICTURE_BYTES; i += 4)
        lit += px[i] != 0;
    CHECK(lit > 1000);                             /* the picture has something in it */
    CHECK(px[3] == 0);                             /* its corner is clear */
    CHECK(h2nx_picture_unpack(pack, len, px, H2NX_PICTURE_BYTES - 1) == -1);
    pack[len / 2] ^= 0x5A;
    CHECK(h2nx_picture_unpack(pack, len, px, H2NX_PICTURE_BYTES) == -1);
    CHECK(h2nx_picture_unpack(pack, 0, px, H2NX_PICTURE_BYTES) == -1);
    free(pack);
    free(px);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "picture_test <baked texture>\n");
        return 2;
    }
    test_format();
    test_record();
    test_unpack(argv[1]);
    printf("picture tests: %d passed, %d failed\n", s_pass, s_fail);
    return s_fail != 0;
}
