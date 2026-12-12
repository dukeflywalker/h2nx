/* nx_render_thread.h -- the Vulkan back end on a thread of its own (nx_render_thread.c). */
#ifndef NX_RENDER_THREAD_H
#define NX_RENDER_THREAD_H

#include <stdint.h>
#include <kernel/nv2a_backend.h>
#include <kernel/nv2a_backend_ext.h>

void h2nx_rt_install(const Nv2aBackend *be, const Nv2aBackendExt *bex,
                     void (*zpass_write)(uint32_t va, uint64_t stamp, uint32_t count), int (*notify)(uint32_t value));
int h2nx_rt_on(void);
/* In order with the draws: a store, and nx_main.c's fence wake-up. */
void h2nx_rt_store(volatile uint32_t *p, uint32_t value);
void h2nx_rt_notify(uint32_t value);

/* The executor's state as of the draw being done, for nx_vk_backend.c. */
uint32_t be_reg(uint32_t method);
int be_clear_rect(uint32_t r[4]);
uint32_t be_prog_rev(void);

/* nx_vk_backend.c: whether be_draw_vsh would draw this batch (what it can say without trying). */
int h2nx_be_takes(const Nv2aXVsBatch *b);

#endif
