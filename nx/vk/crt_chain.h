/* h2nx: the CRT styles' preset player.
 *
 * Runs a RetroArch shader preset (third_party/crt, baked into crt_pack.S by
 * scripts/crt_bake.py) over a picture: its passes, lookup textures, history
 * and feedback, the way librashader-runtime-vk 0.12.1 does (filter_chain.rs,
 * filter_pass.rs, draw_quad.rs). Two differences, both RetroArch's own
 * behaviour: the viewport a pass scales by and the final pass's OutputSize and
 * FinalViewportSize are the rectangle drawn into, not the whole output image.
 *
 * The caller owns the device, the queue and the command buffers; the player
 * records into them. Images it replaces are destroyed `slots` records later. */
#ifndef H2NX_CRT_CHAIN_H
#define H2NX_CRT_CHAIN_H

#include <stdint.h>
#include <vulkan/vulkan.h>

typedef struct CrtChain CrtChain;

typedef struct {
    VkPhysicalDevice phys;
    VkDevice dev;
    VkQueue queue;              /* not used yet: uploads go into the first record */
    uint32_t qfam;
    VkPipelineCache cache;      /* may be VK_NULL_HANDLE */
    uint32_t slots;             /* frames in flight: record slot s again only after its last use ended */
    float ts_period;            /* ns a timestamp tick */
} CrtDevice;

int crt_style_count(void);
int crt_style_find(const char *token);                 /* -1: none */
const char *crt_style_token(int style);
const char *crt_style_name(int style);
uint32_t crt_style_lines(int style, int docked);

CrtChain *crt_chain_create(const CrtDevice *d, int style, int docked);   /* NULL: logged */
void crt_chain_destroy(CrtChain *ch);                  /* waits for nothing: idle the device first */

/* in: the picture, SHADER_READ_ONLY (and TRANSFER_SRC usage), its gamma ramp
 * applied already. out: COLOR_ATTACHMENT_OPTIMAL before and after, W x H,
 * cleared outside rect = x, y, w, h. 0: failed, logged once; nothing drawn. */
int crt_chain_record(CrtChain *ch, VkCommandBuffer cmd, uint32_t slot, VkImage in_img, VkImageView in,
                     uint32_t iw, uint32_t ih, VkImageView out, VkFormat out_fmt,
                     uint32_t W, uint32_t H, const float rect[4], uint32_t frame);

double crt_chain_ms(CrtChain *ch);                     /* mean GPU ms since the last call, 0: none */
uint32_t crt_chain_passes(const CrtChain *ch);
uint64_t crt_chain_bytes(const CrtChain *ch);           /* GPU memory it holds now */

#endif
