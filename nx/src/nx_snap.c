/*
 * nx_snap.c -- test snapshots of what the game shows, with or without a window.
 *
 *   H2NX_SNAP_DIR=<dir>        write <dir>/snap-NNNN.bmp
 *   H2NX_SNAP_EVERY_MS=<ms>    how often (default 5000)
 *
 * The executor's flip hands each finished frame to the window with
 * xbox_FramebufferWindowPresent(fb_va, pitch) (toolkit video/fb_present_sdl.c).
 * The link wraps that call (-Wl,--wrap) to note the latest surface; the
 * snapshot thread reads it from guest memory: 640 wide, 2 bytes a pixel
 * (R5G6B5) or 4 (X8R8G8B8), as the toolkit's window reads it. A snapshot can
 * catch a frame being drawn over; it is a test aid, not a screenshot feature.
 */
#include <pthread.h>
#include "kernel/guest_ptr.h"   /* XBOX_HOST */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nx.h"

extern ptrdiff_t g_xbox_mem_offset;

static volatile uint32_t s_fb_va, s_fb_pitch, s_flips;

#if !defined(__APPLE__)     /* Apple's linker has no --wrap: no snapshots there */
void __real_xbox_FramebufferWindowPresent(uint32_t fb_va, uint32_t pitch);

void __wrap_xbox_FramebufferWindowPresent(uint32_t fb_va, uint32_t pitch)
{
    s_fb_va = fb_va;
    s_fb_pitch = pitch;
    s_flips++;
    __real_xbox_FramebufferWindowPresent(fb_va, pitch);
}
#endif

uint32_t h2nx_flip_count(void)
{
    return s_flips;
}

static int write_bmp(const char *path, uint32_t va, uint32_t pitch)
{
    const uint32_t w = 640, h = 480, bpp = pitch / 640u;
    uint32_t row = (w * 3u + 3u) & ~3u, img = row * h, total = 54u + img, y, x;
    uint8_t hdr[54], *line;
    const uint8_t *base;
    FILE *f;

    if (!va || (bpp != 2 && bpp != 4))
        return 0;
    base = (const uint8_t *)((uintptr_t)XBOX_HOST(va));   /* as present_copy() reads it */
    if (!(f = fopen(path, "wb")))
        return 0;
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &total, 4);
    hdr[10] = 54; hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    memcpy(hdr + 22, &h, 4);
    hdr[26] = 1; hdr[28] = 24;
    memcpy(hdr + 34, &img, 4);
    fwrite(hdr, 1, sizeof hdr, f);
    line = calloc(1, row);
    for (y = 0; y < h; y++) {
        const uint8_t *src = base + (size_t)(h - 1 - y) * pitch;
        for (x = 0; x < w; x++) {
            uint8_t r, g, b;
            if (bpp == 4 && getenv("H2NX_SNAP_ALPHA")) {   /* tests: the alpha channel as grey */
                r = g = b = src[x * 4 + 3];
            } else if (bpp == 4) {
                b = src[x * 4]; g = src[x * 4 + 1]; r = src[x * 4 + 2];
            } else {
                uint16_t p = (uint16_t)(src[x * 2] | src[x * 2 + 1] << 8);
                r = (uint8_t)(((p >> 11) & 31) * 255 / 31);
                g = (uint8_t)(((p >> 5) & 63) * 255 / 63);
                b = (uint8_t)((p & 31) * 255 / 31);
            }
            line[x * 3] = b; line[x * 3 + 1] = g; line[x * 3 + 2] = r;
        }
        fwrite(line, 1, row, f);
    }
    free(line);
    fclose(f);
    return 1;
}

/* One frame now (nx_vk_backend.c, H2NX_SNAP_FLIP). */
int h2nx_snap_write_va(const char *path, uint32_t va, uint32_t pitch)
{
    return write_bmp(path, va, pitch);
}

static void *snap_thread(void *arg)
{
    const char *dir = (const char *)arg;
    const char *every = getenv("H2NX_SNAP_EVERY_MS");
    unsigned ms = every ? (unsigned)atoi(every) : 5000u, n = 0;
    char path[1024];
    if (ms < 100)
        ms = 100;
    for (;;) {
        usleep(ms * 1000u);
        snprintf(path, sizeof path, "%s/snap-%04u.bmp", dir, n++);
        if (getenv("H2NX_SNAP_VA")) {   /* tests: a fixed 640x480 32-bit guest surface instead */
            if (!write_bmp(path, (uint32_t)strtoul(getenv("H2NX_SNAP_VA"), NULL, 16), 2560))
                fprintf(stderr, "[SNAP] %s: failed\n", path);
            continue;
        }
        if (!write_bmp(path, s_fb_va, s_fb_pitch))
            fprintf(stderr, "[SNAP] %s: no frame yet (flips %u)\n", path, s_flips);
        else
            fprintf(stderr, "[SNAP] %s: surface %08X pitch %u, flips %u\n", path, s_fb_va, s_fb_pitch, s_flips);
    }
    return NULL;
}

void h2nx_snap_start(void)
{
    const char *dir = getenv("H2NX_SNAP_DIR");
    pthread_t t;
    if (!dir || !*dir)
        return;
    mkdir(dir, 0755);
    if (pthread_create(&t, NULL, snap_thread, (void *)dir) == 0)
        pthread_detach(t);
}

/* The stall report: when no frame has been presented for H2NX_STALL_SECS
 * (default 6 on the Switch, off elsewhere unless set; 0 = off), the
 * watchdog's report goes to the log -- the game thread's registers and stack,
 * the recent indirect calls, the pushbuffer pointers and the latest
 * KeWaitForSingleObject (what a spinning wait waits for) -- once, and again
 * every 60 s while it lasts. The game goes on. Loading screens still flip, so
 * only a real stop trips it. */
extern void xbox_WatchdogReport(const char *why);   /* xbox_memory_layout.c */

static void *stall_thread(void *arg)
{
    unsigned secs = (unsigned)(uintptr_t)arg, still = 0;
    uint32_t last = s_flips;
    for (;;) {
        uint32_t f;
        sleep(1);
        f = s_flips;
        if (f != last || !f) {
            if (still >= secs && f != last)
                fprintf(stderr, "[STALL] frames again after %u s (flips %u)\n", still, f);
            last = f;
            still = 0;
            continue;
        }
        still++;
        if (still == secs || (still > secs && (still - secs) % 60 == 0)) {
            char why[96];
            snprintf(why, sizeof why, "[STALL] no frame presented for %u s (flips %u)", still, f);
            xbox_WatchdogReport(why);
        }
    }
    return NULL;
}

void h2nx_stall_watch_start(void)
{
    const char *e = getenv("H2NX_STALL_SECS");
#if defined(__SWITCH__)
    unsigned secs = 6;
#else
    unsigned secs = 0;
#endif
    pthread_t t;
    if (e && *e)
        secs = (unsigned)atoi(e);
    if (!secs)
        return;
    if (pthread_create(&t, NULL, stall_thread, (void *)(uintptr_t)secs) == 0) {
        pthread_detach(t);
        fprintf(stderr, "[STALL] a report if no frame is presented for %u s (H2NX_STALL_SECS)\n", secs);
    }
}
