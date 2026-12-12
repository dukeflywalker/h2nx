/*
 * The guest address space as a page map (XBOX_PAGEMAP, guest_ptr.h).
 *
 * h2nx: from SSX3NX's toolkit (src/kernel/guest_wasm.c of its Switch
 * patch, GPL-3.0-only), without the WebAssembly half, for the Switch and for
 * testing the Switch's memory model on the desktop.
 *
 * Natively the guest's 4 GB are laid out 1:1 at a host offset, with the RAM
 * mirrors and the tiled aperture as extra views of the same pages. Horizon
 * cannot alias pages or place them at a chosen address, so every guest access
 * goes through g_xbox_pagemap instead: one entry per guest MB holding the host
 * delta, host = va + delta.
 *
 *   0x00000000  RAM (the map size, 64 MB retail), plus mirrors every map size
 *               up to the contiguous window (same pages)
 *   0x80000000  contiguous window (XBOX_CONTIG_SIZE, its own storage, as in
 *               the native layout)
 *   0xF0000000  tiled aperture: the contiguous window again
 *   0xFD000000  NV2A registers, 16 MB of plain memory
 *   0xFE800000  MCPX registers, 8 MB (the device ranges are serviced by
 *               xbox_mmio_read/write before the page map is consulted)
 *   0xFF000000  flash, 1 MB
 *   elsewhere   one shared scratch MB: reads garbage, never traps
 *
 * recomp_types.h's fast path skips the map for the RAM block and the
 * contiguous window (g_xbox_ram_host, g_xbox_contig_host).
 */
#include "guest_ptr.h"
#if defined(XBOX_PAGEMAP)
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__SWITCH__)
#if defined(XBOX_FLAT_GUEST)
#include <switch.h>
#undef MB
#endif
#include <malloc.h>   /* memalign: newlib has no aligned_alloc for big alignments */
#else
#include <sys/mman.h>
#endif

#define MB (1u << 20)

xbox_pagemap_t g_xbox_pagemap[4096];
/* recomp_types.h XBOX_FAST_RAM: host address of guest VA 0. */
__attribute__((visibility("hidden"))) uint8_t *g_xbox_ram_host;
/* recomp_types.h XBOX_FAST_CONTIG: host address of guest 0x80000000 minus
 * 0x80000000. */
__attribute__((visibility("hidden"))) uintptr_t g_xbox_contig_host;

#if defined(XBOX_FLAT_GUEST)
/* h2nx: host address of guest 0 in the flat window (flat_map below): x28
 * of every guest thread (xbox_guest_regs.c). */
__attribute__((visibility("hidden"))) uint8_t *g_xbox_flat_host;
#endif

static uint8_t *s_ram, *s_contig, *s_nv2a, *s_mcpx, *s_flash, *s_scratch;
static size_t s_ram_size;
static uint32_t s_contig_base, s_contig_size;
static uintptr_t s_trap;      /* desktop: a 4 GB inaccessible window (see below) */

static uint8_t *block(size_t bytes)
{
#if defined(__SWITCH__)
    void *p = memalign(MB, bytes);
#else
    void *p = aligned_alloc(MB, bytes);
#endif
    if (p)
        memset(p, 0, bytes);
    return (uint8_t *)p;
}

#if defined(XBOX_FLAT_GUEST)
/*
 * h2nx (Switch): the guest's 4 GB laid out flat for the generated code
 * (recomp_types.h XBOX_FLAT_CODE). Horizon has no mmap, but a process started
 * by the homebrew loader may map its own memory a second time, where it likes
 * (svcMapProcessMemory), if that memory is code memory -- what the loader
 * makes of a program's own image. So the guest's blocks are made code memory
 * (svcMapProcessCodeMemory, read and write), and parts of them mapped into a
 * free 4 GB span of the address space:
 *
 *   +0x00000000  RAM           +0x80000000  the contiguous window
 *   +0xF0000000  the window again (tiled)   +0xFD000000  NV2A registers
 *
 * and nothing anywhere else: a guest access there stops the program, as on
 * the desktop's flat layout. The code memory's own address is what the host
 * uses (the page map): it is ordinary data to the system's services, which
 * the second mapping is not. Everything is aligned to 2 MB so the kernel can
 * map it in 2 MB blocks, 1 TLB entry each. The technique is melonDS's Switch
 * port's (its fast memory); the code here is our own.
 */
static void flat_fail(const char *what, Result rc)
{
    fprintf(stderr, "xbox_PagemapInit: the flat guest window: %s failed: 0x%X (%04u-%04u)\n", what, rc,
            2000 + R_MODULE(rc), R_DESCRIPTION(rc));
    abort();
}

/* heap: `bytes` of memory, 2 MB aligned, already cleared. Returns where it is
 * from now on; the heap address is dead. */
static uint8_t *flat_code_memory(uint8_t *heap, size_t bytes)
{
    const uintptr_t two = 2 * (uintptr_t)MB;
    Handle self = envGetOwnProcessHandle();
    uint8_t *at;
    Result rc;
    if (self == INVALID_HANDLE || !envIsSyscallHinted(0x73) || !envIsSyscallHinted(0x74) || !envIsSyscallHinted(0x77)) {
        fprintf(stderr, "xbox_PagemapInit: this launcher gives no process handle (%08X) or not the calls for the"
                " flat guest window (%d %d %d)\n", self, envIsSyscallHinted(0x73), envIsSyscallHinted(0x74),
                envIsSyscallHinted(0x77));
        abort();
    }
    virtmemLock();
    at = (uint8_t *)virtmemFindCodeMemory(bytes + two, 0x1000);
    at = at ? (uint8_t *)(((uintptr_t)at + two - 1) & ~(two - 1)) : NULL;
    rc = at ? svcMapProcessCodeMemory(self, (u64)at, (u64)heap, bytes) : MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    virtmemUnlock();
    if (R_FAILED(rc))
        flat_fail("svcMapProcessCodeMemory", rc);
    rc = svcSetProcessMemoryPermission(self, (u64)at, bytes, Perm_Rw);
    if (R_FAILED(rc))
        flat_fail("svcSetProcessMemoryPermission", rc);
    return at;
}

static void flat_map(uint32_t tiled_base, uint32_t tiled_size)
{
    const uintptr_t two = 2 * (uintptr_t)MB;
    const uint64_t span = (uint64_t)1 << 32;
    Handle self = envGetOwnProcessHandle();
    const struct { uint32_t va; const uint8_t *src; size_t bytes; const char *what; } part[] = {
        {0x00000000u, s_ram, s_ram_size, "RAM"},
        {s_contig_base, s_contig, s_contig_size, "the contiguous window"},
        {tiled_base, s_contig, tiled_size, "the tiled aperture"},
        {0xFD000000u, s_nv2a, 16 * MB, "the NV2A's registers"},
    };
    uint8_t *base;
    unsigned i;
    virtmemLock();
    base = (uint8_t *)virtmemFindAslr(span + two, 0x1000);
    base = base ? (uint8_t *)(((uintptr_t)base + two - 1) & ~(two - 1)) : NULL;
    if (!base || !virtmemAddReservation(base, span))
        flat_fail("finding 4 GB of addresses", MAKERESULT(Module_Libnx, LibnxError_OutOfMemory));
    for (i = 0; i < sizeof part / sizeof part[0]; i++) {
        Result rc = svcMapProcessMemory(base + part[i].va, self, (u64)part[i].src, part[i].bytes);
        if (R_FAILED(rc)) {
            fprintf(stderr, "xbox_PagemapInit: %s (guest %08X, %u MB at %p)\n", part[i].what, part[i].va,
                    (unsigned)(part[i].bytes / MB), (const void *)part[i].src);
            flat_fail("svcMapProcessMemory", rc);
        }
    }
    virtmemUnlock();
    g_xbox_flat_host = base;
    fprintf(stderr, "  [MEM] the game's code reaches guest memory through a flat window at %p\n", (void *)base);
}
#endif

static void map(uint32_t va, uint32_t bytes, uint8_t *host)
{
    uint32_t mb;
    for (mb = va >> 20; mb < ((va + (bytes - 1)) >> 20) + 1 && mb < 4096; mb++)
        g_xbox_pagemap[mb] = (xbox_pagemap_t)(uintptr_t)host - (xbox_pagemap_t)va;
}

/* Allocates every block and fills the page map. Returns the RAM block, the
 * host address of guest 0. */
void *xbox_PagemapInit(size_t ram_size, unsigned mirrors,
                       uint32_t contig_base, uint32_t contig_size,
                       uint32_t tiled_base, uint32_t tiled_size)
{
    uint32_t mb, m;

    if (s_ram)
        return s_ram;
    s_ram_size = ram_size;
    s_contig_base = contig_base;
    s_contig_size = contig_size;
#if defined(XBOX_WINDOW_AFTER_RAM)
    /* h2nx (Switch): RAM and the contiguous window in one block, the
     * window's 64 MB right after RAM's, so recomp_types.h's fast path finds
     * either from RAM's base without choosing a base (xbox_fast_host). */
    if (ram_size != 64 * MB || contig_size != 64 * MB) {
        fprintf(stderr, "xbox_PagemapInit: XBOX_WINDOW_AFTER_RAM needs 64 MB of RAM and a 64 MB"
                " contiguous window (%u MB, %u MB)\n", (unsigned)(ram_size / MB), contig_size / MB);
        abort();
    }
#if defined(XBOX_FLAT_GUEST)
    {   /* RAM, the window, the NV2A's registers, the MCPX's and the flash: one
         * block of whole 2 MB pieces, so it can be code memory (flat_map) */
        size_t all = ram_size + contig_size + (16 + 8 + 2) * (size_t)MB;
        uint8_t *h = (uint8_t *)memalign(2 * MB, all);
        if (h) {
            memset(h, 0, all);
            s_ram   = flat_code_memory(h, all);
            s_nv2a  = s_ram + ram_size + contig_size;
            s_mcpx  = s_nv2a + 16 * MB;
            s_flash = s_mcpx + 8 * MB;
        }
    }
#else
    s_ram     = block(ram_size + contig_size);
#endif
    s_contig  = s_ram ? s_ram + ram_size : NULL;
#else
    s_ram     = block(ram_size);
    s_contig  = block(contig_size);
#endif
#if !defined(XBOX_FLAT_GUEST)
    s_nv2a    = block(16 * MB);
    s_mcpx    = block(8 * MB);
    s_flash   = block(MB);
#endif
    s_scratch = block(MB);
    if (!s_ram || !s_contig || !s_nv2a || !s_mcpx || !s_flash || !s_scratch) {
        fprintf(stderr, "xbox_PagemapInit: out of memory\n");
        return NULL;
    }
    for (mb = 0; mb < 4096; mb++)
        g_xbox_pagemap[mb] = (xbox_pagemap_t)(uintptr_t)s_scratch - ((xbox_pagemap_t)mb << 20);
    for (m = 1; m <= mirrors; m++) {
        uint64_t lo = (uint64_t)m * ram_size;
        if (lo + ram_size > contig_base)
            break;
        map((uint32_t)lo, (uint32_t)ram_size, s_ram);
    }
    map(0, (uint32_t)ram_size, s_ram);
    map(contig_base, contig_size, s_contig);
    map(tiled_base, tiled_size < contig_size ? tiled_size : contig_size, s_contig);
    map(0xFD000000u, 16 * MB, s_nv2a);
    map(0xFE800000u, 8 * MB, s_mcpx);
    map(0xFF000000u, MB, s_flash);

    /* The fast path needs guest 0..64 MB to be s_ram linearly, and
     * 0x80000000..+64 MB to be s_contig linearly. */
    for (mb = 0; mb < 64; mb++)
        if (g_xbox_pagemap[mb] != (xbox_pagemap_t)(uintptr_t)s_ram) {
            fprintf(stderr, "xbox_PagemapInit: guest MB %u is not linear RAM (RAM %u MB)\n",
                    mb, (unsigned)(ram_size / MB));
            abort();
        }
    if (contig_base != 0x80000000u || contig_size < 64 * MB) {
        fprintf(stderr, "xbox_PagemapInit: contiguous window %08X + %u MB is not 0x80000000 + 64 MB\n",
                contig_base, contig_size / MB);
        abort();
    }
    g_xbox_ram_host = s_ram;
#if defined(XBOX_FLAT_GUEST)
    flat_map(tiled_base, tiled_size < contig_size ? tiled_size : contig_size);
    g_xbox_ram_base_reg = (uintptr_t)g_xbox_flat_host;   /* this thread's x28 (xbox_guest_regs.h) */
#elif defined(XBOX_GUEST_REGS_IN_CPU)
    g_xbox_ram_base_reg = (uintptr_t)s_ram;   /* this thread's x28 (xbox_guest_regs.h) */
#endif
    g_xbox_contig_host = (uintptr_t)s_contig - 0x80000000u;

#if !defined(__SWITCH__)
    /* The desktop test: host code that still adds a flat offset to a guest
     * address must fail at once, not read some other allocation. The layout
     * hands out this inaccessible 4 GB as the "offset" (xbox_PagemapOffset). */
    {
        void *t = mmap(NULL, (size_t)1 << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        s_trap = t == MAP_FAILED ? 0 : (uintptr_t)t;
    }
#endif
    fprintf(stderr, "  [MEM] page map: RAM %u MB at %p (+%u mirrors), contiguous %u MB at %p,"
            " NV2A %p, MCPX %p, flash %p; RAM and the contiguous window direct\n",
            (unsigned)(ram_size / MB), (void *)s_ram, m - 1, contig_size / MB, (void *)s_contig,
            (void *)s_nv2a, (void *)s_mcpx, (void *)s_flash);
    return s_ram;
}

/* What xbox_GetMemoryOffset() answers with the page map. Desktop: the
 * inaccessible window, so a flat sum faults (the crash report names the guest
 * address it meant). Switch: the RAM block, so a flat sum on a RAM address is
 * still right. */
uintptr_t xbox_PagemapOffset(void)
{
    return s_trap ? s_trap : (uintptr_t)s_ram;
}

/* Whether guest [va, va + len) is RAM (or a mirror of it) or the contiguous
 * window: one host block each, always mapped and writable. The host's
 * VirtualQuery cannot answer this here -- the blocks are not the Win32 shim's
 * mappings, so it reports them free -- and the kernel bridge's title-event
 * check (ke_guest_event_open) refused every event the game built itself: on
 * the Switch none got a host event, D3D's fence wait could never be woken,
 * and Halo 2 froze whenever it took that path (2026-12-06). */
int xbox_GuestIsBacked(uint32_t va, uint32_t len)
{
    const uint8_t *h = XBOX_HOST(va);
    if (!len || (uint64_t)va + len > ((uint64_t)1 << 32))
        return 0;
    if (s_ram && h >= s_ram && (size_t)(h - s_ram) + len <= s_ram_size)
        return 1;
    if (s_contig && h >= s_contig && (size_t)(h - s_contig) + len <= s_contig_size)
        return 1;
    return 0;
}

uint32_t xbox_HostToGuest(const void *host)
{
    const uint8_t *h = (const uint8_t *)host;
    if (s_ram && h >= s_ram && h < s_ram + s_ram_size)
        return (uint32_t)(h - s_ram);
#if defined(XBOX_FLAT_GUEST)
    if (g_xbox_flat_host && h >= g_xbox_flat_host && (uint64_t)(h - g_xbox_flat_host) < ((uint64_t)1 << 32))
        return (uint32_t)(h - g_xbox_flat_host);
#endif
    if (s_contig && h >= s_contig && h < s_contig + s_contig_size)
        return s_contig_base + (uint32_t)(h - s_contig);
    if (s_nv2a && h >= s_nv2a && h < s_nv2a + 16 * MB)
        return 0xFD000000u + (uint32_t)(h - s_nv2a);
    if (s_mcpx && h >= s_mcpx && h < s_mcpx + 8 * MB)
        return 0xFE800000u + (uint32_t)(h - s_mcpx);
    if (s_trap && (uintptr_t)h >= s_trap && (uintptr_t)h - s_trap < ((uint64_t)1 << 32))
        return (uint32_t)((uintptr_t)h - s_trap);
    return 0;
}
#endif
