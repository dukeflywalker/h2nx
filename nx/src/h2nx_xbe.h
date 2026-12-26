/* h2nx_xbe.h -- the 1.5 executables h2nx.nro holds (scripts/xbe_bake.py). */
#ifndef H2NX_XBE_H
#define H2NX_XBE_H
#include <stddef.h>
#include <stdint.h>
/* Unpacks file i of the pack: 1 with its name, bytes (malloc) and size; 0 past
 * the last, or if the pack is damaged. */
int xbe_unpack(const uint8_t *pack, size_t pack_n, int i, char name[33], uint8_t **data, size_t *n);
#endif
