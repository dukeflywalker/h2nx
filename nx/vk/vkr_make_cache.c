/* h2nx: makes the game's pipeline cache on a PC, so the console's first start
 * has nothing to compile.
 *
 * Builds every pipeline in the build's own list (pipe_list_gen.h) the way the
 * console's first start does (pcache_warm in vkr.c), then writes the cache
 * whole: the vk_pipeline.cache and vk_pipeline.cache.id a console would have
 * after its own first start. Run with mesa-switch's NVK built for the PC on
 * the nouveau noop drm-shim, posing as the Switch's GPU (tools/shadercache,
 * scripts/make-shader-cache.sh), and H2NX_VK_PIPECACHE=<folder>/vk_pipeline.cache.
 *
 * Usage: vkr_make_cache            (H2NX_WARM_THREADS: how many at once)
 * Prints "@@percent N" as it goes (the setup's progress lines). */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "vkr.h"

int main(void)
{
    VkrContext *c;
    uint32_t done = 0, total = 0;
    int last = -1;
    struct timespec ts = {0, 200 * 1000 * 1000};

    if (!getenv("H2NX_VK_PIPECACHE") || !*getenv("H2NX_VK_PIPECACHE")) {
        fprintf(stderr, "vkr_make_cache: set H2NX_VK_PIPECACHE to the cache file to write\n");
        return 2;
    }
    c = vkr_create();
    if (!c) {
        fprintf(stderr, "vkr_make_cache: no Vulkan device\n");
        return 1;
    }
    if (!vkr_set_target(c, 640, 480, 16777215.0f)) {
        fprintf(stderr, "vkr_make_cache: vkr_set_target failed\n");
        return 1;
    }
    if (!vkr_warm_progress(c, &done, &total)) {
        fprintf(stderr, "vkr_make_cache: nothing to build (the cache file already exists, or no list)\n");
        vkr_destroy(c);
        return 1;
    }
    do {
        int pct = total ? (int)(100.0 * done / total) : 0;
        if (pct != last) {
            printf("@@percent %d\n", pct);
            fflush(stdout);
            last = pct;
        }
        nanosleep(&ts, NULL);
    } while (vkr_warm_progress(c, &done, &total));
    if (!vkr_pcache_write_whole(c)) {
        fprintf(stderr, "vkr_make_cache: the cache was not written\n");
        vkr_destroy(c);
        return 1;
    }
    printf("@@percent 100\n");
    vkr_destroy(c);
    return 0;
}
