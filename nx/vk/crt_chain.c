/* h2nx: the CRT styles' preset player (crt_chain.h).
 *
 * Behaviour after librashader-runtime-vk 0.12.1 (MPL-2.0 OR GPL-3.0-only),
 * rewritten in C: filter_chain.rs frame() (the pass loop, feedback swaps,
 * Source and Original), filter_pass.rs and librashader-runtime binding.rs
 * (what each uniform and texture is given), scaling.rs (target sizes),
 * draw_quad.rs and quad.rs (the quads and MVPs), samplers.rs. Not done, and
 * refused at creation, because no style uses them: OriginalHistory and a
 * final pass read back as feedback. */
#include "crt_chain.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <zlib.h>

#include "../log.h"

extern const unsigned char crt_pack_start[];
extern const unsigned char crt_pack_end[];

#define NONE 0xFFFFFFFFu
#define MAX_TEX 32u

/* ── the pack (scripts/crt_bake.py build_pack) ─────────────────────────── */

enum { U_MVP, U_OUTPUT, U_FINAL_VIEWPORT, U_FRAME_COUNT, U_FRAME_DIRECTION, U_ROTATION, U_TOTAL_SUBFRAMES,
       U_CURRENT_SUBFRAME, U_PARAM, U_TEX_SIZE, U_ORIGINAL_ASPECT, U_ORIGINAL_ASPECT_ROTATED, U_ORIGINAL_FPS,
       U_FRAME_TIME_DELTA };
enum { T_ORIGINAL, T_SOURCE, T_HISTORY, T_PASS_OUTPUT, T_PASS_FEEDBACK, T_USER };
enum { S_SOURCE, S_VIEWPORT, S_ABSOLUTE, S_ORIGINAL };

typedef struct { uint32_t kind, index, ubo, push, bytes; } PkUni;
typedef struct { uint32_t sem, index, binding; } PkTex;
typedef struct {
    char *alias;
    uint32_t format, linear, wrap, mip_in, fcm, scale_valid, sxt, syt;
    float sx, sy;
    uint32_t ubo_binding, ubo_size, push_size, nu, nt;
    PkUni *u;
    PkTex *t;
    const unsigned char *vs, *fs;
    uint32_t vs_len, fs_len;
} PkPass;
typedef struct {
    char *name;
    uint32_t w, h, linear, wrap, mip, zlen;
    const unsigned char *z;
} PkLut;
typedef struct {
    char *path;
    uint32_t np, nl, npass;
    char **pname;
    float *pval;
    PkLut *l;
    PkPass *p;
} PkPreset;
typedef struct {
    char *token, *name;
    uint32_t hh, dk, lhh, ldk;
} PkStyle;

static struct {
    int ok;
    uint32_t ns, npr;
    PkStyle *s;
    PkPreset *pr;
} g_pk;
static pthread_once_t g_pk_once = PTHREAD_ONCE_INIT;

typedef struct { const unsigned char *p, *end; int bad; } Rd;

static uint32_t rd_u32(Rd *r)
{
    uint32_t v = 0;
    if (r->bad || r->end - r->p < 4) {
        r->bad = 1;
        return 0;
    }
    memcpy(&v, r->p, 4);
    r->p += 4;
    return v;
}

static float rd_f32(Rd *r)
{
    uint32_t v = rd_u32(r);
    float f;
    memcpy(&f, &v, 4);
    return f;
}

static const unsigned char *rd_blob(Rd *r, uint32_t *len)
{
    uint32_t n = rd_u32(r), pad;
    const unsigned char *d = r->p;
    *len = 0;
    pad = (4u - n % 4u) % 4u;
    if (r->bad || (size_t)(r->end - r->p) < (size_t)n + pad) {
        r->bad = 1;
        return NULL;
    }
    r->p += n + pad;
    *len = n;
    return d;
}

static char *rd_str(Rd *r)
{
    uint32_t n;
    const unsigned char *d = rd_blob(r, &n);
    char *s = r->bad ? NULL : malloc(n + 1u);
    if (!s) {
        r->bad = 1;
        return NULL;
    }
    if (n)
        memcpy(s, d, n);
    s[n] = 0;
    return s;
}

static uint32_t rd_count(Rd *r, uint32_t max)
{
    uint32_t n = rd_u32(r);
    if (n > max)
        r->bad = 1;
    return r->bad ? 0 : n;
}

static void *rd_calloc(Rd *r, uint32_t n, size_t sz)
{
    void *p = n ? calloc(n, sz) : NULL;
    if (n && !p)
        r->bad = 1;
    return p;
}

static void pack_read(void)
{
    Rd r = {crt_pack_start, crt_pack_end, 0};
    uint32_t i, j, k;
    if (crt_pack_end - crt_pack_start < 8 || memcmp(crt_pack_start, "H2CRTPK1", 8)) {
        log_msg(LOG_ERROR, "CRT", "the CRT pack is missing or not ours");
        return;
    }
    r.p += 8;
    if (r.p == r.end) {         /* built without Python or glslc */
        log_msg(LOG_WARN, "CRT", "this build has no CRT styles");
        g_pk.ok = 1;
        return;
    }
    g_pk.ns = rd_count(&r, 64);
    g_pk.s = rd_calloc(&r, g_pk.ns, sizeof *g_pk.s);
    for (i = 0; i < g_pk.ns && !r.bad; i++) {
        PkStyle *s = &g_pk.s[i];
        s->token = rd_str(&r);
        s->name = rd_str(&r);
        s->hh = rd_u32(&r);
        s->dk = rd_u32(&r);
        s->lhh = rd_u32(&r);
        s->ldk = rd_u32(&r);
    }
    g_pk.npr = rd_count(&r, 256);
    g_pk.pr = rd_calloc(&r, g_pk.npr, sizeof *g_pk.pr);
    for (i = 0; i < g_pk.npr && !r.bad; i++) {
        PkPreset *pr = &g_pk.pr[i];
        pr->path = rd_str(&r);
        pr->np = rd_count(&r, 4096);
        pr->pname = rd_calloc(&r, pr->np, sizeof *pr->pname);
        pr->pval = rd_calloc(&r, pr->np, sizeof *pr->pval);
        for (j = 0; j < pr->np && !r.bad; j++) {
            pr->pname[j] = rd_str(&r);
            pr->pval[j] = rd_f32(&r);
        }
        pr->nl = rd_count(&r, 64);
        pr->l = rd_calloc(&r, pr->nl, sizeof *pr->l);
        for (j = 0; j < pr->nl && !r.bad; j++) {
            PkLut *l = &pr->l[j];
            l->name = rd_str(&r);
            l->w = rd_u32(&r);
            l->h = rd_u32(&r);
            l->linear = rd_u32(&r);
            l->wrap = rd_u32(&r);
            l->mip = rd_u32(&r);
            l->z = rd_blob(&r, &l->zlen);
            if (!l->w || !l->h || l->w > 16384 || l->h > 16384 || l->wrap > 3)
                r.bad = 1;
        }
        pr->npass = rd_count(&r, 64);
        pr->p = rd_calloc(&r, pr->npass, sizeof *pr->p);
        for (j = 0; j < pr->npass && !r.bad; j++) {
            PkPass *p = &pr->p[j];
            p->alias = rd_str(&r);
            p->format = rd_u32(&r);
            p->linear = rd_u32(&r);
            p->wrap = rd_u32(&r);
            p->mip_in = rd_u32(&r);
            p->fcm = rd_u32(&r);
            p->scale_valid = rd_u32(&r);
            p->sxt = rd_u32(&r);
            p->sx = rd_f32(&r);
            p->syt = rd_u32(&r);
            p->sy = rd_f32(&r);
            p->ubo_binding = rd_u32(&r);
            p->ubo_size = rd_u32(&r);
            p->push_size = rd_u32(&r);
            p->nu = rd_count(&r, 1024);
            p->u = rd_calloc(&r, p->nu, sizeof *p->u);
            for (k = 0; k < p->nu && !r.bad; k++) {
                p->u[k].kind = rd_u32(&r);
                p->u[k].index = rd_u32(&r);
                p->u[k].ubo = rd_u32(&r);
                p->u[k].push = rd_u32(&r);
                p->u[k].bytes = rd_u32(&r);
            }
            p->nt = rd_count(&r, MAX_TEX);
            p->t = rd_calloc(&r, p->nt, sizeof *p->t);
            for (k = 0; k < p->nt && !r.bad; k++) {
                p->t[k].sem = rd_u32(&r);
                p->t[k].index = rd_u32(&r);
                p->t[k].binding = rd_u32(&r);
            }
            p->vs = rd_blob(&r, &p->vs_len);
            p->fs = rd_blob(&r, &p->fs_len);
            if (p->wrap > 3 || p->sxt > 3 || p->syt > 3 || p->vs_len % 4 || p->fs_len % 4 || !p->vs_len ||
                !p->fs_len)
                r.bad = 1;
        }
    }
    for (i = 0; i < g_pk.ns && !r.bad; i++)
        if (g_pk.s[i].hh >= g_pk.npr || g_pk.s[i].dk >= g_pk.npr)
            r.bad = 1;
    if (r.bad) {
        log_msg(LOG_ERROR, "CRT", "the CRT pack is damaged (%u bytes)", (unsigned)(crt_pack_end - crt_pack_start));
        g_pk.ns = 0;        /* leaked: read once a run */
        return;
    }
    g_pk.ok = 1;
}

static int pack(void)
{
    pthread_once(&g_pk_once, pack_read);
    return g_pk.ok;
}

int crt_style_count(void) { return pack() ? (int)g_pk.ns : 0; }

int crt_style_find(const char *token)
{
    uint32_t i;
    if (!token || !pack())
        return -1;
    for (i = 0; i < g_pk.ns; i++)
        if (!strcmp(g_pk.s[i].token, token))
            return (int)i;
    return -1;
}

const char *crt_style_token(int style)
{
    return pack() && style >= 0 && (uint32_t)style < g_pk.ns ? g_pk.s[style].token : NULL;
}

const char *crt_style_name(int style)
{
    return pack() && style >= 0 && (uint32_t)style < g_pk.ns ? g_pk.s[style].name : NULL;
}

uint32_t crt_style_lines(int style, int docked)
{
    if (!pack() || style < 0 || (uint32_t)style >= g_pk.ns)
        return 0;
    return docked ? g_pk.s[style].ldk : g_pk.s[style].lhh;
}

/* ── the chain ─────────────────────────────────────────────────────────── */

typedef struct {
    VkImage img;
    VkDeviceMemory mem;
    VkImageView view, rt;      /* every level, to sample; level 0, to draw into */
    uint32_t w, h, levels;
    VkFormat fmt;
    VkDeviceSize bytes;
    int fresh;                 /* made since the last record: clear it first */
} Img;

typedef struct {
    Img im;
    VkBuffer buf;
    VkDeviceMemory bmem;
    VkDeviceSize bytes;
    VkPipeline pipe;
    uint64_t when;             /* free once the records before this one have all ended */
} Grave;

typedef struct {
    const PkPass *pk;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkShaderModule vs, fs;
    VkPipeline pipe, fpipe;    /* into its own target; the final pass into out */
    VkFormat fpipe_fmt;
    Img out, fb;
    int has_fb, mips;
    uint32_t ubo_off;
    uint8_t push[256];
} Pass;

struct CrtChain {
    CrtDevice d;
    VkPhysicalDeviceMemoryProperties mp;
    VkPhysicalDeviceLimits lim;
    const PkPreset *pr;
    int style, docked, failed, uploaded;
    uint32_t n, nlut;
    Pass *p;
    Img *lut;
    float *param;
    VkSampler samp[4][2];
    VkBuffer vbo, ubo, stage;
    VkDeviceMemory vbo_mem, ubo_mem, stage_mem;
    VkDeviceSize ubo_stride, vbo_bytes, ubo_bytes, stage_bytes;
    uint8_t *ubo_map;
    VkQueryPool qp;
    uint8_t *qused;
    double ms_sum;
    uint32_t ms_n;
    Grave *grave;
    uint32_t ngrave, cgrave;
    uint64_t records, bytes;
};

static const VkSamplerAddressMode k_wrap[4] = {
    VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};

/* librashader quad.rs and draw_quad.rs: 4 offscreen vertices, then 4 final */
static const float k_quad[8][6] = {
    {-1, -1, 0, 1, 0, 0}, {-1, 1, 0, 1, 0, 1}, {1, -1, 0, 1, 1, 0}, {1, 1, 0, 1, 1, 1},
    {0, 0, 0, 1, 0, 0},   {0, 1, 0, 1, 0, 1},  {1, 0, 0, 1, 1, 0},  {1, 1, 0, 1, 1, 1}};
static const float k_identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
static const float k_default_mvp[16] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, -1, -1, 0, 1};

static int failed(CrtChain *ch, const char *what, VkResult r)
{
    log_msg(LOG_ERROR, "CRT", "style %s: %s failed (%d)", crt_style_token(ch->style), what, (int)r);
    ch->failed = 1;
    return 0;
}

static int mem_type(const CrtChain *ch, uint32_t bits, VkMemoryPropertyFlags want)
{
    uint32_t i;
    for (i = 0; i < ch->mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (ch->mp.memoryTypes[i].propertyFlags & want) == want)
            return (int)i;
    return -1;
}

static int buf_make(CrtChain *ch, VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *b, VkDeviceMemory *m,
                    void **map, VkDeviceSize *got)
{
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkMemoryRequirements rq;
    VkResult r;
    int t;
    bi.size = size ? size : 16;
    bi.usage = usage;
    if ((r = vkCreateBuffer(ch->d.dev, &bi, NULL, b)) != VK_SUCCESS)
        return failed(ch, "vkCreateBuffer", r);
    vkGetBufferMemoryRequirements(ch->d.dev, *b, &rq);
    t = mem_type(ch, rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (t < 0)
        return failed(ch, "a host-visible memory type", VK_ERROR_FEATURE_NOT_PRESENT);
    ai.allocationSize = rq.size;
    ai.memoryTypeIndex = (uint32_t)t;
    if ((r = vkAllocateMemory(ch->d.dev, &ai, NULL, m)) != VK_SUCCESS)
        return failed(ch, "vkAllocateMemory (buffer)", r);
    *got = rq.size;
    ch->bytes += rq.size;
    if ((r = vkBindBufferMemory(ch->d.dev, *b, *m, 0)) != VK_SUCCESS)
        return failed(ch, "vkBindBufferMemory", r);
    if ((r = vkMapMemory(ch->d.dev, *m, 0, VK_WHOLE_SIZE, 0, map)) != VK_SUCCESS)
        return failed(ch, "vkMapMemory", r);
    return 1;
}

static void buf_free(CrtChain *ch, VkBuffer b, VkDeviceMemory m, VkDeviceSize bytes)
{
    if (b)
        vkDestroyBuffer(ch->d.dev, b, NULL);
    if (m)
        vkFreeMemory(ch->d.dev, m, NULL);
    ch->bytes -= bytes;
}

static void img_free(CrtChain *ch, Img *im)
{
    if (im->rt && im->rt != im->view)
        vkDestroyImageView(ch->d.dev, im->rt, NULL);
    if (im->view)
        vkDestroyImageView(ch->d.dev, im->view, NULL);
    if (im->img)
        vkDestroyImage(ch->d.dev, im->img, NULL);
    if (im->mem)
        vkFreeMemory(ch->d.dev, im->mem, NULL);
    ch->bytes -= im->bytes;
    memset(im, 0, sizeof *im);
}

static uint32_t full_levels(uint32_t w, uint32_t h)
{
    uint32_t s = w > h ? w : h, n = 0;
    while (s) {
        n++;
        s >>= 1;
    }
    return n;
}

static int img_make(CrtChain *ch, Img *im, uint32_t w, uint32_t h, VkFormat fmt, int mips, VkImageUsageFlags usage)
{
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkMemoryRequirements rq;
    VkResult r;
    int t;
    memset(im, 0, sizeof *im);
    im->w = w;
    im->h = h;
    im->fmt = fmt;
    im->levels = mips ? full_levels(w, h) : 1;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = fmt;
    ii.extent.width = w;
    ii.extent.height = h;
    ii.extent.depth = 1;
    ii.mipLevels = im->levels;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = usage;
    if ((r = vkCreateImage(ch->d.dev, &ii, NULL, &im->img)) != VK_SUCCESS)
        return failed(ch, "vkCreateImage", r);
    vkGetImageMemoryRequirements(ch->d.dev, im->img, &rq);
    if ((t = mem_type(ch, rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) < 0)
        t = mem_type(ch, rq.memoryTypeBits, 0);
    ai.allocationSize = rq.size;
    ai.memoryTypeIndex = (uint32_t)t;
    if (t < 0 || (r = vkAllocateMemory(ch->d.dev, &ai, NULL, &im->mem)) != VK_SUCCESS) {
        vkDestroyImage(ch->d.dev, im->img, NULL);
        im->img = VK_NULL_HANDLE;
        return failed(ch, "vkAllocateMemory (image)", t < 0 ? VK_ERROR_FEATURE_NOT_PRESENT : r);
    }
    im->bytes = rq.size;
    ch->bytes += rq.size;
    if ((r = vkBindImageMemory(ch->d.dev, im->img, im->mem, 0)) != VK_SUCCESS)
        return failed(ch, "vkBindImageMemory", r);
    vi.image = im->img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = im->levels;
    vi.subresourceRange.layerCount = 1;
    if ((r = vkCreateImageView(ch->d.dev, &vi, NULL, &im->view)) != VK_SUCCESS)
        return failed(ch, "vkCreateImageView", r);
    im->rt = im->view;
    if (im->levels > 1) {
        vi.subresourceRange.levelCount = 1;
        if ((r = vkCreateImageView(ch->d.dev, &vi, NULL, &im->rt)) != VK_SUCCESS)
            return failed(ch, "vkCreateImageView (level 0)", r);
    }
    im->fresh = 1;
    return 1;
}

static void retire(CrtChain *ch, const Img *im, VkBuffer b, VkDeviceMemory bm, VkDeviceSize bytes, VkPipeline pipe,
                   uint64_t when)
{
    Grave *g;
    if (ch->ngrave == ch->cgrave) {
        uint32_t c = ch->cgrave ? ch->cgrave * 2 : 16;
        Grave *n = realloc(ch->grave, c * sizeof *n);
        if (!n) {               /* out of memory: leak it rather than free it in use */
            log_msg(LOG_ERROR, "CRT", "no memory to note an image to free");
            return;
        }
        ch->grave = n;
        ch->cgrave = c;
    }
    g = &ch->grave[ch->ngrave++];
    memset(g, 0, sizeof *g);
    if (im)
        g->im = *im;
    g->buf = b;
    g->bmem = bm;
    g->bytes = bytes;
    g->pipe = pipe;
    g->when = when;
}

static void bury(CrtChain *ch, int all)
{
    uint32_t i = 0;
    while (i < ch->ngrave) {
        Grave *g = &ch->grave[i];
        if (all || g->when + ch->d.slots <= ch->records) {
            img_free(ch, &g->im);
            if (g->buf || g->bmem)
                buf_free(ch, g->buf, g->bmem, g->bytes);
            if (g->pipe)
                vkDestroyPipeline(ch->d.dev, g->pipe, NULL);
            ch->grave[i] = ch->grave[--ch->ngrave];
        } else {
            i++;
        }
    }
}

static int format_ok(CrtChain *ch, VkFormat fmt, int mips)
{
    VkFormatProperties fp;
    VkFormatFeatureFlags want = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if (mips)
        want |= VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    vkGetPhysicalDeviceFormatProperties(ch->d.phys, fmt, &fp);
    if ((fp.optimalTilingFeatures & want) == want)
        return 1;
    log_msg(LOG_ERROR, "CRT", "style %s: format %d cannot be drawn into here", crt_style_token(ch->style), (int)fmt);
    ch->failed = 1;
    return 0;
}

static VkShaderModule module(CrtChain *ch, const unsigned char *code, uint32_t len)
{
    VkShaderModuleCreateInfo si = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    VkShaderModule m = VK_NULL_HANDLE;
    VkResult r;
    si.codeSize = len;
    si.pCode = (const uint32_t *)(const void *)code;   /* 4-aligned: the pack is, and every blob */
    if ((r = vkCreateShaderModule(ch->d.dev, &si, NULL, &m)) != VK_SUCCESS)
        failed(ch, "vkCreateShaderModule", r);
    return m;
}

static VkPipeline make_pipe(CrtChain *ch, Pass *p, VkFormat fmt)
{
    VkPipelineShaderStageCreateInfo stg[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_VERTEX_BIT, 0, "main", 0},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT, 0, "main", 0},
    };
    VkVertexInputBindingDescription vb = {0, 6 * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription va[2] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
                                               {1, 0, VK_FORMAT_R32G32_SFLOAT, 4 * sizeof(float)}};
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba = {0};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkGraphicsPipelineCreateInfo pi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult r;
    stg[0].module = p->vs;
    stg[1].module = p->fs;
    vin.vertexBindingDescriptionCount = 1;
    vin.pVertexBindingDescriptions = &vb;
    vin.vertexAttributeDescriptionCount = 2;
    vin.pVertexAttributeDescriptions = va;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    cba.colorWriteMask = 0xF;
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &fmt;
    pi.pNext = &ri;
    pi.stageCount = 2;
    pi.pStages = stg;
    pi.pVertexInputState = &vin;
    pi.pInputAssemblyState = &ia;
    pi.pViewportState = &vp;
    pi.pRasterizationState = &rs;
    pi.pMultisampleState = &ms;
    pi.pColorBlendState = &cb;
    pi.pDynamicState = &dy;
    pi.layout = p->layout;
    if ((r = vkCreateGraphicsPipelines(ch->d.dev, ch->d.cache, 1, &pi, NULL, &pipe)) != VK_SUCCESS) {
        failed(ch, "vkCreateGraphicsPipelines", r);
        return VK_NULL_HANDLE;
    }
    return pipe;
}

void crt_chain_destroy(CrtChain *ch)
{
    uint32_t i, j;
    if (!ch)
        return;
    bury(ch, 1);
    free(ch->grave);
    for (i = 0; i < ch->n; i++) {
        Pass *p = &ch->p[i];
        img_free(ch, &p->out);
        img_free(ch, &p->fb);
        if (p->pipe)
            vkDestroyPipeline(ch->d.dev, p->pipe, NULL);
        if (p->fpipe)
            vkDestroyPipeline(ch->d.dev, p->fpipe, NULL);
        if (p->vs)
            vkDestroyShaderModule(ch->d.dev, p->vs, NULL);
        if (p->fs)
            vkDestroyShaderModule(ch->d.dev, p->fs, NULL);
        if (p->layout)
            vkDestroyPipelineLayout(ch->d.dev, p->layout, NULL);
        if (p->dsl)
            vkDestroyDescriptorSetLayout(ch->d.dev, p->dsl, NULL);
    }
    for (i = 0; i < ch->nlut; i++)
        img_free(ch, &ch->lut[i]);
    for (i = 0; i < 4; i++)
        for (j = 0; j < 2; j++)
            if (ch->samp[i][j])
                vkDestroySampler(ch->d.dev, ch->samp[i][j], NULL);
    if (ch->vbo || ch->vbo_mem)
        buf_free(ch, ch->vbo, ch->vbo_mem, ch->vbo_bytes);
    if (ch->ubo || ch->ubo_mem)
        buf_free(ch, ch->ubo, ch->ubo_mem, ch->ubo_bytes);
    if (ch->stage || ch->stage_mem)
        buf_free(ch, ch->stage, ch->stage_mem, ch->stage_bytes);
    if (ch->qp)
        vkDestroyQueryPool(ch->d.dev, ch->qp, NULL);
    free(ch->qused);
    free(ch->param);
    free(ch->p);
    free(ch->lut);
    free(ch);
}

static uint32_t align_up(uint32_t v, uint32_t a) { return a ? (v + a - 1) / a * a : v; }

CrtChain *crt_chain_create(const CrtDevice *d, int style, int docked)
{
    CrtChain *ch;
    VkPhysicalDeviceProperties pp;
    uint32_t i, j, nq = 0;
    VkQueueFamilyProperties qf[16];
    VkDeviceSize lut_bytes = 0;
    uint8_t *stage_map = NULL;
    void *map;
    if (!pack() || style < 0 || (uint32_t)style >= g_pk.ns || !d || !d->slots) {
        log_msg(LOG_ERROR, "CRT", "no CRT style %d", style);
        return NULL;
    }
    if (!(ch = calloc(1, sizeof *ch)))
        return NULL;
    ch->d = *d;
    ch->style = style;
    ch->docked = docked;
    ch->pr = &g_pk.pr[docked ? g_pk.s[style].dk : g_pk.s[style].hh];
    vkGetPhysicalDeviceMemoryProperties(d->phys, &ch->mp);
    vkGetPhysicalDeviceProperties(d->phys, &pp);
    ch->lim = pp.limits;
    ch->n = ch->pr->npass;
    ch->p = calloc(ch->n ? ch->n : 1, sizeof *ch->p);
    ch->param = calloc(ch->pr->np ? ch->pr->np : 1, sizeof *ch->param);
    ch->qused = calloc(d->slots, 1);
    ch->nlut = ch->pr->nl;
    ch->lut = calloc(ch->nlut ? ch->nlut : 1, sizeof *ch->lut);
    if (!ch->p || !ch->param || !ch->qused || !ch->lut || !ch->n) {
        log_msg(LOG_ERROR, "CRT", "style %s: no memory", crt_style_token(style));
        crt_chain_destroy(ch);
        return NULL;
    }
    memcpy(ch->param, ch->pr->pval, ch->pr->np * sizeof *ch->param);

    /* what each pass reads */
    for (i = 0; i < ch->n; i++) {
        const PkPass *pk = &ch->pr->p[i];
        ch->p[i].pk = pk;
        ch->p[i].mips = i + 1 < ch->n && ch->pr->p[i + 1].mip_in;
        for (j = 0; j < pk->nt; j++) {
            if (pk->t[j].sem == T_HISTORY && pk->t[j].index > 0)
                goto unsupported;
            if (pk->t[j].sem == T_PASS_FEEDBACK && pk->t[j].index < ch->n)
                ch->p[pk->t[j].index].has_fb = 1;
            if ((pk->t[j].sem == T_PASS_OUTPUT && pk->t[j].index >= i) ||
                (pk->t[j].sem == T_PASS_FEEDBACK && pk->t[j].index >= ch->n) ||
                (pk->t[j].sem == T_USER && pk->t[j].index >= ch->nlut) || pk->t[j].sem > T_USER)
                goto unsupported;
        }
        for (j = 0; j < pk->nu; j++)
            if (pk->u[j].kind == U_TEX_SIZE) {
                uint32_t sem = pk->u[j].index >> 16, ix = pk->u[j].index & 0xFFFF;
                if (sem == T_HISTORY && ix > 0)
                    goto unsupported;
                if (sem == T_PASS_FEEDBACK && ix < ch->n)
                    ch->p[ix].has_fb = 1;
            }
        if (pk->push_size > sizeof ch->p[i].push || pk->push_size > ch->lim.maxPushConstantsSize) {
            log_msg(LOG_ERROR, "CRT", "style %s pass %u: %u bytes of push constants, the GPU takes %u",
                    crt_style_token(style), i, pk->push_size, ch->lim.maxPushConstantsSize);
            crt_chain_destroy(ch);
            return NULL;
        }
    }
    if (ch->p[ch->n - 1].has_fb)
        goto unsupported;

    /* samplers: wrap x filter, mipmaps filtered alike (librashader samplers.rs) */
    for (i = 0; i < 4; i++)
        for (j = 0; j < 2; j++) {
            VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
            VkResult r;
            si.magFilter = si.minFilter = j ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
            si.mipmapMode = j ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
            si.addressModeU = si.addressModeV = si.addressModeW = k_wrap[i];
            si.maxAnisotropy = 1.0f;
            si.maxLod = VK_LOD_CLAMP_NONE;
            si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
            if ((r = vkCreateSampler(d->dev, &si, NULL, &ch->samp[i][j])) != VK_SUCCESS) {
                failed(ch, "vkCreateSampler", r);
                goto fail;
            }
        }

    /* layouts and pipelines */
    for (i = 0; i < ch->n; i++) {
        Pass *p = &ch->p[i];
        const PkPass *pk = p->pk;
        VkDescriptorSetLayoutBinding b[MAX_TEX + 1];
        VkDescriptorSetLayoutCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, pk->push_size};
        uint32_t nb = 0;
        VkResult r;
        memset(b, 0, sizeof b);
        if (pk->ubo_binding != NONE) {
            b[nb].binding = pk->ubo_binding;
            b[nb].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            b[nb].descriptorCount = 1;
            b[nb].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
            nb++;
        }
        for (j = 0; j < pk->nt; j++, nb++) {
            b[nb].binding = pk->t[j].binding;
            b[nb].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            b[nb].descriptorCount = 1;
            b[nb].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        di.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT;
        di.bindingCount = nb;
        di.pBindings = b;
        if ((r = vkCreateDescriptorSetLayout(d->dev, &di, NULL, &p->dsl)) != VK_SUCCESS) {
            failed(ch, "vkCreateDescriptorSetLayout", r);
            goto fail;
        }
        li.setLayoutCount = 1;
        li.pSetLayouts = &p->dsl;
        li.pushConstantRangeCount = pk->push_size ? 1 : 0;
        li.pPushConstantRanges = &pr;
        if ((r = vkCreatePipelineLayout(d->dev, &li, NULL, &p->layout)) != VK_SUCCESS) {
            failed(ch, "vkCreatePipelineLayout", r);
            goto fail;
        }
        if (!(p->vs = module(ch, pk->vs, pk->vs_len)) || !(p->fs = module(ch, pk->fs, pk->fs_len)))
            goto fail;
        if (i + 1 < ch->n) {
            if (!format_ok(ch, (VkFormat)pk->format, p->mips) || !(p->pipe = make_pipe(ch, p, (VkFormat)pk->format)))
                goto fail;
        }
        p->ubo_off = (uint32_t)ch->ubo_stride;
        ch->ubo_stride += align_up(pk->ubo_size, (uint32_t)ch->lim.minUniformBufferOffsetAlignment);
    }

    /* the quads, the uniform ring, the lookup textures' bytes */
    if (!buf_make(ch, sizeof k_quad, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &ch->vbo, &ch->vbo_mem, &map, &ch->vbo_bytes))
        goto fail;
    memcpy(map, k_quad, sizeof k_quad);
    if (!buf_make(ch, ch->ubo_stride * d->slots, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &ch->ubo, &ch->ubo_mem, &map, &ch->ubo_bytes))
        goto fail;
    ch->ubo_map = map;
    for (i = 0; i < ch->nlut; i++)
        lut_bytes += (VkDeviceSize)ch->pr->l[i].w * ch->pr->l[i].h * 4u;
    if (ch->nlut) {
        if (!buf_make(ch, lut_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &ch->stage, &ch->stage_mem, &map,
                      &ch->stage_bytes))
            goto fail;
        stage_map = map;
        for (i = 0, lut_bytes = 0; i < ch->nlut; i++) {
            const PkLut *l = &ch->pr->l[i];
            uLongf want = (uLongf)l->w * l->h * 4u, got = want;
            /* Unpacked in ordinary memory, then copied: the staging buffer is
             * write-combined on the console, and zlib reads back what it has
             * written for every repeat. Unpacked in place, Newpixie's one
             * 1024x1024 texture took a second (run 151). */
            unsigned char *tmp = (unsigned char *)malloc(want);
            int bad = !tmp || uncompress(tmp, &got, l->z, l->zlen) != Z_OK || got != want;
            if (!bad)
                memcpy(stage_map + lut_bytes, tmp, want);
            free(tmp);
            if (bad) {
                log_msg(LOG_ERROR, "CRT", "style %s: lookup texture %s is damaged", crt_style_token(style), l->name);
                ch->failed = 1;
                goto fail;
            }
            if (!format_ok(ch, VK_FORMAT_R8G8B8A8_UNORM, (int)l->mip) ||
                !img_make(ch, &ch->lut[i], l->w, l->h, VK_FORMAT_R8G8B8A8_UNORM, (int)l->mip,
                          VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
                goto fail;
            lut_bytes += want;
        }
    }

    /* GPU time */
    vkGetPhysicalDeviceQueueFamilyProperties(d->phys, &nq, NULL);
    if (nq > 16)
        nq = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(d->phys, &nq, qf);
    if (d->qfam < nq && qf[d->qfam].timestampValidBits && pp.limits.timestampComputeAndGraphics) {
        VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = 2 * d->slots;
        if (vkCreateQueryPool(d->dev, &qi, NULL, &ch->qp) != VK_SUCCESS)
            ch->qp = VK_NULL_HANDLE;
    }
    log_msg(LOG_INFO, "CRT", "style %s (%s): %u passes, %u lookup textures, %u KB to start",
            crt_style_token(style), docked ? "docked" : "handheld", ch->n, ch->nlut, (unsigned)(ch->bytes >> 10));
    return ch;

unsupported:
    log_msg(LOG_ERROR, "CRT", "style %s reads something this player does not give (history or a late pass)",
            crt_style_token(style));
fail:
    crt_chain_destroy(ch);
    return NULL;
}

/* ── recording ─────────────────────────────────────────────────────────── */

static void barrier(VkCommandBuffer cmd, VkImage img, uint32_t base, uint32_t count, VkImageLayout from,
                    VkImageLayout to, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds,
                    VkAccessFlags2 da)
{
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    b.srcStageMask = ss;
    b.srcAccessMask = sa;
    b.dstStageMask = ds;
    b.dstAccessMask = da;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.baseMipLevel = base;
    b.subresourceRange.levelCount = count;
    b.subresourceRange.layerCount = 1;
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &di);
}

#define ST_ALL VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
#define ST_FRAG VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT
#define ST_COLOR VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT
#define ST_XFER VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT
#define AC_READ VK_ACCESS_2_SHADER_SAMPLED_READ_BIT
#define AC_COLOR VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT
#define AC_XR VK_ACCESS_2_TRANSFER_READ_BIT
#define AC_XW VK_ACCESS_2_TRANSFER_WRITE_BIT
#define L_READ VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
#define L_COLOR VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
#define L_SRC VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
#define L_DST VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL

/* a new image: zeros, then ready to be read */
static void clear_fresh(VkCommandBuffer cmd, Img *im)
{
    VkClearColorValue z;
    VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 0, 1};
    if (!im->img || !im->fresh)
        return;
    memset(&z, 0, sizeof z);
    rg.levelCount = im->levels;
    barrier(cmd, im->img, 0, im->levels, VK_IMAGE_LAYOUT_UNDEFINED, L_DST, ST_ALL, 0, ST_XFER, AC_XW);
    vkCmdClearColorImage(cmd, im->img, L_DST, &z, 1, &rg);
    barrier(cmd, im->img, 0, im->levels, L_DST, L_READ, ST_XFER, AC_XW, ST_ALL, AC_READ);
    im->fresh = 0;
}

/* level 0 is in `from` with `ss`/`sa` done: fill the rest by halving, leave every level readable */
static void mips(VkCommandBuffer cmd, Img *im, VkImageLayout from, VkPipelineStageFlags2 ss, VkAccessFlags2 sa)
{
    uint32_t l;
    barrier(cmd, im->img, 0, 1, from, L_SRC, ss, sa, ST_XFER, AC_XR);
    for (l = 1; l < im->levels; l++) {
        VkImageBlit bl;
        int32_t sw = (int32_t)(im->w >> (l - 1)), sh = (int32_t)(im->h >> (l - 1));
        int32_t dw = (int32_t)(im->w >> l), dh = (int32_t)(im->h >> l);
        memset(&bl, 0, sizeof bl);
        bl.srcSubresource.aspectMask = bl.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        bl.srcSubresource.mipLevel = l - 1;
        bl.dstSubresource.mipLevel = l;
        bl.srcSubresource.layerCount = bl.dstSubresource.layerCount = 1;
        bl.srcOffsets[1].x = sw > 0 ? sw : 1;
        bl.srcOffsets[1].y = sh > 0 ? sh : 1;
        bl.srcOffsets[1].z = 1;
        bl.dstOffsets[1].x = dw > 0 ? dw : 1;
        bl.dstOffsets[1].y = dh > 0 ? dh : 1;
        bl.dstOffsets[1].z = 1;
        barrier(cmd, im->img, l, 1, VK_IMAGE_LAYOUT_UNDEFINED, L_DST, ST_ALL, 0, ST_XFER, AC_XW);
        vkCmdBlitImage(cmd, im->img, L_SRC, im->img, L_DST, 1, &bl, VK_FILTER_LINEAR);
        barrier(cmd, im->img, l, 1, L_DST, L_SRC, ST_XFER, AC_XW, ST_XFER, AC_XR);
    }
    barrier(cmd, im->img, 0, im->levels, L_SRC, L_READ, ST_XFER, AC_XW | AC_XR, ST_ALL, AC_READ);
}

static void upload(CrtChain *ch, VkCommandBuffer cmd)
{
    VkDeviceSize off = 0;
    uint32_t i;
    for (i = 0; i < ch->nlut; i++) {
        Img *im = &ch->lut[i];
        VkBufferImageCopy c;
        memset(&c, 0, sizeof c);
        c.bufferOffset = off;
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.imageSubresource.layerCount = 1;
        c.imageExtent.width = im->w;
        c.imageExtent.height = im->h;
        c.imageExtent.depth = 1;
        barrier(cmd, im->img, 0, im->levels, VK_IMAGE_LAYOUT_UNDEFINED, L_DST, ST_ALL, 0, ST_XFER, AC_XW);
        vkCmdCopyBufferToImage(cmd, ch->stage, im->img, L_DST, 1, &c);
        if (im->levels > 1)
            mips(cmd, im, L_DST, ST_XFER, AC_XW);
        else
            barrier(cmd, im->img, 0, 1, L_DST, L_READ, ST_XFER, AC_XW, ST_ALL, AC_READ);
        im->fresh = 0;
        off += (VkDeviceSize)im->w * im->h * 4u;
    }
    if (ch->stage)                     /* used by this record: freed `slots` records on */
        retire(ch, NULL, ch->stage, ch->stage_mem, ch->stage_bytes, VK_NULL_HANDLE, ch->records + 1);
    ch->stage = VK_NULL_HANDLE;
    ch->stage_mem = VK_NULL_HANDLE;
    ch->stage_bytes = 0;
    ch->uploaded = 1;
}

static uint32_t scaled(uint32_t type, float f, uint32_t src, uint32_t vp, uint32_t orig)
{
    float v;
    switch (type) {
    case S_SOURCE: v = (float)src * f; break;
    case S_VIEWPORT: v = (float)vp * f; break;
    case S_ABSOLUTE: v = f; break;
    default: v = (float)orig * f; break;
    }
    v = roundf(v);
    return v < 1.0f ? 1u : v > 16384.0f ? 16384u : (uint32_t)v;
}

/* the target as it should be this frame: kept, or remade (old one freed later) */
static int sized(CrtChain *ch, Img *im, uint32_t w, uint32_t h, VkFormat fmt, int want_mips)
{
    uint32_t levels = want_mips ? full_levels(w, h) : 1;
    if (im->img && im->w == w && im->h == h && im->fmt == fmt && im->levels == levels)
        return 1;
    if (im->img)
        retire(ch, im, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, ch->records);
    memset(im, 0, sizeof *im);
    return img_make(ch, im, w, h, fmt, want_mips,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
}

typedef struct { VkImageView view; uint32_t w, h, wrap, linear; } Tex;

static void vec4(float *v, uint32_t w, uint32_t h)
{
    v[0] = (float)w;
    v[1] = (float)h;
    v[2] = 1.0f / (float)w;
    v[3] = 1.0f / (float)h;
}

static void put(uint8_t *base, uint32_t size, uint32_t off, const void *v, uint32_t n)
{
    if (base && off != NONE && off <= size && n <= size - off)
        memcpy(base + off, v, n);
}

int crt_chain_record(CrtChain *ch, VkCommandBuffer cmd, uint32_t slot, VkImage in_img, VkImageView in,
                     uint32_t iw, uint32_t ih, VkImageView out, VkFormat out_fmt,
                     uint32_t W, uint32_t H, const float rect[4], uint32_t frame)
{
    uint32_t i, j, vw, vh, src_w = iw, src_h = ih;
    VkDeviceSize zero = 0;
    Tex orig, srct;
    (void)in_img;
    if (!ch || ch->failed || !iw || !ih || !W || !H || slot >= ch->d.slots)
        return 0;
    ch->records++;
    bury(ch, 0);
    vw = rect[2] >= 1.0f ? (uint32_t)lroundf(rect[2]) : 1u;
    vh = rect[3] >= 1.0f ? (uint32_t)lroundf(rect[3]) : 1u;

    if (ch->qp) {
        uint64_t t[2];
        if (ch->qused[slot] &&
            vkGetQueryPoolResults(ch->d.dev, ch->qp, slot * 2, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) ==
                VK_SUCCESS &&
            t[1] > t[0]) {
            ch->ms_sum += (double)(t[1] - t[0]) * ch->d.ts_period / 1e6;
            ch->ms_n++;
        }
        vkCmdResetQueryPool(cmd, ch->qp, slot * 2, 2);
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, ch->qp, slot * 2);
        ch->qused[slot] = 1;
    }
    if (!ch->uploaded)
        upload(ch, cmd);

    /* feedback: last frame's output becomes this frame's PassFeedback (filter_chain.rs) */
    for (i = 0; i < ch->n; i++)
        if (ch->p[i].has_fb) {
            Img t = ch->p[i].out;
            ch->p[i].out = ch->p[i].fb;
            ch->p[i].fb = t;
        }
    /* targets, sized from the pass before (scaling.rs); the final pass draws into out */
    for (i = 0; i + 1 < ch->n; i++) {
        Pass *p = &ch->p[i];
        uint32_t w = scaled(p->pk->sxt, p->pk->sx, src_w, vw, iw), h = scaled(p->pk->syt, p->pk->sy, src_h, vh, ih);
        if (!sized(ch, &p->out, w, h, (VkFormat)p->pk->format, p->mips) ||
            (p->has_fb && !sized(ch, &p->fb, w, h, (VkFormat)p->pk->format, p->mips))) {
            log_msg(LOG_ERROR, "CRT", "style %s: no room for pass %u's %ux%u target", crt_style_token(ch->style), i, w, h);
            return 0;
        }
        clear_fresh(cmd, &p->out);
        clear_fresh(cmd, &p->fb);
        src_w = w;
        src_h = h;
    }
    {
        Pass *last = &ch->p[ch->n - 1];
        if (!last->fpipe || last->fpipe_fmt != out_fmt) {
            if (last->fpipe)       /* in use by records in flight */
                retire(ch, NULL, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, last->fpipe, ch->records);
            struct timespec t0, t1;
            last->fpipe = VK_NULL_HANDLE;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            if (!(last->fpipe = make_pipe(ch, last, out_fmt)))
                return 0;
            clock_gettime(CLOCK_MONOTONIC, &t1);
            last->fpipe_fmt = out_fmt;
            /* the build's last part, at its first frame ("made in" leaves it out) */
            fprintf(stderr, "[CRT] %s: last step made in %.0f ms\n", crt_style_token(ch->style),
                    (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6);
        }
    }

    orig.view = in;
    orig.w = iw;
    orig.h = ih;
    orig.wrap = ch->p[0].pk->wrap;
    orig.linear = ch->p[0].pk->linear;
    srct = orig;
    vkCmdBindVertexBuffers(cmd, 0, 1, &ch->vbo, &zero);
    for (i = 0; i < ch->n; i++) {
        Pass *p = &ch->p[i];
        const PkPass *pk = p->pk;
        int final = i + 1 == ch->n;
        uint8_t *ubo = ch->ubo_map ? ch->ubo_map + ch->ubo_stride * slot + p->ubo_off : NULL;
        uint32_t ow = final ? vw : p->out.w, oh = final ? vh : p->out.h;
        uint32_t fc = pk->fcm ? frame % pk->fcm : frame;
        VkWriteDescriptorSet w[MAX_TEX + 1];
        VkDescriptorImageInfo ii[MAX_TEX];
        VkDescriptorBufferInfo bi;
        VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
        VkViewport vp;
        VkRect2D sc;
        uint32_t nw = 0;
        srct.wrap = pk->wrap;
        srct.linear = pk->linear;

        /* uniforms (binding.rs bind_semantics) */
        memset(p->push, 0, sizeof p->push);
        for (j = 0; j < pk->nu; j++) {
            const PkUni *u = &pk->u[j];
            float v[16];
            uint32_t n = 4, ui;
            int32_t si;
            memset(v, 0, sizeof v);
            switch (u->kind) {
            case U_MVP: memcpy(v, final ? k_default_mvp : k_identity, 64); n = 64; break;
            case U_OUTPUT:
            case U_FINAL_VIEWPORT:
                if (u->kind == U_OUTPUT)
                    vec4(v, ow, oh);
                else
                    vec4(v, vw, vh);
                n = 16;
                break;
            case U_FRAME_COUNT: ui = fc; memcpy(v, &ui, 4); break;
            case U_FRAME_DIRECTION: si = 1; memcpy(v, &si, 4); break;
            case U_TOTAL_SUBFRAMES:
            case U_CURRENT_SUBFRAME: ui = 1; memcpy(v, &ui, 4); break;
            case U_PARAM: v[0] = u->index < ch->pr->np ? ch->param[u->index] : 0.0f; break;
            case U_ORIGINAL_ASPECT:
            case U_ORIGINAL_ASPECT_ROTATED: v[0] = (float)iw / (float)ih; break;
            case U_ORIGINAL_FPS: v[0] = 60.0f; break;
            case U_TEX_SIZE: {
                uint32_t sem = u->index >> 16, ix = u->index & 0xFFFF;
                n = 16;
                if (sem == T_ORIGINAL || sem == T_HISTORY)
                    vec4(v, iw, ih);
                else if (sem == T_SOURCE)
                    vec4(v, srct.w, srct.h);
                else if (sem == T_PASS_OUTPUT && ix < i)
                    vec4(v, ch->p[ix].out.w, ch->p[ix].out.h);
                else if (sem == T_PASS_FEEDBACK && ix < ch->n && ch->p[ix].fb.img)
                    vec4(v, ch->p[ix].fb.w, ch->p[ix].fb.h);
                else if (sem == T_USER && ix < ch->nlut)
                    vec4(v, ch->lut[ix].w, ch->lut[ix].h);
                else
                    n = 0;
                break;
            }
            default: n = 0; break;     /* Rotation, FrameTimeDelta: 0 */
            }
            if (n > u->bytes)
                n = u->bytes;
            if (!n)
                continue;
            put(ubo, pk->ubo_size, u->ubo, v, n);
            put(p->push, pk->push_size, u->push, v, n);
        }

        /* textures */
        if (pk->ubo_binding != NONE) {
            bi.buffer = ch->ubo;
            bi.offset = ch->ubo_stride * slot + p->ubo_off;
            bi.range = pk->ubo_size ? pk->ubo_size : VK_WHOLE_SIZE;
            memset(&w[nw], 0, sizeof w[nw]);
            w[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[nw].dstBinding = pk->ubo_binding;
            w[nw].descriptorCount = 1;
            w[nw].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            w[nw].pBufferInfo = &bi;
            nw++;
        }
        for (j = 0; j < pk->nt; j++) {
            const PkTex *t = &pk->t[j];
            Tex x = orig;
            switch (t->sem) {
            case T_ORIGINAL:
            case T_HISTORY: x = orig; break;
            case T_SOURCE: x = srct; break;
            case T_PASS_OUTPUT: {
                const Pass *q = &ch->p[t->index];
                x.view = q->out.view; x.w = q->out.w; x.h = q->out.h;
                x.wrap = q->pk->wrap; x.linear = q->pk->linear;
                break;
            }
            case T_PASS_FEEDBACK: {
                const Pass *q = &ch->p[t->index];
                x.view = q->fb.view; x.w = q->fb.w; x.h = q->fb.h;
                x.wrap = q->pk->wrap; x.linear = q->pk->linear;
                break;
            }
            default: {
                const PkLut *l = &ch->pr->l[t->index];
                x.view = ch->lut[t->index].view;
                x.wrap = l->wrap; x.linear = l->linear;
                break;
            }
            }
            ii[j].sampler = ch->samp[x.wrap & 3][x.linear ? 1 : 0];
            ii[j].imageView = x.view;
            ii[j].imageLayout = L_READ;
            memset(&w[nw], 0, sizeof w[nw]);
            w[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[nw].dstBinding = t->binding;
            w[nw].descriptorCount = 1;
            w[nw].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[nw].pImageInfo = &ii[j];
            nw++;
        }

        /* draw */
        if (!final)
            barrier(cmd, p->out.img, 0, 1, L_READ, L_COLOR, ST_ALL, AC_READ, ST_COLOR,
                    AC_COLOR | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT);
        ca.imageView = final ? out : p->out.rt;
        ca.imageLayout = L_COLOR;
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        ri.renderArea.extent.width = final ? W : p->out.w;
        ri.renderArea.extent.height = final ? H : p->out.h;
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;
        vkCmdBeginRendering(cmd, &ri);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, final ? p->fpipe : p->pipe);
        vkCmdPushDescriptorSet(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, nw, w);
        if (pk->push_size)
            vkCmdPushConstants(cmd, p->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               pk->push_size, p->push);
        if (final) {
            vp.x = rect[0];
            vp.y = rect[1];
            vp.width = (float)vw;
            vp.height = (float)vh;
        } else {
            vp.x = vp.y = 0.0f;
            vp.width = (float)p->out.w;
            vp.height = (float)p->out.h;
        }
        vp.minDepth = 0.0f;
        vp.maxDepth = 1.0f;
        sc.offset.x = (int32_t)vp.x;
        sc.offset.y = (int32_t)vp.y;
        sc.extent.width = (uint32_t)vp.width;
        sc.extent.height = (uint32_t)vp.height;
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        vkCmdDraw(cmd, 4, 1, final ? 4 : 0, 0);
        vkCmdEndRendering(cmd);
        if (!final) {
            if (p->out.levels > 1)
                mips(cmd, &p->out, L_COLOR, ST_COLOR, AC_COLOR);
            else
                barrier(cmd, p->out.img, 0, 1, L_COLOR, L_READ, ST_COLOR, AC_COLOR, ST_ALL, AC_READ);
            srct.view = p->out.view;
            srct.w = p->out.w;
            srct.h = p->out.h;
        }
    }
    if (ch->qp)
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, ch->qp, slot * 2 + 1);
    return 1;
}

double crt_chain_ms(CrtChain *ch)
{
    double ms;
    if (!ch || !ch->ms_n)
        return 0.0;
    ms = ch->ms_sum / ch->ms_n;
    ch->ms_sum = 0.0;
    ch->ms_n = 0;
    return ms;
}

uint32_t crt_chain_passes(const CrtChain *ch) { return ch ? ch->n : 0; }

uint64_t crt_chain_bytes(const CrtChain *ch) { return ch ? ch->bytes : 0; }
