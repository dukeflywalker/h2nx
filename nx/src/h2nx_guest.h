/* Calling the game's own (translated) functions from host code, for the
 * in-game h2nx Settings page (h2nx_menu.c). Game thread only. */
#ifndef H2NX_GUEST_H
#define H2NX_GUEST_H
#include <stdint.h>

/* Calls the translated function at guest address va with eax, ecx and esi set
 * and n stack arguments (args[0] nearest the return address, as pushed right
 * to left), then puts every guest register back as it was. Returns eax. */
uint32_t h2nx_gcall(uint32_t va, uint32_t eax, uint32_t ecx, uint32_t esi, int n, const uint32_t *args);
/* bytes of zeroed guest memory, never freed (callers allocate once) */
uint32_t h2nx_galloc(uint32_t bytes);
/* UTF-8 text as the game's 16-bit text at buf, at most max_chars with the end; returns buf */
uint32_t h2nx_gwstr(uint32_t buf, const char *utf8, uint32_t max_chars);

#endif
