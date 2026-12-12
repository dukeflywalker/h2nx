/* Guest VA -> host pointer, for host code that reads or writes guest memory
 * (device models, bridges, the NV2A executor, diagnostics).
 *
 * h2nx: from SSX3NX's toolkit (src/kernel/guest_ptr.h of its Switch
 * patch, GPL-3.0-only), without the WebAssembly half.
 *
 * Natively the guest is laid out 1:1 at a host offset, so this is offset + va
 * for every mapped range (RAM, its mirrors, the contiguous window, the
 * apertures). Horizon (the Switch) can neither map the same pages twice nor
 * place memory where the program asks, so there a page map with 1 MB
 * granularity gives each guest MB its host delta (guest_pagemap.c). Pointer
 * arithmetic on the result is fine within one mapped range: RAM, the
 * contiguous window and each aperture are one host block apiece.
 *
 * -DXBOX_PAGEMAP builds the page map on any 64-bit host (the desktop test of
 * the Switch's memory model). */
#ifndef XBOXRECOMP_GUEST_PTR_H
#define XBOXRECOMP_GUEST_PTR_H
#include <stddef.h>
#include <stdint.h>

#if !defined(XBOX_PAGEMAP) && defined(__SWITCH__)
#define XBOX_PAGEMAP 1
#endif

#if defined(XBOX_PAGEMAP)
typedef uintptr_t xbox_pagemap_t;
extern xbox_pagemap_t g_xbox_pagemap[4096];
#define XBOX_HOST(va) ((uint8_t *)(uintptr_t)((xbox_pagemap_t)(uint32_t)(va) + g_xbox_pagemap[(uint32_t)(va) >> 20]))
#else
/* Set as soon as the layout is mapped (xbox_MemoryLayoutInit). */
extern ptrdiff_t g_xbox_mem_offset;
#define XBOX_HOST(va) ((uint8_t *)(uintptr_t)g_xbox_mem_offset + (uint32_t)(va))
#endif

/* The inverse, for host code holding a pointer into guest memory: RAM and the
 * contiguous window (and, flat, anything in the window); else 0. */
uint32_t xbox_HostToGuest(const void *host);

#if defined(XBOX_PAGEMAP)
/* Guest [va, va + len) lies in RAM or the contiguous window (always backed). */
int xbox_GuestIsBacked(uint32_t va, uint32_t len);
#endif

#endif
