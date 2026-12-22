/* Calling the game's own functions from host code (h2nx_guest.h). Like the
 * account recovery's gcall (halo2-native-tu15/src/h2_account.c), but it keeps
 * every guest register, since it runs in the middle of the game's own calls. */
#include <stdio.h>

#include "h2nx_guest.h"
#include "recomp_types.h"
#include "kernel/xbox_memory_layout.h"

#define FAKE_RETURN 0xFFFF0000u

uint32_t h2nx_gcall(uint32_t va, uint32_t eax, uint32_t ecx, uint32_t esi, int n, const uint32_t *args)
{
    recomp_func_t f = recomp_lookup(va);
    uint32_t sa = g_eax, sb = g_ebx, sc = g_ecx, sd = g_edx, ss = g_esi, sdi = g_edi, sp = g_esp;
    uint32_t sbp = g_ebp, sseh = g_seh_ebp, r;
    int i;
    if (!f)
        f = recomp_lookup_manual(va);
    if (!f) {
        fprintf(stderr, "[MENU] no translated function at %08X\n", (unsigned)va);
        return 0;
    }
    for (i = n - 1; i >= 0; i--) {
        g_esp -= 4;
        ST32(g_esp, args[i]);
    }
    g_esp -= 4;
    ST32(g_esp, FAKE_RETURN);
    g_eax = eax;
    g_ecx = ecx;
    g_esi = esi;
    f();
    r = g_eax;
    g_eax = sa; g_ebx = sb; g_ecx = sc; g_edx = sd; g_esi = ss; g_edi = sdi; g_esp = sp;
    g_ebp = sbp; g_seh_ebp = sseh;
    return r;
}

uint32_t h2nx_galloc(uint32_t bytes)
{
    uint32_t va = xbox_HeapAlloc(bytes, 16), i;
    for (i = 0; va && i < bytes; i++)
        ST8(va + i, 0);
    return va;
}

uint32_t h2nx_gwstr(uint32_t buf, const char *s, uint32_t max_chars)
{
    const unsigned char *p = (const unsigned char *)(s ? s : "");
    uint32_t n = 0;
    if (!max_chars)
        return buf;
    while (*p && n + 1 < max_chars) {
        uint32_t c = *p++;
        if (c >= 0xE0 && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80) {
            c = (c & 0x0F) << 12 | (p[0] & 0x3Fu) << 6 | (p[1] & 0x3Fu);
            p += 2;
        } else if (c >= 0xC0 && (p[0] & 0xC0) == 0x80) {
            c = (c & 0x1F) << 6 | (p[0] & 0x3Fu);
            p += 1;
        } else if (c >= 0x80) {
            c = '?';
        }
        ST16(buf + 2 * n++, c);
    }
    ST16(buf + 2 * n, 0);
    return buf;
}
