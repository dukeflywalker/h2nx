/* h2nx_xbe.c -- the 1.5 executables h2nx.nro holds (h2nx_xbe.h). */
#include "h2nx_xbe.h"

#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static uint32_t rd32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int xbe_unpack(const uint8_t *pack, size_t pack_n, int i, char name[33], uint8_t **data, size_t *n)
{
    size_t at = 12;
    uint32_t count;
    if (pack_n < 12 || memcmp(pack, "H2XBE1\0", 8) || i < 0)
        return 0;
    for (count = rd32(pack + 8); count; count--, i--) {
        uint32_t size, packed;
        uLongf got;
        if (pack_n - at < 40)
            return 0;
        size = rd32(pack + at + 32);
        packed = rd32(pack + at + 36);
        if (pack_n - at - 40 < packed)
            return 0;
        if (i) {
            at += 40 + (size_t)packed;
            continue;
        }
        memcpy(name, pack + at, 32);
        name[32] = 0;
        got = size;
        if (!(*data = malloc(size ? size : 1)))
            return 0;
        if (uncompress(*data, &got, pack + at + 40, packed) != Z_OK || got != size) {
            free(*data);
            return 0;
        }
        *n = size;
        return 1;
    }
    return 0;
}
