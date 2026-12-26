/*
 * nx_vk_backend.c -- the toolkit's render back end (nv2a_backend.h and
 * nv2a_backend_ext.h) on the Vulkan core in nx/vk (vkr.c, from SSX3NX).
 *
 * h2nx's own front end. It follows SSX3NX's src/vk/vkr_backend.c where the
 * two toolkits agree (target choice by the presented addresses, offscreen
 * targets keyed by guest address and sampled from the GPU, the combiner state
 * as the uber shader's uniforms), against this toolkit's interface:
 *
 *   base draw     screen-space batches: stage 0 times diffuse
 *   ext draw      transformed batches: four stages, the combiners, the fog factor
 *   clear, flip   as they come
 *   readback      the frame into guest memory at the flip, for the window
 *                 (toolkit fb_present_sdl.c) and anything that reads it
 *
 * Vertex programs still run on the CPU (no draw_vsh yet): the executor hands
 * over transformed vertices. Visibility tests count every test as visible
 * until they are implemented with occlusion queries.
 *
 * RECOMP_GPU=cpu keeps the toolkit's software rasteriser.
 */
#include <stddef.h>
#include "h2nx_settings.h"
#if defined(__SWITCH__)
void h2nx_boot_boost(int on);       /* h2nx_cpu_nx.c */
void h2nx_cpu_at_close(void);
#endif
#include "h2nx_clock.h"
#include "kernel/guest_ptr.h"   /* XBOX_HOST */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <kernel/nv2a_backend.h>
#include <kernel/nv2a_backend_ext.h>
#include <kernel/nv2a_combiner.h>

#include "vkr.h"
#include "crt_chain.h"     /* the CRT styles: their lines */
#include <kernel/recomp_perf.h>   /* RECOMP_PERF zones: draw, draw_tex, draw_vertex, draw_submit */
#include "nx.h"
#include "nx_render_thread.h"
#include "nx_wide.h"

extern ptrdiff_t g_xbox_mem_offset;

#define GUEST_PTR(va) ((uint8_t *)((uintptr_t)XBOX_HOST((uint32_t)(va))))

static VkrContext *s_vk;
static uint32_t s_w, s_h, s_pitch;      /* the main target, guest real pixels */
static float s_zmax;
static uint32_t s_front[4];             /* the addresses the flips present */
static int s_nfront, s_front_next;
static uint32_t s_flips, s_draws, s_declined, s_vsh_draws, s_wbuf_draws;

/* H2VK_DECAL_CYCLE=N (test): every N flips the draws with polygon offset
 * (the decals) change: 0 as they are, 1 without alpha kill, 2 the bias
 * toward the viewer taken once instead of 8 times, 3 no polygon offset. A
 * square at the frame's top left says which (red, green, blue, white), so a
 * picture of the screen shows both the decals and the setting. -1: off. */
static int decal_cycle_mode(void)
{
    static int n = -1;
    if (n < 0) {
        const char *e = getenv("H2VK_DECAL_CYCLE");
        n = e ? atoi(e) : 0;
        if (n < 0) n = 0;
    }
    return n > 0 ? (int)((s_flips / (uint32_t)n) % 4u) : -1;
}
static uint32_t s_zbias_draws;   /* draws with a polygon offset (xstate) */
static uint32_t s_tex_new, s_tex_changed, s_tex_again, s_tex_fail;   /* texture_for creations, by cause */
static uint32_t s_zeta[8];              /* depth (zeta) addresses the game has drawn with */
static int s_nzeta;
static uint32_t s_depth_as_colour;      /* batches skipped: they read a depth buffer as colour */

static void note_zeta(uint32_t va)
{
    int i;
    if (!va)
        return;
    for (i = 0; i < s_nzeta; i++)
        if (s_zeta[i] == va)
            return;
    if (s_nzeta < 8)
        s_zeta[s_nzeta++] = va;
}

/* Drawn into as colour: no longer a depth buffer, until a draw uses it as one
 * again. Halo 2 takes its scratch targets from one block of memory: at
 * 0x82B1B000 a shadow pass's depth in Outskirts' opening cinematic, and from
 * the beach on the picture the sea reflects. Counted as a depth buffer for
 * good, it had every draw of the sea skipped (xstate): the flat blue base
 * under the sea was all that showed (seen in play, 2026-12-09). */
static void drop_zeta(uint32_t va)
{
    int i;
    for (i = 0; i < s_nzeta; i++)
        if (s_zeta[i] == va) {
            s_zeta[i] = s_zeta[--s_nzeta];
            return;
        }
}

static int is_zeta(uint32_t va)
{
    int i;
    for (i = 0; i < s_nzeta; i++)
        if (s_zeta[i] == va)
            return 1;
    return 0;
}

static int is_known_front(uint32_t va)
{
    int i;
    for (i = 0; i < s_nfront; i++)
        if (s_front[i] == va)
            return 1;
    return 0;
}

/* ---- small helpers ------------------------------------------------------ */

static uint64_t mix64(uint64_t h, uint64_t v)
{
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h *= 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 33);
}

/* Four independent lanes over 32-byte steps, so the multiplies overlap: one
 * lane, each step waiting on the last, was 14% of the executor thread
 * (perf, Metropolis, 2026-12-07). The keys only live for the run. */
static uint64_t hash_bytes(const uint8_t *p, size_t n)
{
    uint64_t h0 = 0xCBF29CE484222325ull ^ n, h1 = 0x9E3779B97F4A7C15ull,
             h2 = 0xC2B2AE3D27D4EB4Full, h3 = 0x165667B19E3779F9ull;
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        uint64_t v[4];
        memcpy(v, p + i, 32);
        h0 = (h0 ^ v[0]) * 0x100000001B3ull; h0 ^= h0 >> 29;
        h1 = (h1 ^ v[1]) * 0x100000001B3ull; h1 ^= h1 >> 29;
        h2 = (h2 ^ v[2]) * 0x100000001B3ull; h2 ^= h2 >> 29;
        h3 = (h3 ^ v[3]) * 0x100000001B3ull; h3 ^= h3 >> 29;
    }
    for (; i + 8 <= n; i += 8) {
        uint64_t v;
        memcpy(&v, p + i, 8);
        h0 = (h0 ^ v) * 0x100000001B3ull;
        h0 ^= h0 >> 29;
    }
    for (; i < n; i++)
        h0 = (h0 ^ p[i]) * 0x100000001B3ull;
    return mix64(mix64(mix64(mix64(h0, h1), h2), h3), n);
}

static float unpack8(uint32_t v, int shift)
{
    return (float)((v >> shift) & 0xFF) / 255.0f;
}

/* ---- targets ------------------------------------------------------------- */

static int is_front(uint32_t va)
{
    int i;
    for (i = 0; i < s_nfront; i++)
        if (s_front[i] == va)
            return 1;
    return s_nfront == 0;
}

static void note_front(uint32_t va)
{
    int i;
    for (i = 0; i < s_nfront; i++)
        if (s_front[i] == va)
            return;
    if (s_nfront < 4)
        s_front[s_nfront++] = va;
    else {
        s_front[s_front_next] = va;
        s_front_next = (s_front_next + 1) % 4;
    }
}

static float zmax_of(const Nv2aRenderState *rs)
{
    return rs && rs->depth_max > 1.0f ? rs->depth_max : 16777215.0f;
}

/* Make the surface the current target: a presented one is the main target,
 * anything else an offscreen target keyed by its guest address. 0 if neither
 * is possible (the draw is skipped and counted). */
/* H2VK_SURF_STATS=1 (bring-up): per 300 flips, the draws each surface took
 * and whether it went to the main target or an offscreen one. */
#define SURF_STATS_N 16
static struct { uint32_t va, w, h, zeta, n, main; } s_surf_stats[SURF_STATS_N];
static int s_surf_stats_on = -1;

static void surf_stat(const Nv2aSurface *s, const Nv2aRenderState *rs, uint32_t w, uint32_t h, int main)
{
    int i;
    if (s_surf_stats_on < 0)
        s_surf_stats_on = getenv("H2VK_SURF_STATS") != NULL;
    if (!s_surf_stats_on)
        return;
    for (i = 0; i < SURF_STATS_N; i++) {
        if (s_surf_stats[i].n && s_surf_stats[i].va == s->color_va && s_surf_stats[i].main == (uint32_t)main)
            break;
        if (!s_surf_stats[i].n) {
            s_surf_stats[i].va = s->color_va; s_surf_stats[i].w = w; s_surf_stats[i].h = h;
            s_surf_stats[i].zeta = rs ? rs->zeta_va : 0; s_surf_stats[i].main = (uint32_t)main;
            break;
        }
    }
    if (i < SURF_STATS_N)
        s_surf_stats[i].n++;
}

static void surf_stats_report(void)
{
    int i;
    if (s_surf_stats_on <= 0)
        return;
    fprintf(stderr, "[H2VK] surfaces (draws in the last 300 flips; fronts");
    for (i = 0; i < s_nfront; i++)
        fprintf(stderr, " %08X", s_front[i]);
    fprintf(stderr, "):");
    for (i = 0; i < SURF_STATS_N && s_surf_stats[i].n; i++)
        fprintf(stderr, " %08X %ux%u zeta %08X %s %u;", s_surf_stats[i].va, s_surf_stats[i].w, s_surf_stats[i].h,
                s_surf_stats[i].zeta, s_surf_stats[i].main ? "MAIN" : "off", s_surf_stats[i].n);
    fprintf(stderr, "\n");
    memset(s_surf_stats, 0, sizeof s_surf_stats);
}

/* H2VK_NO_FOG=1 (bring-up experiment): fog off in every draw. Read once. */
static int no_fog(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("H2VK_NO_FOG") != NULL;
    return on;
}

static int s_xstate_why;                /* bring-up: why xstate declined (trace) */

static int pick_target(const Nv2aSurface *s, const Nv2aRenderState *rs)
{
    uint32_t w = s->clip_x + s->width, h = s->clip_y + s->height;
    float zmax = zmax_of(rs);

    if (rs) {
        if (rs->zeta_va && !is_zeta(rs->zeta_va) && getenv("H2VK_ZETA_LOG"))
            fprintf(stderr, "[H2VK] depth buffer %08X with colour %08X %ux%u mask %08X, flip %u\n",
                    rs->zeta_va, s->color_va, w, h, rs->color_mask, s_flips);
        note_zeta(rs->zeta_va);
    }
    surf_stat(s, rs, w, h, s->bytes_per_pixel == 4 && is_front(s->color_va) && w >= 320 && h >= 240
                           && w * 4 <= s->pitch + 3);

    if (!w || !h) {
        s_xstate_why = 5;
        return 0;
    }
    if (s->bytes_per_pixel == 4 && is_front(s->color_va) && w >= 320 && h >= 240
        && w * 4 <= s->pitch + 3) {
        vkr_offscreen_done(s_vk);
        /* h2nx: the main target is only made again when a draw needs more
         * room than it has. A smaller surface clip is the scissor below.
         * Halo 2's split screen draws into the frame with a half-height clip
         * (each player's view; the split-screen lobby's Spartans), and a
         * new target at each change threw the frame away -- the lobby's
         * panels never showed -- after waiting for the GPU. A depth range
         * change keeps the target too. H2VK_TARGET_FOLLOWS_CLIP=1: as before. */
        static int follow = -1;
        if (follow < 0)
            follow = getenv("H2VK_TARGET_FOLLOWS_CLIP") != NULL;
        if (follow ? (w != s_w || h != s_h) : (w > s_w || h > s_h)) {
            uint32_t nw = follow || w > s_w ? w : s_w, nh = follow || h > s_h ? h : s_h;
            if (!vkr_set_target(s_vk, nw, nh, zmax)) {
                s_xstate_why = 6;
                return 0;
            }
            s_w = nw; s_h = nh; s_zmax = zmax;
            fprintf(stderr, "[H2VK] main target %ux%u (surface %08X pitch %u)\n", nw, nh, s->color_va, s->pitch);
        } else if (zmax != s_zmax) {
            vkr_set_main_zmax(s_vk, zmax);
            s_zmax = zmax;
        }
        s_pitch = s->pitch;
        vkr_use_zeta(s_vk, rs ? rs->zeta_va : 0);
        vkr_set_scissor(s_vk, s->clip_x, s->clip_y, s->width, s->height);
        return 1;
    }
    if (w > 4096 || h > 4096) {
        s_xstate_why = 7;
        return 0;
    }
    {
        uint32_t full_w = s->bytes_per_pixel && s->pitch ? s->pitch / s->bytes_per_pixel : 0;
        /* Only a linear surface's pitch is its width: a swizzled one
         * (SET_SURFACE_FORMAT's type 2) is as large as its clip. Outskirts'
         * sea reflects a 512x256 picture at the address of the opening
         * cinematic's 512x512 shadow target: drawn into that one, it filled
         * the top half, and the sea showed it squashed toward the horizon,
         * dark below a ragged line (seen in play, 2026-12-10). */
        if (full_w < w || full_w > 4096 || ((be_reg(0x0208) >> 8) & 0xFu) == 2)
            full_w = 0;
        if (!vkr_offscreen_use(s_vk, s->color_va, w, h, full_w, 1.0f, zmax)) {
            s_xstate_why = 8;
            return 0;
        }
    }
    vkr_use_zeta(s_vk, rs ? rs->zeta_va : 0);   /* depth shared by zeta address (see vkr.c) */
    vkr_set_scissor(s_vk, s->clip_x, s->clip_y, s->width, s->height);
    return 1;
}

/* ---- textures ------------------------------------------------------------ */

static int fmt_is_dxt(uint32_t f) { return f == 0x0C || f == 0x0E || f == 0x0F; }

static int fmt_is_linear(uint32_t f)
{
    return (f >= 0x10 && f <= 0x13) || (f >= 0x1B && f <= 0x20) || (f >= 0x24 && f <= 0x26)
        || (f >= 0x2E && f <= 0x32) || (f >= 0x3F && f <= 0x41);
}

/* Bits a texel takes (DXT: per texel of a 4x4 block). */
static uint32_t fmt_bits(uint32_t f)
{
    switch (f) {
    case 0x0C: return 4;
    case 0x0E: case 0x0F: return 8;
    case 0x00: case 0x01: case 0x0B: case 0x13: case 0x19: case 0x1B: case 0x1F: return 8;
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x10: case 0x11: case 0x1A: case 0x1C:
    case 0x1D: case 0x20: case 0x24: case 0x25: case 0x26: case 0x27: case 0x28: case 0x29:
    case 0x2C: case 0x2D: case 0x30: case 0x31: case 0x32:
        return 16;
    default: return 32;
    }
}

/* Bytes of one level at w x h. */
static size_t level_bytes(const Nv2aTexture *t, uint32_t w, uint32_t h)
{
    if (fmt_is_dxt(t->color)) {
        uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
        return (size_t)bw * bh * (t->color == 0x0C ? 8u : 16u);
    }
    if (fmt_is_linear(t->color) && t->pitch)
        return (size_t)t->pitch * h;
    return (size_t)w * h * fmt_bits(t->color) / 8;
}

/* Bytes of the whole mip chain (levels >= 1). */
static size_t chain_bytes(const Nv2aTexture *t)
{
    uint32_t w = t->width, h = t->height, l, levels = t->levels ? t->levels : 1;
    size_t n = 0;
    for (l = 0; l < levels; l++) {
        n += level_bytes(t, w, h);
        if (w > 1) w >>= 1;
        if (h > 1) h >>= 1;
    }
    return n;
}

/* Bytes from one cube-map face to the next: the face's whole mip chain,
 * rounded up to the NV2A's 128-byte face alignment (xemu texture.c; the
 * toolkit's tex_face_stride). Without the rounding, faces 2-6 of a 64x64
 * DXT1 cube (2728 bytes a face) were read 88 bytes early per face: Halo 2's
 * sky and window reflection maps came out scrambled, with seams at the
 * cube's edges. */
static size_t cube_face_bytes(const Nv2aTexture *t)
{
    if (fmt_is_linear(t->color) && t->pitch)
        return ((size_t)t->pitch * t->height + 127u) & ~(size_t)127u;
    return (chain_bytes(t) + 127u) & ~(size_t)127u;
}

static uint32_t *s_scratch;
static size_t s_scratch_n;

/* Textures by identity (address, format, size...): the content key they had
 * when last hashed in full, a cheap fingerprint of their bytes, and when
 * (texture_for). */
#define TEX_SEEN_SETS 4096
#define TEX_SEEN_WAYS 4
#define TEX_REVERIFY 64     /* frames at most between full hashes of a texture in use (16 until
                             * 2026-12-07: hash_bytes was 2.1% of the console executor; the
                             * fingerprint catches a slot reloaded with another bitmap) */
static struct TexSeen { uint64_t ident, key, sample; uint32_t flip, verified, bad; } s_seen[TEX_SEEN_SETS][TEX_SEEN_WAYS];
/* bad: these contents could not be made into an image (a format with no
 * decoder): drawn white without being hashed and decoded again at each bind.
 * Four ways a set, the least recently bound one replaced: with one entry a
 * slot, two textures in use that shared a slot pushed each other out at every
 * bind and were both hashed in full every frame (Cairo on the desktop: 176
 * full hashes, 11 MB, a frame, 2026-12-07). */
static uint64_t s_hashed_bytes;
/* H2VK_TEX_REVERIFY=<flips>: another interval between full hashes (tests: 1 = every frame) */
static uint32_t tex_reverify(void)
{
    static uint32_t n;
    if (!n) {
        const char *e = getenv("H2VK_TEX_REVERIFY");
        n = e && atoi(e) > 0 ? (uint32_t)atoi(e) : TEX_REVERIFY;
    }
    return n;
}

static uint32_t s_full_hashes;
static uint32_t s_hash_new, s_hash_reverify, s_hash_changed;   /* why, for the flip report */

static struct TexSeen *seen_entry(uint64_t ident)
{
    struct TexSeen *set = s_seen[ident & (TEX_SEEN_SETS - 1)], *old = &set[0];
    int i;
    for (i = 0; i < TEX_SEEN_WAYS; i++) {
        if (set[i].ident == ident)
            return &set[i];
        if (set[i].flip < old->flip)
            old = &set[i];
    }
    return old;                         /* not there: the one to replace */
}

/* A fingerprint of a texture's bytes, a few hundred of them: the first and
 * last 64 and 32 words spread between. The palette (P8) is hashed whole. */
static uint64_t sample_of(const Nv2aTexture *t, size_t bytes)
{
    const uint8_t *p = GUEST_PTR(t->offset);
    uint64_t h;
    if (bytes <= 512)
        h = hash_bytes(p, bytes);
    else {
        size_t step = ((bytes - 64) / 32) & ~(size_t)7, i;
        h = mix64(hash_bytes(p, 64), hash_bytes(p + bytes - 64, 64));
        for (i = 0; i < 32; i++) {
            uint64_t v;
            memcpy(&v, p + 64 + i * step, 8);
            h = mix64(h, v);
        }
    }
    if (t->color == 0x0B && t->palette) {
        uint32_t entries = nv2a_p8_palette_entries(t->palette_entries);
        h = mix64(h, hash_bytes(GUEST_PTR(t->palette), (size_t)(entries ? entries : 256) * 4));
    }
    return h;
}

static uint32_t *scratch(size_t texels)
{
    if (texels > s_scratch_n) {
        uint32_t *n = realloc(s_scratch, texels * 4);
        if (!n)
            return NULL;
        s_scratch = n;
        s_scratch_n = texels;
    }
    return s_scratch;
}

/* Halo 2's glyph cache: the 256x256 LIN_A4R4G4B4 texture all its text is drawn
 * from, a letter a draw. The game writes a letter into it right before the
 * letter's first draw, so the checks below (in full every 57-64 frames, a
 * fingerprint once a frame) showed new letters late, or drew whatever was in
 * their place before. It is compared with a copy whenever the game has written
 * a letter since (h2_glyph_written), and now and then besides.
 *
 * Letters are added in free space until the texture is full, so a frame's
 * draws can share one image with all its letters (vkr_dyn_set's amend); when
 * the game replaces a letter (it waits for the GPU first), the draws after
 * that get another image. */
extern uint32_t g_h2_glyph_va, g_h2_glyphs;     /* nx_hooks.c */
static uint32_t s_glyph_changes, s_glyph_images;

static int is_glyph_cache(const Nv2aTexture *t, int cube)
{
    return t->color == 0x1D && t->width == 256 && t->height == 256 && t->pitch >= 512 && !cube
        && ((t->offset ^ __atomic_load_n(&g_h2_glyph_va, __ATOMIC_RELAXED)) & 0x03FFFFFFu) == 0;
}

static VkrTex *glyph_tex(const Nv2aTexture *t)
{
    static uint16_t copy[256 * 256];            /* what the image shows */
    static uint32_t px[256 * 256];              /* as A8R8G8B8 */
    static uint32_t seen, checked;              /* letters written and the flip, at the last check */
    static int have;
    uint32_t written = __atomic_load_n(&g_h2_glyphs, __ATOMIC_ACQUIRE), x, y, y0 = 256, y1 = 0;
    int replaced = !have;
    VkrTex *vt = vkr_dyn_cur(s_vk);
    if (vt && have && written == seen && s_flips - checked < tex_reverify())
        return vt;
    for (y = 0; y < 256; y++) {
        const uint16_t *src = (const uint16_t *)(const void *)GUEST_PTR(t->offset + y * t->pitch);
        uint16_t *dst = copy + y * 256;
        if (have && !memcmp(src, dst, 512))
            continue;
        if (y < y0) y0 = y;
        y1 = y + 1;
        for (x = 0; x < 256; x++) {
            uint32_t v = src[x];
            if (have && v == dst[x])
                continue;
            if (dst[x] & 0xF000)                /* it showed something here */
                replaced = 1;
            dst[x] = (uint16_t)v;
            px[y * 256 + x] = ((v >> 12 & 0xF) << 24 | (v >> 8 & 0xF) << 16 | (v >> 4 & 0xF) << 8 | (v & 0xF)) * 17u;
        }
    }
    have = 1;
    seen = written;
    checked = s_flips;
    if (vt && y1 <= y0)
        return vt;
    s_glyph_changes++;
    if (vt && !replaced) {
        VkrTex *nt = vkr_dyn_set(s_vk, 256, 256, px, y0, y1, 1);
        s_glyph_images += nt != vt;
        vt = nt;
    } else {
        vt = vkr_dyn_set(s_vk, 256, 256, px, 0, 256, 0);
        s_glyph_images++;
    }
    return vt;
}

/* A bump-environment displacement map of signed bytes (G8B8, with
 * SET_TEXTURE_FILTER's GSIGNED and BSIGNED): Halo 2's water ripples. */
static int is_signed_g8b8(const Nv2aTexture *t)
{
    return (t->color == 0x28 || t->color == 0x17) && (t->filter & 0xC0000000u) == 0xC0000000u;
}

/* A picture laid out by lines and 64 KB or more: a film's, which the game's
 * player writes anew each frame. Checked in full every frame: its changes are
 * often too faint or too small for the fingerprint (the Bungie logo's shadow
 * stood still for three seconds and was gone at once; run 64). */
static int is_movie_size(const Nv2aTexture *t, int cube)
{
    return !cube && fmt_is_linear(t->color) && !(t->color >= 0x2E && t->color <= 0x31)      /* (those: depth) */
        && (size_t)t->pitch * t->height >= 65536;
}

/* A texture's contents and shape, in full. */
static uint64_t content_key(const Nv2aTexture *t, int cube, size_t bytes)
{
    uint64_t key = hash_bytes(GUEST_PTR(t->offset), bytes);
    key = mix64(key, ((uint64_t)t->color << 40) ^ ((uint64_t)t->width << 20) ^ t->height);
    key = mix64(key, ((uint64_t)t->levels << 8) ^ (uint64_t)cube ^ ((uint64_t)t->pitch << 16));
    if (is_signed_g8b8(t))
        key = mix64(key, 0x7369676E6564ull);
    if (t->color == 0x0B && t->palette) {
        uint32_t entries = nv2a_p8_palette_entries(t->palette_entries);
        key = mix64(key, hash_bytes(GUEST_PTR(t->palette), (size_t)(entries ? entries : 256) * 4));
    }
    return key;
}

/* H2VK_TEX_CHECK=1 (test, slow): every texture in full every frame, and a
 * line for each whose fingerprint did not show new contents: drawn stale. */
static int tex_check(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("H2VK_TEX_CHECK") != NULL;
    return on;
}

static void tex_check_missed(const Nv2aTexture *t, int cube, uint32_t after)
{
    static struct { uint32_t va, shape, n; } seen[1024];
    static int n;
    uint32_t shape = t->color << 24 ^ t->width << 12 ^ t->height;
    int i;
    for (i = 0; i < n && !(seen[i].va == t->offset && seen[i].shape == shape); i++) {}
    if (i == n) {
        if (n == 1024)
            return;
        seen[n].va = t->offset;
        seen[n++].shape = shape;
    }
    seen[i].n++;
    if ((seen[i].n & (seen[i].n - 1)) == 0)
        fprintf(stderr, "[H2VK] flip %u: texture %08X format 0x%02X %ux%u%s has new contents its fingerprint missed"
                " (%u frames so far; checked %u flips ago)\n", s_flips, t->offset, t->color, t->width, t->height,
                cube ? " cube" : "", seen[i].n, after);
}

/* The GPU image for a stage's texture: an offscreen target drawn earlier, or
 * the guest's bytes uploaded (cached by their content). */
static int s_tf_seen;                    /* texture_for's last: checked earlier this frame, unchanged */

static VkrTex *texture_for(const Nv2aTexture *t, int cube)
{
    s_tf_seen = 0;
    VkrTex *vt;
    size_t bytes;
    uint64_t key;
    struct TexSeen *e;

    if (!t->width || !t->height || t->width > 4096 || t->height > 4096)
        return NULL;
    if (is_known_front(t->offset))      /* the frame being built (Halo 2's glow chain) */
        return vkr_main_tex(s_vk);
    vt = vkr_offscreen_tex(s_vk, t->offset);
    if (vt)
        return vt;
    if (is_glyph_cache(t, cube) && (uint64_t)t->offset + 256 * t->pitch <= 0x100000000ull
        && (vt = glyph_tex(t)) != NULL)
        return vt;
    bytes = fmt_is_dxt(t->color) ? chain_bytes(t) : level_bytes(t, t->width, t->height);
    if (cube)
        bytes = cube_face_bytes(t) * 6;
    if (!bytes || (uint64_t)t->offset + bytes > 0x100000000ull)
        return NULL;
    /* Hashing every texture's bytes in full every frame was the renderer's
     * largest CPU cost (18% of the process in combat, 2026-12-05). A texture
     * is hashed in full when first seen and then every 57..64 frames it is
     * used (staggered); between, it keeps its key while its fingerprint is
     * unchanged -- a texture slot reloaded with another bitmap changes it at
     * once. Within a frame a texture checked once is not checked again. */
    {
        uint32_t reverify = is_movie_size(t, cube) ? 1 : tex_reverify();
        uint64_t ident = mix64(mix64(((uint64_t)t->offset << 32) ^ t->color, ((uint64_t)t->width << 32) ^ t->height),
                               ((uint64_t)t->levels << 40) ^ ((uint64_t)t->pitch << 8) ^ (uint64_t)cube
                               ^ ((uint64_t)t->palette << 16) ^ (uint64_t)is_signed_g8b8(t) << 1);
        e = seen_entry(ident);
        uint64_t sample = 0;
        int have_sample = 0;
        if (e->ident == ident) {
            if (e->flip == s_flips) {
                if (e->bad)
                    return NULL;
                if ((vt = vkr_tex_find(s_vk, e->key)) != NULL) {
                    s_tf_seen = 1;
                    return vt;
                }
            } else if (s_flips - e->verified < reverify) {
                sample = sample_of(t, bytes);
                have_sample = 1;
                if (sample == e->sample && e->bad) {
                    e->flip = s_flips;
                    return NULL;
                }
                if (sample == e->sample && (vt = vkr_tex_find(s_vk, e->key)) != NULL) {
                    e->flip = s_flips;
                    if (tex_check() && content_key(t, cube, bytes) != e->key)
                        tex_check_missed(t, cube, s_flips - e->verified);
                    return vt;
                }
            }
        }
        if (e->ident != ident)
            s_hash_new++;
        else if (have_sample && sample != e->sample)
            s_hash_changed++;
        else
            s_hash_reverify++;
        key = content_key(t, cube, bytes);
        s_full_hashes++;
        s_hashed_bytes += bytes;
        if (e->ident == ident && e->key == key && e->bad) {
            e->flip = s_flips;
            e->sample = have_sample ? sample : sample_of(t, bytes);
            e->verified = s_flips - (uint32_t)(ident >> 61);
            return NULL;
        }
        e->ident = ident;
        e->key = key;
        e->bad = 0;
        e->sample = have_sample ? sample : sample_of(t, bytes);
        e->flip = s_flips;
        e->verified = s_flips - (uint32_t)(ident >> 61);
    }
    vt = vkr_tex_find(s_vk, key);
    if (vt)
        return vt;
    {   /* bring-up stats: why a texture is created -- a new identity (address,
         * format, size), new contents at a known one, or contents created
         * before (evicted and needed again). Printed with the flip report. */
        static uint64_t ids[65536], keys[65536];
        uint64_t idn = mix64(((uint64_t)t->offset << 32) ^ t->color, ((uint64_t)t->width << 32) ^ t->height ^ (uint64_t)cube << 63);
        uint32_t hi = (uint32_t)idn & 65535u, hk = (uint32_t)key & 65535u, n;
        int seen_id = 0, seen_key = 0;
        for (n = 0; n < 64 && ids[hi]; n++, hi = (hi + 1) & 65535u)
            if (ids[hi] == idn) { seen_id = 1; break; }
        if (!seen_id && n < 64) ids[hi] = idn;
        for (n = 0; n < 64 && keys[hk]; n++, hk = (hk + 1) & 65535u)
            if (keys[hk] == key) { seen_key = 1; break; }
        if (!seen_key && n < 64) keys[hk] = key;
        if (seen_key) s_tex_again++;
        else if (seen_id) s_tex_changed++;
        else s_tex_new++;
    }
    {   /* H2VK_DUMP_TEX=<hex va>[,...] (bring-up): write those textures' first
         * level as they are decoded, to H2VK_DUMP_DIR (default .) as
         * tex-<va>-<fmt>-<w>x<h>.pam (RGBA; a cube map's six faces stacked) */
        static uint32_t want[16];
        static int nwant = -1;
        int i;
        if (nwant < 0) {
            const char *e = getenv("H2VK_DUMP_TEX");
            nwant = 0;
            while (e && *e && nwant < 16) {
                char *end;
                int fmt = *e == 'f' || *e == 'F';   /* f<hex>: every texture of that format */
                want[nwant++] = (uint32_t)strtoul(e + fmt, &end, 16) | (fmt ? 0x80000000u : 0u);
                e = *end == ',' ? end + 1 : NULL;
            }
        }
        for (i = 0; i < nwant; i++) {
            if ((want[i] & 0x80000000u) ? (want[i] & 0xFFu) != t->color : want[i] != t->offset)
                continue;
            uint32_t nface = cube ? 6 : 1, f;
            size_t texels = (size_t)t->width * t->height;
            uint32_t *px = scratch(texels * nface);
            int ok = px != NULL;
            for (f = 0; ok && f < nface; f++) {
                Nv2aTexture ft = *t;
                ft.offset = t->offset + (uint32_t)(cube_face_bytes(t) * f);
                ok = nv2a_backend_decode_texture(&ft, px + f * texels);
            }
            if (ok) {
                char path[512];
                const char *dir = getenv("H2VK_DUMP_DIR");
                FILE *fp;
                snprintf(path, sizeof path, "%s/tex-%08X-%02X-%ux%u%s.pam", dir ? dir : ".", t->offset,
                         t->color, t->width, t->height, cube ? "-cube" : "");
                if ((fp = fopen(path, "wb")) != NULL) {
                    size_t n;
                    fprintf(fp, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n",
                            t->width, t->height * nface);
                    for (n = 0; n < texels * nface; n++) {
                        uint32_t c = px[n];
                        unsigned char q[4] = { (unsigned char)(c >> 16), (unsigned char)(c >> 8),
                                               (unsigned char)c, (unsigned char)(c >> 24) };
                        fwrite(q, 1, 4, fp);
                    }
                    fclose(fp);
                    fprintf(stderr, "[H2VK] dumped %s\n", path);
                }
            }
        }
    }
    if (fmt_is_dxt(t->color) && !cube) {
        vt = vkr_tex_create_dxt(s_vk, key, t->width, t->height, t->levels ? t->levels : 1,
                                GUEST_PTR(t->offset), chain_bytes(t),
                                /* vkr's codes: 1 BC1, 2 BC2, 3 BC3. h2nx: this
                                 * passed 1/3/5, so DXT3 went up as BC3 (its alpha
                                 * garbled: lines across the Chief's visor) and DXT5
                                 * found no format and was decoded on the CPU */
                                t->color == 0x0C ? 1 : t->color == 0x0E ? 2 : 3);
        if (vt)
            return vt;
    }
    if (cube) {
        /* the six faces stacked (+X -X +Y -Y +Z -Z), cube_face_bytes apart */
        size_t face = cube_face_bytes(t);
        uint32_t *px = scratch((size_t)t->width * t->height * 6), f;
        if (!px)
            return NULL;
        RPZ_BEGIN(rpz_d);
        for (f = 0; f < 6; f++) {
            Nv2aTexture ft = *t;
            ft.offset = t->offset + (uint32_t)(face * f);
            if (!nv2a_backend_decode_texture(&ft, px + (size_t)f * t->width * t->height)) {
                RPZ_END(RPZ_TEX_DECODE, rpz_d);
                goto bad;
            }
        }
        RPZ_END(RPZ_TEX_DECODE, rpz_d);
        /* h2nx: a real cube image with mips (vkr_tex_create_cube; the
         * stacked 2D texture drew lines and specks in reflections).
         * RECOMP_VKR_CUBE=0: stacked as before. */
        {
            static int real = -1;
            if (real < 0) {
                const char *ev = getenv("RECOMP_VKR_CUBE");
                real = !(ev && *ev == '0');
            }
            if (real && t->width == t->height) {
                VkrTex *ct = vkr_tex_create_cube(s_vk, key, t->width, px);
                if (ct)
                    return ct;
            }
        }
        return vkr_tex_create_ex(s_vk, key, t->width, t->height * 6, px, 0);
    } else {
        uint32_t *px = scratch((size_t)t->width * t->height);
        if (!px)
            return NULL;
        RPZ_BEGIN(rpz_d);
        int ok = nv2a_backend_decode_texture(t, px);
        if (ok && is_signed_g8b8(t)) {  /* xbox.frag SBUMP: + 128, so they filter as numbers */
            size_t n = (size_t)t->width * t->height, i;
            for (i = 0; i < n; i++)
                px[i] ^= 0x80808080u;
        }
        RPZ_END(RPZ_TEX_DECODE, rpz_d);
        if (!ok)
            goto bad;
        return vkr_tex_create_ex(s_vk, key, t->width, t->height, px, t->levels > 1);
    }
bad:
    e->bad = 1;
    return NULL;
}

static void bind_stage(VkrDrawState *st, int k, const Nv2aTexture *t, int normalized, int cube)
{
    RPZ_BEGIN(rpz_t);
    /* h2nx: the stage's texture as in its last draw, checked earlier this
     * frame, with no texture made or freed and no other target drawn since:
     * the same image, without the look-ups (6% of the executor in
     * Metropolis' heaviest fight, console run 57). Only what texture_for
     * would have found in its table of this frame's textures; a target, the
     * frame or the glyph cache is looked up every time. H2VK_TEX_MEMO=0: off, 2: checked (test). */
    static struct { Nv2aTexture t; int cube; uint32_t flip, gen; VkrTex *vt; } memo[4];
    static int memo_on = -1;
    VkrTex *vt;
    if (memo_on < 0)
        memo_on = getenv("H2VK_TEX_MEMO") ? atoi(getenv("H2VK_TEX_MEMO")) : 1;
    if (memo_on && memo[k].vt && memo[k].flip == s_flips && memo[k].gen == vkr_tex_gen(s_vk)
        && memo[k].cube == cube && !memcmp(&memo[k].t, t, sizeof *t)) {
        vt = memo[k].vt;
        if (memo_on == 2) {             /* (test) look it up all the same */
            static uint32_t same, other;
            if (texture_for(t, cube) == vt) same++; else other++;
            if (((same + other) & 0xFFFF) == 0 || (vt != texture_for(t, cube) && other < 20))
                fprintf(stderr, "[H2VK] texture memo: %u right, %u wrong\n", same, other);
        }
    } else {
        vt = texture_for(t, cube);
        memo[k].vt = s_tf_seen ? vt : NULL;
        memo[k].t = *t;
        memo[k].cube = cube;
        memo[k].flip = s_flips;
        memo[k].gen = vkr_tex_gen(s_vk);
    }
    RPZ_END(RPZ_DRAW_TEX, rpz_t);
    uint32_t mag = (t->filter >> 24) & 0xF;     /* above it: the signed-component bits */
    if (!vt) {
        s_tex_fail++;
        /* drawn with the white texture instead: once per format, size and kind */
        static uint32_t seen[64];
        static int nseen;
        uint32_t id = t->color << 24 ^ t->width << 12 ^ t->height ^ (uint32_t)cube << 31, i;
        for (i = 0; i < (uint32_t)nseen && seen[i] != id; i++)
            ;
        if (i == (uint32_t)nseen && nseen < 64) {
            seen[nseen++] = id;
            fprintf(stderr, "[H2VK] texture %08X format 0x%02X %ux%u%s, %u levels: not made, drawn white\n",
                    t->offset, t->color, t->width, t->height, cube ? " cube" : "", t->levels);
        }
    }
    st->tex[k] = vt;
    {   /* H2VK_WHITE_CUBE=1 (test): every cube map stage samples white */
        static int on = -1;
        if (on < 0) on = getenv("H2VK_WHITE_CUBE") != NULL;
        if (on && cube) st->tex[k] = NULL;
    }
    st->addr_u[k] = t->addr_u ? t->addr_u : 1;
    st->addr_v[k] = t->addr_v ? t->addr_v : 1;
    /* h2nx: BORDER addressing reads SET_TEXTURE_BORDER_COLOR when the
     * format's BORDER_SOURCE is colour. Halo 2's character shadows (a
     * 128x128 target projected onto the floor and multiplied in) ask for
     * 0x00FFFFFF there: read as black, every floor triangle the shadow pass
     * covered went dark outside the shadow's square (seen in play, Cairo, 2026-12-08).
     * A border taken from the texture itself is not modelled: transparent
     * black as before. */
    st->border[k] = t->border_src ? t->border : 0;
    /* A texture of one level is filtered without anisotropy (2): an atlas, such
     * as Halo 2's lightmaps, a target or the screen's. Anisotropic filtering
     * reads along the texels a pixel covers, and across a wall's thinnest
     * triangles that is many rows of the lightmap, whose strips for them are
     * a texel or two high: the near-white between the strips came up as dots
     * on the wall (seen in play, Outskirts' beach, 2026-12-09). The game asks for no
     * anisotropy there. */
    st->linear[k] = mag == 1 ? 0 : t->levels > 1 || cube ? 1 : 2;
    st->u.tex_scale[k][0] = normalized ? 1.0f : 1.0f / (float)t->width;
    st->u.tex_scale[k][1] = normalized ? 1.0f : 1.0f / (float)t->height;
    st->u.tex_scale[k][2] = cube && vt ? ((vkr_tex_flags(vt) & VKR_TEX_CUBE) ? 2.0f : 1.0f) : 0.0f;
    st->u.tex_scale[k][3] = (float)t->height;
}

/* ---- draw state ---------------------------------------------------------- */

static void fill_state(VkrDrawState *st, const Nv2aRenderState *rs)
{
    int k;
    memset(st, 0, sizeof *st);
    {   /* h2nx: back-face culling (SET_CULL_FACE_ENABLE 0x308, SET_CULL_FACE
         * 0x39C: 0x404 front, 0x405 back, 0x408 both; SET_FRONT_FACE 0x3A0:
         * 0x900 CW, 0x901 CCW). H2VK_NO_CULL=1 draws both sides as before;
         * H2VK_CULL_FLIP=1 swaps the winding (bring-up). */
        static int off = -1, flip;
        if (off < 0) {
            off = getenv("H2VK_NO_CULL") != NULL;
            flip = getenv("H2VK_CULL_FLIP") != NULL;
        }
        if (!off && be_reg(0x0308)) {
            uint32_t f = be_reg(0x039C);
            st->cull = f == 0x404 ? 1 : f == 0x408 ? 3      /* VkCullModeFlags: front 1, back 2, both 3 */
                     : 2;
        }
        st->front_ccw = (be_reg(0x03A0) == 0x901) != (flip != 0);
    }
    st->depth_test = rs->depth_test_enable;
    st->depth_write = rs->depth_write;
    st->depth_func = rs->depth_func ? rs->depth_func : 0x207;
    /* Polygon offset (D3D's z-bias), which Halo 2's decals -- wall signs,
     * scorch marks -- use to stay in front of the surface they lie on. It was
     * not passed on: they fought the surface for depth and flickered as the
     * view moved (seen in play, Outskirts, 2026-12-07). The bias is in the guest
     * buffer's least steps (1/(zmax+1)); Vulkan's for a float depth near 1 is
     * 2^-24, hence the scale. RECOMP_VKR_ZBIAS=0 leaves it off. */
    st->zbias = 0;
    st->zbias_units = st->zbias_slope = 0.0f;
    {
        static int on = -1;
        if (on < 0) {
            const char *e = getenv("RECOMP_VKR_ZBIAS");
            on = !(e && e[0] == '0');
        }
        if (on && rs->depth_test_enable && be_reg(0x0338)) {   /* SET_POLY_OFFSET_FILL_ENABLE */
            uint32_t uf = be_reg(0x0384), ub = be_reg(0x0388);
            float fac, bias;
            memcpy(&fac, &uf, sizeof fac);
            memcpy(&bias, &ub, sizeof bias);
            if (isfinite(fac) && isfinite(bias) && (fac != 0.0f || bias != 0.0f)
                && fabsf(fac) < 1e4f && fabsf(bias) < 1e7f) {
                st->zbias = 1;
                st->zbias_slope = fac;
                st->zbias_units = bias * (16777216.0f / (zmax_of(rs) + 1.0f));
                if (decal_cycle_mode() == 2 && st->zbias_units < 0.0f)
                    st->zbias_units *= 0.125f;  /* vkr takes a bias toward the viewer 8 times */
                if (decal_cycle_mode() == 3)
                    st->zbias = 0;
                s_zbias_draws++;
                {   /* H2VK_ZBIAS_LOG=1 (bring-up): each new factor/bias/zmax once */
                    static int log = -1, n;
                    static float seen[64][3];
                    int k;
                    if (log < 0) log = getenv("H2VK_ZBIAS_LOG") != NULL;
                    if (log && n < 64) {
                        for (k = 0; k < n; k++)
                            if (seen[k][0] == fac && seen[k][1] == bias && seen[k][2] == zmax_of(rs))
                                break;
                        if (k == n) {
                            seen[n][0] = fac; seen[n][1] = bias; seen[n][2] = zmax_of(rs); n++;
                            fprintf(stderr, "[H2VK-ZBIAS] factor %g bias %g zmax %g depth func %X write %d"
                                    " cull %d flip %u\n", fac, bias, zmax_of(rs), st->depth_func,
                                    st->depth_write, st->cull, s_flips);
                        }
                    }
                }
            }
        }
    }
    {   /* H2VK_EQ_TOL=<units> (test): depth EQUAL passes that write no depth
         * pass within <units> x 8 float steps in front of the stored depth */
        static float tol = -1.0f;
        if (tol < 0.0f) {
            const char *e = getenv("H2VK_EQ_TOL");
            tol = e ? (float)atof(e) : 0.0f;
        }
        if (tol > 0.0f && st->depth_test && st->depth_func == 0x202 && !st->depth_write) {
            st->depth_func = 0x203;
            if (!st->zbias) {
                st->zbias = 1;
                st->zbias_slope = 0.0f;
                st->zbias_units = 0.0f;
            }
            st->zbias_units -= tol;
        }
    }
    st->blend_enable = rs->blend_enable;
    st->blend_src = rs->blend_src;
    st->blend_dst = rs->blend_dst;
    st->blend_eq = rs->blend_eq ? rs->blend_eq : 0x8006;
    st->blend_color[0] = unpack8(rs->blend_color, 16);
    st->blend_color[1] = unpack8(rs->blend_color, 8);
    st->blend_color[2] = unpack8(rs->blend_color, 0);
    st->blend_color[3] = unpack8(rs->blend_color, 24);
    st->write_mask = ((rs->color_mask >> 16) & 0xFF ? 1u : 0u) | ((rs->color_mask >> 8) & 0xFF ? 2u : 0u)
                   | (rs->color_mask & 0xFF ? 4u : 0u) | (rs->color_mask >> 24 ? 8u : 0u);
    {   /* H2VK_DECAL_BLINK=N (test): draws with polygon offset write no
         * colour for N flips, then draw for N -- frames N apart show where
         * the decals land (or that they draw nothing) */
        static int n = -1;
        if (n < 0) {
            const char *e = getenv("H2VK_DECAL_BLINK");
            n = e ? atoi(e) : 0;
        }
        if (n > 0 && be_reg(0x0338) && (s_flips / (uint32_t)n) % 2u)
            st->write_mask = 0;
    }
    st->alpha_func = rs->alpha_test_enable ? rs->alpha_func : 0;
    {   /* H2VK_NO_ATEST=1 (test): no alpha test anywhere */
        static int off = -1;
        if (off < 0) off = getenv("H2VK_NO_ATEST") != NULL;
        if (off) st->alpha_func = 0;
    }
    st->alpha_ref = rs->alpha_ref & 0xFF;
    st->stencil_test = rs->stencil_enable;
    st->stencil_func = rs->stencil_func;
    st->stencil_ref = rs->stencil_ref;
    st->stencil_read_mask = rs->stencil_func_mask;
    st->stencil_write_mask = rs->stencil_write_mask;
    st->stencil_fail = rs->stencil_fail;
    st->stencil_zfail = rs->stencil_zfail;
    st->stencil_zpass = rs->stencil_zpass;
    st->topology = VKR_TOPO_TRIANGLES;
    st->point_size = 1.0f;
    for (k = 0; k < 4; k++) {
        st->u.tex_scale[k][0] = st->u.tex_scale[k][1] = 1.0f;
        st->addr_u[k] = st->addr_v[k] = 3;
    }
}

static uint32_t *s_idx;
static uint32_t s_idx_n;

static const uint32_t *seq_indices(uint32_t n)
{
    if (n > s_idx_n) {
        uint32_t *p = realloc(s_idx, (size_t)n * 4), i;
        if (!p)
            return NULL;
        for (i = s_idx_n; i < n; i++)
            p[i] = i;
        s_idx = p;
        s_idx_n = n;
    }
    return s_idx;
}

static VkrVertex *s_vtx;
static uint32_t s_vtx_n;

static VkrVertex *vertices(uint32_t n)
{
    if (n > s_vtx_n) {
        VkrVertex *p = realloc(s_vtx, (size_t)n * sizeof *p);
        if (!p)
            return NULL;
        s_vtx = p;
        s_vtx_n = n;
    }
    return s_vtx;
}

static uint32_t s_frame_batches;        /* batches since the last flip */

/* H2VK_FRAME_LIMIT=<n> (bring-up): 1 once a frame's first n batches are drawn */
static int s_frame_batches_limit_hit(void)
{
    static long limit = -2;
    if (limit == -2)
        limit = getenv("H2VK_FRAME_LIMIT") ? atol(getenv("H2VK_FRAME_LIMIT")) : -1;
    return limit >= 0 && s_frame_batches++ >= (uint32_t)limit;
}

static void submit(const VkrVertex *v, uint32_t n, const VkrDrawState *st)
{
    const uint32_t *idx = seq_indices(n);
    if (!idx || !n || s_frame_batches_limit_hit())
        return;
    if (vkr_draw(s_vk, v, n, idx, n, st))
        s_draws++;
    else
        s_declined++;
}

/* ---- the back end -------------------------------------------------------- */

static void be_clear(const Nv2aSurface *s, const Nv2aRenderState *rs, uint32_t flags,
                     uint32_t argb, uint32_t zstencil)
{
    uint32_t r[4];
    {   /* H2VK_TRACE_VSH (bring-up): clears in the traced frames too */
        static int on = -1, from = -1;
        if (on < 0) {
            on = getenv("H2VK_TRACE_VSH") != NULL;
            from = getenv("H2VK_TRACE_FROM_FLIP") ? atoi(getenv("H2VK_TRACE_FROM_FLIP")) : 0;
        }
        if (on && s_flips >= (uint32_t)from && s_flips < (uint32_t)from + 3)
            fprintf(stderr, "[H2VK-V] f%u CLEAR surf %08X %ux%u+%u+%u flags %02X argb %08X zs %08X zeta %08X front %d\n",
                    s_flips, s->color_va, s->width, s->height, s->clip_x, s->clip_y, flags, argb, zstencil,
                    rs ? rs->zeta_va : 0, is_front(s->color_va));
    }
    if (!pick_target(s, rs))
        return;
    if (be_clear_rect(r) && r[2] > r[0] && r[3] > r[1]) {
        uint32_t sx = s->aa_sx ? s->aa_sx : 1, sy = s->aa_sy ? s->aa_sy : 1;
        vkr_set_scissor(s_vk, r[0] * sx, r[1] * sy, (r[2] - r[0]) * sx, (r[3] - r[1]) * sy);
    }
    {
        int color = (flags & 0xF0) != 0, depth = (flags & 0x1) != 0, stencil = (flags & 0x2) != 0;
        float d = (float)(zstencil >> 8) / 16777215.0f;
        if (color && (flags & 0xF0) != 0xF0) {
            /* Some colour channels only (NV097_CLEAR_SURFACE: R 0x10, G 0x20,
             * B 0x40, A 0x80). A Vulkan clear writes every channel, so this is
             * a rectangle of the clear colour drawn with that write mask, no
             * depth or stencil. Halo 2 clears the frame's alpha (its glow mask,
             * flags 0x80) after drawing the scene and before the glow pass: as
             * a whole clear it blacked the frame wherever the glow pass's
             * rectangle reached -- black cutscenes, and in play the screen
             * going dark facing glowing weapons, the glows alone left. */
            VkrDrawState st;
            VkrVertex q[6];
            static const float corner[6][2] = { {0,0},{1,0},{1,1},{0,0},{1,1},{0,1} };
            uint32_t w = s->clip_x + s->width, h = s->clip_y + s->height;
            int i;
            memset(&st, 0, sizeof st);
            memset(q, 0, sizeof q);
            st.write_mask = (flags & 0x10 ? 1u : 0u) | (flags & 0x20 ? 2u : 0u)
                          | (flags & 0x40 ? 4u : 0u) | (flags & 0x80 ? 8u : 0u);
            st.depth_func = 0x207;                  /* no depth test, no depth write */
            for (i = 0; i < 6; i++) {
                q[i].pos[0] = corner[i][0] * (float)w; q[i].pos[1] = corner[i][1] * (float)h;
                q[i].pos[3] = 1.0f;
                q[i].d0[0] = unpack8(argb, 16); q[i].d0[1] = unpack8(argb, 8);
                q[i].d0[2] = unpack8(argb, 0);  q[i].d0[3] = unpack8(argb, 24);
                q[i].fog[0] = 1.0f;
            }
            vkr_draw(s_vk, q, 6, seq_indices(6), 6, &st);   /* depth test and write off */
            if (depth || stencil)
                vkr_clear_ds(s_vk, depth, d, stencil, zstencil & 0xFF);
        } else if (color) {
            float rgba[4] = { unpack8(argb, 16), unpack8(argb, 8), unpack8(argb, 0), unpack8(argb, 24) };
            vkr_clear(s_vk, rgba, depth, d);
            if (stencil)
                vkr_clear_ds(s_vk, 0, d, 1, zstencil & 0xFF);
        } else if (depth || stencil) {
            vkr_clear_ds(s_vk, depth, d, stencil, zstencil & 0xFF);
        }
    }
    vkr_set_scissor(s_vk, s->clip_x, s->clip_y, s->width, s->height);
}

/* Screen-space batches: stage 0 times the diffuse colour. */
static void be_draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    VkrDrawState st;
    VkrVertex *v;
    uint32_t i;
    if (!b->count || !pick_target(s, b->state) || !(v = vertices(b->count)))
        return;
    fill_state(&st, b->state);
    if (getenv("H2VK_TRACE")) {         /* bring-up: screen-space batches too */
        static int left = 400;
        if (left-- > 0)
            fprintf(stderr, "[H2VK-T2] surf %08X %ux%u pitch %u bpp %u | n %u | tex %08X fmt %02X %ux%u pitch %u | blend %u %X/%X\n",
                    s->color_va, s->width, s->height, s->pitch, s->bytes_per_pixel, b->count,
                    b->texture ? b->texture->offset : 0, b->texture ? b->texture->color : 0,
                    b->texture ? b->texture->width : 0, b->texture ? b->texture->height : 0,
                    b->texture ? b->texture->pitch : 0, b->state->blend_enable, b->state->blend_src,
                    b->state->blend_dst);
    }
    if (b->texture) {
        bind_stage(&st, 0, b->texture, 0, 0);
        st.u.stage_program = 1;
    }
    for (i = 0; i < b->count; i++) {
        const Nv2aVertex *in = &b->vertices[i];
        VkrVertex *o = &v[i];
        memset(o, 0, sizeof *o);
        o->pos[0] = in->x; o->pos[1] = in->y; o->pos[2] = in->z;
        o->pos[3] = in->rhw > 0.0f ? 1.0f / in->rhw : 1.0f;
        o->d0[0] = unpack8(in->diffuse, 16); o->d0[1] = unpack8(in->diffuse, 8);
        o->d0[2] = unpack8(in->diffuse, 0); o->d0[3] = unpack8(in->diffuse, 24);
        o->fog[0] = 1.0f;
        o->tex[0][0] = in->u; o->tex[0][1] = in->v; o->tex[0][3] = 1.0f;
    }
    h2nx_wide_vertices(&st, s, b->state, b->texture, v, b->count);
    submit(v, b->count, &st);
}

/* Transformed batches: the four stages, the combiners and the fog factor the
 * executor's fog unit produced (xbox.vert's pass-through mode, fog_param[2] < 0). */
/* What transformed batches and vertex-program batches share: the target, the
 * render state, the combiners, the fog colour and the texture stages. 0: skip
 * the batch. */
static int xstate(VkrDrawState *st, const Nv2aSurface *s, const Nv2aXBatch *b)
{
    VkrUniforms *u = &st->u;
    uint32_t i;
    int k;
    (void)i;
    /* Only stages the shader stage program samples count: a texture left
     * bound on an unused stage is not read. Halo 2's loading screen ends
     * each frame with a draw that binds the depth buffer's address (there a
     * colour image of its own, for the ring's trails) on all four stages;
     * every later draw samples stage 0 only, and was skipped for the stale
     * binding -- the whole loading screen came out black (2026-12-06). */
    {
        uint32_t prog = b->rc ? b->rc->stage_program : (b->tex_valid[0] ? 1u : 0u);
        for (k = 0; k < 4; k++)
            if (b->tex_valid[k] && ((prog >> (k * 5)) & 0x1Fu) && is_zeta(b->tex[k].offset)) {
                /* Depth read as colour (Halo 2's fog pass): not on the GPU yet. Its
                 * guest memory holds no depth, and the pass painted the frame black. */
                if (s_depth_as_colour++ == 0)
                    fprintf(stderr, "[H2VK] batch reads depth buffer %08X as colour: skipped (not implemented yet)\n",
                            b->tex[k].offset);
                {   /* each depth buffer sampled, once: which, its format and size, and into what */
                    static uint32_t seen[16];
                    static int nseen;
                    int q;
                    for (q = 0; q < nseen && seen[q] != b->tex[k].offset; q++)
                        ;
                    if (q == nseen && nseen < 16) {
                        seen[nseen++] = b->tex[k].offset;
                        fprintf(stderr, "[H2VK] depth %08X sampled on stage %d (mode %u) fmt %02X %ux%u filter %08X, drawn into %08X %ux%u, flip %u\n",
                                b->tex[k].offset, k, (prog >> (k * 5)) & 0x1Fu, b->tex[k].color, b->tex[k].width,
                                b->tex[k].height, b->tex[k].filter, s->color_va, s->width, s->height, s_flips);
                    }
                }
                s_xstate_why = 1;
                return 0;
            }
    }
    {   /* H2VK_SKIP_SRC=<hex GL blend factor> (bring-up experiment): skip blended
         * batches with that source factor */
        static long skip = -2;
        if (skip == -2)
            skip = getenv("H2VK_SKIP_SRC") ? strtol(getenv("H2VK_SKIP_SRC"), NULL, 16) : -1;
        if (skip >= 0 && b->state->blend_enable && b->state->blend_src == (uint32_t)skip) {
            s_xstate_why = 2;
            return 0;
        }
    }
    {   /* H2VK_FIRST_ONLY=<hex surface> (bring-up): only a frame's first batch into
         * that surface, and nothing into the others it feeds (glow chain) */
        static long only = -2;
        static uint32_t seen_flip = 0xFFFFFFFFu, n;
        if (only == -2)
            only = getenv("H2VK_FIRST_ONLY") ? strtol(getenv("H2VK_FIRST_ONLY"), NULL, 16) : -1;
        if (only >= 0) {
            if (seen_flip != s_flips) { seen_flip = s_flips; n = 0; }
            if (s->color_va == (uint32_t)only && n++ > 0)
                return 0;
            if (n > 0 && s->color_va != (uint32_t)only && s->width <= 160)
                return 0;
        }
    }
    s_xstate_why = 4;
    if (!pick_target(s, b->state))
        return 0;
    s_xstate_why = 0;
    if (b->state->color_mask && s->color_va != b->state->zeta_va)
        drop_zeta(s->color_va);
    fill_state(st, b->state);
    {   /* SET_CONTROL0 bit 16, Z_PERSPECTIVE_ENABLE: the title's w-buffer. Depth
         * is then the interpolated w in depth units (xbox.frag W_DEPTH), as on
         * the NV2A, in xemu and in upstream's d3d11_backend.c. Halo 2 asks for
         * it (D3DRS_ZENABLE = D3DZB_USEW, CONTROL0 0x00110001); its programs then
         * leave screen z within 0.05% of the far end for everything.
         * On by default since Johnson and the Chief came out see-through in a
         * shot of Cairo's opening (2026-12-08): the cinematic's depth of
         * field marks its sharp layer's pixels with a w-buffered full-screen
         * quad at the focal depth (depth GREATER, alpha writes only), which
         * in z passed nowhere, so the layer went over the blurred scene with
         * its textures' alpha. RECOMP_GPU_WBUFFER=0 keeps z. */
        static int wbuf = -1, zclip = -1;
        int guest_w = (be_reg(0x0290) & (1u << 16)) != 0;
        if (wbuf < 0) {
            const char *e = getenv("RECOMP_GPU_WBUFFER");
            wbuf = !(e && e[0] == '0');
            e = getenv("RECOMP_GPU_ZCLIP");
            zclip = !(e && e[0] == '0');
        }
        st->w_buffer = wbuf && guest_w;
        if (st->w_buffer)
            s_wbuf_draws++;
        {   /* the near clip as set, whatever ZMIN_MAX_CONTROL says: Halo 2's first-person
             * objects have 0.15 of the others' (vkr.c near_draw) */
            uint32_t u = be_reg(0x0394);
            float f;
            memcpy(&f, &u, sizeof f);
            st->wclip_min = isfinite(f) ? f : 0.0f;
        }
        /* SET_CLIP_MIN/MAX (0x0394/0x0398) as clip planes when
         * SET_ZMIN_MAX_CONTROL's ZCLAMP_EN (0x1D78 bits 4-7) is CULL: in w
         * when the title w-buffers, in screen z otherwise, as on the NV2A,
         * in xemu and in upstream's d3d11_backend.c (zclip_info). The same
         * cinematic draws its far scene with the minimum at the focal depth
         * and its sharp layer with the maximum there; without the clip the
         * sharp layer held the whole room. CLAMP leaves geometry as before
         * (Halo 2's sky lies beyond the far plane). RECOMP_GPU_ZCLIP=0: off.
         * A draw over depths written before (EQUAL, no writes) is clipped even
         * under CLAMP: the NV2A culls pixel by pixel, but a clip plane makes
         * new triangles, whose depths differ in the last bits from the whole
         * one's. Halo 2's character shadows go over the floor under CLAMP; the
         * floor, drawn under CULL, was clipped at the near plane around the
         * player's feet, and the shadow there came out in flickering lines or
         * not at all (seen in play, 2026-12-10). It can only draw where the floor did,
         * so the planes take nothing from it. */
        st->clip_mode = 0;
        st->clip_min = st->clip_max = 0.0f;
        int over = b->state->depth_test_enable && b->state->depth_func == 0x202 && !b->state->depth_write;
        int clamp = ((be_reg(0x1D78) >> 4) & 0xFu) != 0;
        /* Under CLAMP the near plane cuts nothing either: what lies before it
         * is drawn at the near depth. Halo 2 draws each character into its
         * shadow that way, with the plane through the body's middle; cut
         * there, the shadow was the far half's: feet, shins, bits of the arms
         * (seen in play, 2026-12-10). */
        st->near_open = zclip && clamp && !over;
        if (zclip && (over || !clamp)) {
            uint32_t umin = be_reg(0x0394), umax = be_reg(0x0398);
            float fmin, fmax;
            memcpy(&fmin, &umin, sizeof fmin);
            memcpy(&fmax, &umax, sizeof fmax);
            if (isfinite(fmin) && isfinite(fmax) && fmax > fmin) {
                st->clip_mode = guest_w ? 1 : 2;
                st->clip_min = fmin;
                st->clip_max = fmax;
            }
        }
    }
    if (b->alpha_func) {
        st->alpha_func = b->state->alpha_test_enable ? b->alpha_func : 0;
        st->alpha_ref = b->alpha_ref & 0xFF;
    }
    if (b->rc) {
        memcpy(u->color_icw, b->rc->color_icw, sizeof u->color_icw);
        memcpy(u->alpha_icw, b->rc->alpha_icw, sizeof u->alpha_icw);
        memcpy(u->color_ocw, b->rc->color_ocw, sizeof u->color_ocw);
        memcpy(u->alpha_ocw, b->rc->alpha_ocw, sizeof u->alpha_ocw);
        memcpy(u->factor0, b->rc->factor0, sizeof u->factor0);
        memcpy(u->factor1, b->rc->factor1, sizeof u->factor1);
        u->final0 = b->rc->final0; u->final1 = b->rc->final1;
        u->final_c0 = b->rc->final_c0; u->final_c1 = b->rc->final_c1;
        u->control = b->rc->control;
        u->stage_program = b->rc->stage_program;
        u->rc_seen = 1;
        /* the indirect stages (xbox.frag stage_fetch): which stage each
         * reads and how, and the bump-environment matrices */
        u->other_input = b->rc->other_input;
        /* h2nx: SET_TEXTURE_CONTROL0 bit 2, ALPHA_KILL_ENABLE, per stage
         * with a texture: xbox.frag drops a pixel whose texel there has
         * alpha 0 (the shield meter's backing was a grey box without it) */
        u->alpha_kill = 0;
        {
            static int on = -1;         /* RECOMP_VKR_ALPHAKILL=0: off (an A/B knob) */
            if (on < 0) {
                const char *e = getenv("RECOMP_VKR_ALPHAKILL");
                on = !(e && *e == '0');
            }
            for (k = 0; on && !(decal_cycle_mode() == 1 && be_reg(0x0338)) && k < 4; k++)
                if (b->tex_valid[k] && (be_reg(0x1B0C + (uint32_t)k * 0x40u) & (1u << 2)))
                    u->alpha_kill |= 1u << k;
        }
        for (k = 1; k < 4; k++) {
            uint32_t mode = (u->stage_program >> (k * 5)) & 0x1F;
            if (mode == 6 || mode == 7) {
                memcpy(u->bump_mat[k], b->rc->bump_mat[k], sizeof u->bump_mat[k]);
                u->bump_so[k][0] = b->rc->bump_scale[k];
                u->bump_so[k][1] = b->rc->bump_offset[k];
                {   /* the stage it takes the displacement from (xbox.frag input_of) */
                    uint32_t in = k <= 1 ? 0 : (u->other_input >> (k == 2 ? 16 : 20)) & 15u;
                    if (in < 3 && b->tex_valid[in] && is_signed_g8b8(&b->tex[in]))
                        st->sbump = 1;
                }
            }
        }
    } else {
        u->stage_program = b->tex_valid[0] ? 1 : 0;
    }
    u->fog_color[0] = b->fogc[0]; u->fog_color[1] = b->fogc[1];
    u->fog_color[2] = b->fogc[2]; u->fog_color[3] = 1.0f;
    for (k = 0; k < 4; k++) {
        uint32_t mode = (u->stage_program >> (k * 5)) & 0x1F;
        if (b->tex_valid[k] && mode && mode != 4)
            bind_stage(st, k, &b->tex[k], b->tex_normalized[k], b->tex_cube[k]);
    }
    /* A combiner that picks by a threshold (the mux on spare0's alpha) reads a mask, not a picture: Halo 2's
     * ammunition rounds are one 98x20 texture whose values say which round a texel belongs to, drawn 1:1.
     * Above the game's own resolution the filter made values between a round's and its neighbour's, and the
     * spent rounds came out as broken outlines (seen in play at 1080 lines, 2026-12-12). Such a draw's textures
     * addressed in texels are read unfiltered, as at 640x480. H2VK_MUX_POINT=0: filtered (test). */
    if (b->rc) {
        static int on = -1;
        int j, n = (int)(b->rc->control & 0xF), mux = 0;
        if (on < 0)
            on = !(getenv("H2VK_MUX_POINT") && getenv("H2VK_MUX_POINT")[0] == '0');
        for (j = 0; j < n && j < 8; j++)
            mux |= ((b->rc->color_ocw[j] | b->rc->alpha_ocw[j]) & 0x4000u) != 0;
        if (on && mux)
            for (k = 0; k < 4; k++)
                if (b->tex_valid[k] && !b->tex_normalized[k] && !b->tex_cube[k])
                    st->linear[k] = 0;
    }
    return 1;
}

static void be_xdraw(const Nv2aSurface *s, const Nv2aXBatch *b)
{
    VkrDrawState st;
    VkrUniforms *u = &st.u;
    VkrVertex *v;
    uint32_t i;
    int k;
    if (!b->count || !xstate(&st, s, b) || !(v = vertices(b->count)))
        return;
    u->fog_enable = !no_fog();
    u->fog_param[2] = -1.0f;            /* h2nx: the factor is already computed */
    {   /* H2VK_TRACE=<n>: the first n transformed batches, one line each (bring-up) */
        static int left = -1, skip = -1;
        if (left < 0) {
            left = getenv("H2VK_TRACE") ? atoi(getenv("H2VK_TRACE")) : 0;
            skip = getenv("H2VK_TRACE_FROM_FLIP") ? atoi(getenv("H2VK_TRACE_FROM_FLIP")) : 0;
        }
        if (left > 0 && s_flips >= (uint32_t)skip) {
            float zlo = 1e30f, zhi = -1e30f, wlo = 1e30f, whi = -1e30f;
            float xlo = 1e30f, xhi = -1e30f, ylo = 1e30f, yhi = -1e30f;
            left--;
            for (i = 0; i < b->count; i++) {
                const Nv2aXVertex *in = &b->vertices[i];
                if (in->z < zlo) zlo = in->z;
                if (in->z > zhi) zhi = in->z;
                if (in->rhw < wlo) wlo = in->rhw;
                if (in->rhw > whi) whi = in->rhw;
                if (in->x < xlo) xlo = in->x;
                if (in->x > xhi) xhi = in->x;
                if (in->y < ylo) ylo = in->y;
                if (in->y > yhi) yhi = in->y;
            }
            fprintf(stderr, "[H2VK-T] box x %.0f..%.0f y %.0f..%.0f\n", xlo, xhi, ylo, yhi);
            fprintf(stderr, "[H2VK-T] surf %08X %ux%u+%u+%u aa %ux%u | n %u z %.4g..%.4g rhw %.4g..%.4g | "
                            "depth test %u func %X write %u clip %.6g..%.6g zeta %08X | stages %05X rc %d tex %d%d%d%d "
                            "blend %u %X/%X mask %08X alpha %u/%X\n",
                    s->color_va, s->width, s->height, s->clip_x, s->clip_y, s->aa_sx, s->aa_sy, b->count,
                    zlo, zhi, wlo, whi, b->state->depth_test_enable, b->state->depth_func,
                    b->state->depth_write, b->state->depth_min, b->state->depth_max, b->state->zeta_va,
                    u->stage_program, b->rc != NULL, b->tex_valid[0], b->tex_valid[1], b->tex_valid[2],
                    b->tex_valid[3], b->state->blend_enable, b->state->blend_src, b->state->blend_dst,
                    b->state->color_mask, b->state->alpha_test_enable, b->state->alpha_func);
            if (getenv("H2VK_TRACE_VERTS") && b->count <= 12) {
                uint32_t vi;
                for (vi = 0; vi < b->count; vi++)
                    fprintf(stderr, "[H2VK-T]   v%u %.2f %.2f | tc0 %.4g %.4g %.4g | tc1 %.4g %.4g | tc2 %.4g %.4g | tc3 %.4g %.4g\n",
                            vi, b->vertices[vi].x, b->vertices[vi].y, b->vertices[vi].tc[0][0], b->vertices[vi].tc[0][1],
                            b->vertices[vi].tc[0][3], b->vertices[vi].tc[1][0], b->vertices[vi].tc[1][1],
                            b->vertices[vi].tc[2][0], b->vertices[vi].tc[2][1], b->vertices[vi].tc[3][0],
                            b->vertices[vi].tc[3][1]);
            }
            fprintf(stderr, "[H2VK-T]   v0 x %.2f y %.2f rhw %.4g | tc0 %.4g %.4g %.4g %.4g | tc1 %.4g %.4g %.4g %.4g\n",
                    b->vertices[0].x, b->vertices[0].y, b->vertices[0].rhw,
                    b->vertices[0].tc[0][0], b->vertices[0].tc[0][1], b->vertices[0].tc[0][2], b->vertices[0].tc[0][3],
                    b->vertices[0].tc[1][0], b->vertices[0].tc[1][1], b->vertices[0].tc[1][2], b->vertices[0].tc[1][3]);
            if (b->rc && getenv("H2VK_TRACE_RC")) {
                int j;
                fprintf(stderr, "[H2VK-T]   rc control %08X final %08X %08X fc %08X %08X\n", b->rc->control,
                        b->rc->final0, b->rc->final1, b->rc->final_c0, b->rc->final_c1);
                for (j = 0; j < (int)(b->rc->control & 0xF) && j < 8; j++)
                    fprintf(stderr, "[H2VK-T]   rc %d: c_icw %08X c_ocw %08X a_icw %08X a_ocw %08X f0 %08X f1 %08X\n", j,
                            b->rc->color_icw[j], b->rc->color_ocw[j], b->rc->alpha_icw[j], b->rc->alpha_ocw[j],
                            b->rc->factor0[j], b->rc->factor1[j]);
            }
            for (k = 0; k < 4; k++)
                if (b->tex_valid[k])
                    fprintf(stderr, "[H2VK-T]   stage %d: tex %08X fmt %02X %ux%u pitch %u norm %u cube %u%s\n", k,
                            b->tex[k].offset, b->tex[k].color, b->tex[k].width, b->tex[k].height,
                            b->tex[k].pitch, b->tex_normalized[k], b->tex_cube[k],
                            vkr_offscreen_size(s_vk, b->tex[k].offset, &i, &i) ? " (GPU target)" : "");
        }
    }
    for (i = 0; i < b->count; i++) {
        const Nv2aXVertex *in = &b->vertices[i];
        VkrVertex *o = &v[i];
        o->pos[0] = in->x; o->pos[1] = in->y; o->pos[2] = in->z;
        o->pos[3] = in->rhw != 0.0f ? 1.0f / in->rhw : 1.0f;
        memcpy(o->d0, in->d0, sizeof o->d0);
        memcpy(o->d1, in->d1, sizeof o->d1);
        o->fog[0] = in->fog; o->fog[1] = o->fog[2] = o->fog[3] = 0.0f;
        memcpy(o->tex, in->tc, sizeof o->tex);
    }
    h2nx_wide_vertices(&st, s, b->state, b->tex_valid[0] ? &b->tex[0] : NULL, v, b->count);
    submit(v, b->count, &st);
}

/* ---- vertex programs on the GPU (draw_vsh) ----------------------------------
 * The program goes to the core's interpreter shader (xbox_vsh.vert) in the
 * decoded form SSX3NX's toolkit exports (nv2a_vsh_export: ctl, output address,
 * three source words a slot), decoded here from the raw instruction words the
 * same way (nv2a_vsh_interp.c's nv2a_vsh_prepare). This toolkit packs a
 * vertex's inputs by ascending v register (Nv2aXVsBatch.input_mask), so an
 * input's slot is its rank in the mask. */
#define H2_VSH_SLOTS 136

static uint32_t s_vprog[H2_VSH_SLOTS][8];

static uint32_t vsh_decode(const Nv2aXVsBatch *b, uint32_t *hash)
{
    uint32_t t, h = 2166136261u, k;
    for (t = 0; t < b->ninstr; t++) {
        const uint32_t *ins = b->program[t];
        uint32_t *o = s_vprog[t];
        int w;
        uint32_t mac = nv2a_vsh_field(ins, 1, 21, 4), ilu = nv2a_vsh_field(ins, 1, 25, 3);
        uint32_t mac_mask = nv2a_vsh_field(ins, 3, 24, 4), ilu_mask = nv2a_vsh_field(ins, 3, 16, 4);
        uint32_t tdst = nv2a_vsh_field(ins, 3, 20, 4), omask = nv2a_vsh_field(ins, 3, 12, 4);
        uint32_t oaddr = nv2a_vsh_field(ins, 3, 3, 8), from_ilu = nv2a_vsh_field(ins, 3, 2, 1);
        uint32_t to_out = nv2a_vsh_field(ins, 3, 11, 1), final = nv2a_vsh_field(ins, 3, 0, 1);
        o[0] = mac | ilu << 4 | mac_mask << 8 | ilu_mask << 12 | tdst << 16 | omask << 20
             | from_ilu << 24 | to_out << 25 | final << 26;
        o[1] = oaddr;
        for (w = 0; w < 3; w++) {
            uint32_t neg, swz, mux, reg, in = nv2a_vsh_field(ins, 1, 9, 4), slot = 0;
            if (w == 0) {
                neg = nv2a_vsh_field(ins, 1, 8, 1); swz = nv2a_vsh_field(ins, 1, 0, 8);
                mux = nv2a_vsh_field(ins, 2, 26, 2); reg = nv2a_vsh_field(ins, 2, 28, 4);
            } else if (w == 1) {
                neg = nv2a_vsh_field(ins, 2, 25, 1); swz = nv2a_vsh_field(ins, 2, 17, 8);
                mux = nv2a_vsh_field(ins, 2, 11, 2); reg = nv2a_vsh_field(ins, 2, 13, 4);
            } else {
                neg = nv2a_vsh_field(ins, 2, 10, 1); swz = nv2a_vsh_field(ins, 2, 2, 8);
                mux = nv2a_vsh_field(ins, 3, 28, 2);
                reg = (nv2a_vsh_field(ins, 2, 0, 2) << 2) | nv2a_vsh_field(ins, 3, 30, 2);
            }
            if (reg > 12)
                reg = 0;
            if (mux == 2)
                slot = (uint32_t)__builtin_popcount(b->input_mask & ((1u << in) - 1u));
            o[2 + w] = mux | reg << 2 | slot << 6 | neg << 10 | nv2a_vsh_field(ins, 3, 1, 1) << 11
                     | ((swz >> 6) & 3) << 12 | ((swz >> 4) & 3) << 14 | ((swz >> 2) & 3) << 16
                     | (swz & 3) << 18 | nv2a_vsh_field(ins, 1, 13, 8) << 20;
        }
        o[5] = o[6] = o[7] = 0;
        for (k = 0; k < 5; k++)
            h = (h ^ o[k]) * 16777619u;
        if (final)
            break;
    }
    *hash = h;
    return t < b->ninstr ? t + 1 : b->ninstr;
}

/* vsh_decode's result for programs seen before. It depends only on the
 * program's words and the input mask, so a hit (the words compared in full)
 * hands back the same rows and hash. Decoding field by field for every draw
 * was most of be_draw_vsh's time (desktop profile, Cairo, 2026-12-07); a
 * level draws with a few dozen programs. 64 entries, by a hash of a few
 * words; RECOMP_VSH_MEMO=0 decodes every time. */
#define VPROG_MEMO 64
struct VprogMemo {
    uint32_t ninstr, mask, n, hash, valid;
    uint32_t prog[H2_VSH_SLOTS][4];
    uint32_t out[H2_VSH_SLOTS][8];
};
static struct VprogMemo *s_vmemo;
static uint32_t s_vmemo_hits, s_vmemo_misses;

uint32_t nv2a_vsh_program_revision(void);   /* toolkit: changes with any program word */
static uint32_t vsh_export_memo(const Nv2aXVsBatch *b, uint32_t *hash, const uint32_t *w, uint32_t ni);
static uint32_t s_vprog_same;   /* batches whose program was the last one's (vsh_export) */

static uint32_t vsh_export(const Nv2aXVsBatch *b, uint32_t *hash)
{
    /* h2nx: the program unchanged since the last batch (same revision,
     * same inputs): s_vprog still holds its decoded form -- no hash of its
     * words and no comparison with the memo's copy, as for every draw before */
    static uint32_t last_rev, last_mask, last_n, last_hash, last_ni;
    static int last_ok;
    const uint32_t *w = &b->program[0][0], ni = b->ninstr;
    uint32_t n, rev = be_prog_rev();

    if (last_ok && rev == last_rev && b->input_mask == last_mask && ni == last_ni) {
        *hash = last_hash;
        s_vprog_same++;
        return last_n;
    }
    n = vsh_export_memo(b, hash, w, ni);
    last_ok = 1; last_rev = rev; last_mask = b->input_mask; last_ni = ni;
    last_n = n; last_hash = *hash;
    return n;
}

static uint32_t vsh_export_memo(const Nv2aXVsBatch *b, uint32_t *hash, const uint32_t *w, uint32_t ni)
{
    static int on = -1;
    struct VprogMemo *e;
    uint32_t k, n;

    if (on < 0) {
        const char *v = getenv("RECOMP_VSH_MEMO");
        on = !(v && *v == '0');
        if (on)
            s_vmemo = (struct VprogMemo *)calloc(VPROG_MEMO, sizeof *s_vmemo);
    }
    if (!s_vmemo || !ni || ni > H2_VSH_SLOTS)
        return vsh_decode(b, hash);
    k = (uint32_t)mix64(mix64(((uint64_t)w[0] << 32 | w[1]) ^ ((uint64_t)ni << 40 | b->input_mask),
                              (uint64_t)w[2] << 32 | w[3]),
                        (uint64_t)w[(ni - 1) * 4 + 1] << 32 | w[(ni - 1) * 4 + 2]);
    e = &s_vmemo[k & (VPROG_MEMO - 1)];
    if (e->valid && e->ninstr == ni && e->mask == b->input_mask && !memcmp(e->prog, w, (size_t)ni * 16)) {
        memcpy(s_vprog, e->out, (size_t)e->n * sizeof s_vprog[0]);
        *hash = e->hash;
        s_vmemo_hits++;
        return e->n;
    }
    n = vsh_decode(b, hash);
    e->valid = 1; e->ninstr = ni; e->mask = b->input_mask; e->n = n; e->hash = *hash;
    memcpy(e->prog, w, (size_t)ni * 16);
    memcpy(e->out, s_vprog, (size_t)n * sizeof s_vprog[0]);
    s_vmemo_misses++;
    return n;
}

/* ---- the raw vertex path ---------------------------------------------------
 * The toolkit hands a batch's vertex streams over as the title's own bytes
 * (Nv2aXVsBatch.streams/in) when the back end says it takes them
 * (vsh_raw_ok); xbox_vsh.vert reads and converts each input itself
 * (load_inputs), so the command thread no longer converts every attribute of
 * every vertex to floats (fetch_attr: 27% of that thread in The Armory on
 * the desktop). After SSX3NX's raw path. H2VK_NO_RAW=1 gathers as before. */
static int raw_ok(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("H2VK_NO_RAW") == NULL;
        fprintf(stderr, "[H2VK] raw vertex streams %s\n", on ? "on" : "off (H2VK_NO_RAW)");
    }
    return on;
}

static int be_vsh_raw_ok(void) { return s_vk && raw_ok(); }

static int draw_vsh_raw(const Nv2aXVsBatch *b, uint32_t n, uint32_t hash, const VkrDrawState *st)
{
    /* The toolkit's NV2A_XVS_* conversions as xbox_vsh.vert's input kinds */
    static const uint8_t kind_of[8] = {
        0,          /* GATHERED: not in a stream batch */
        3,          /* FLOAT: n floats */
        2,          /* COLOR: D3DCOLOR, B,G,R,A bytes */
        4,          /* UBYTE: n bytes / 255 */
        6,          /* SHORT: n shorts as they are */
        7,          /* CMP: packed 11:11:10 */
        0,          /* CONST: the current value, from the header */
        5,          /* SHORT_NORM: n shorts / 32767 */
    };
    const uint8_t *data[NV2A_XVS_MAX_STREAMS];
    uint32_t bytes[NV2A_XVS_MAX_STREAMS], at[NV2A_XVS_MAX_STREAMS], fmt[16], off[16];
    float imm[16][4];
    uint32_t sidx, k, pos = 0, keep = 0;

    if (b->nstreams > NV2A_XVS_MAX_STREAMS || b->ninputs > 16)
        return 0;
    for (sidx = 0; sidx < b->nstreams; sidx++) {
        data[sidx] = (const uint8_t *)b->streams[sidx].data;
        bytes[sidx] = b->streams[sidx].bytes;
        if (b->streams[sidx].guest && b->streams[sidx].stride)
            keep |= 1u << sidx;
        at[sidx] = pos;                              /* as vkr copies them: 4-byte aligned, in order */
        pos += (bytes[sidx] + 3u) & ~3u;
    }
    memset(fmt, 0, sizeof fmt);
    memset(off, 0, sizeof off);
    memset(imm, 0, sizeof imm);
    for (k = 0; k < b->ninputs; k++) {
        const Nv2aXVsInput *in = &b->in[k];
        uint32_t cv = in->conv >> 4, cnt = in->conv & 15u, kind;
        if (in->stream >= b->nstreams || cv > 7 || cv == 0)
            return 0;
        kind = kind_of[cv];
        if (cv == 6) {                               /* CONST: 4 floats, stride 0 */
            memcpy(imm[k], b->streams[in->stream].data, 16);
            fmt[k] = 0;
            continue;
        }
        fmt[k] = kind | (cnt & 7u) << 4 | b->streams[in->stream].stride << 8;
        off[k] = at[in->stream] + in->offset;
    }
    return vkr_draw_vsh_raw(s_vk, b->nstreams, data, bytes, keep, fmt, off, (const float (*)[4])imm, b->ninputs,
                            &s_vprog[0][0], n, hash, b->consts, b->consts_gen, b->indices, b->nindices, st);
}

/* Whether be_draw_vsh takes this batch, as far as it goes without the state
 * (nx_render_thread.c asks on the executor's thread). */
int h2nx_be_takes(const Nv2aXVsBatch *b)
{
    static int off = -1;
    if (off < 0)
        off = getenv("H2VK_CPU_VSH") != NULL;
    return !(off || (b->nstreams && !raw_ok()) || (!b->nstreams && !b->inputs) || !b->ninstr
             || b->ninstr > H2_VSH_SLOTS || b->ninputs > 16 || !b->nindices
             || b->aa[0] > 1.5f || b->aa[1] > 1.5f);
}

static int be_draw_vsh(const Nv2aSurface *s, const Nv2aXVsBatch *b)
{
    static int off = -1;
    VkrDrawState st;
    uint32_t n, hash;
    if (off < 0) {                      /* H2VK_CPU_VSH=1: vertex programs on the CPU again */
        off = getenv("H2VK_CPU_VSH") != NULL;
        fprintf(stderr, "[H2VK] vertex programs %s\n", off ? "on the CPU (H2VK_CPU_VSH)" : "on the GPU");
    }
    {   /* H2VK_TRACE_VSH (bring-up): why a program draw is not drawn here */
        static int on = -1, from;
        int why = off ? 1 : (b->nstreams && !raw_ok()) ? 2 : (!b->nstreams && !b->inputs) ? 3 : !b->ninstr || b->ninstr > H2_VSH_SLOTS ? 4
                : b->ninputs > 16 ? 5 : !b->nindices ? 6 : (b->aa[0] > 1.5f || b->aa[1] > 1.5f) ? 7 : 0;
        if (on < 0) {
            on = getenv("H2VK_TRACE_VSH") != NULL;
            from = getenv("H2VK_TRACE_FROM_FLIP") ? atoi(getenv("H2VK_TRACE_FROM_FLIP")) : 0;
        }
        if (why && on && s_flips >= (uint32_t)from && s_flips < (uint32_t)from + 3)
            fprintf(stderr, "[H2VK-V] f%u declined (reason %d: streams %u inputs %p ninstr %u nin %u nidx %u aa %.0fx%.0f) surf %08X\n",
                    s_flips, why, b->nstreams, (const void *)b->inputs, b->ninstr, b->ninputs, b->nindices,
                    b->aa[0], b->aa[1], s->color_va);
    }
    if (off || (b->nstreams && !raw_ok()) || (!b->nstreams && !b->inputs) || !b->ninstr
        || b->ninstr > H2_VSH_SLOTS || b->ninputs > 16
        || !b->nindices)
        return 0;
    if (b->aa[0] > 1.5f || b->aa[1] > 1.5f)
        return 0;                       /* anti-aliased surfaces: not scaled in the shader yet */
    RPZ_BEGIN(rpz_px);
    int xs_ok = xstate(&st, s, &b->xb);
    RPZ_END(RPZ_DRAW_PIXEL, rpz_px);
    if (!xs_ok) {
        static int on = -1, from;
        if (on < 0) {
            on = getenv("H2VK_TRACE_VSH") != NULL;
            from = getenv("H2VK_TRACE_FROM_FLIP") ? atoi(getenv("H2VK_TRACE_FROM_FLIP")) : 0;
        }
        if (on && s_flips >= (uint32_t)from && s_flips < (uint32_t)from + 3)
            fprintf(stderr, "[H2VK-V] f%u skipped by xstate (reason %d): surf %08X %ux%u+%u+%u bpp %u pitch %u tex0 %08X zmax %g\n",
                    s_flips, s_xstate_why, s->color_va, s->width, s->height, s->clip_x, s->clip_y, s->bytes_per_pixel,
                    s->pitch, b->xb.tex_valid[0] ? b->xb.tex[0].offset : 0, zmax_of(b->xb.state));
        return 1;                       /* skipped on purpose (see xstate) */
    }
    {
        RPZ_BEGIN(rpz_v);
        n = vsh_export(b, &hash);
        RPZ_END(RPZ_DRAW_VERTEX, rpz_v);
    }
    {   /* H2VK_SKIP_TEX=<hex va>[,...] (bring-up experiment): skip the draws whose
         * stage-0 texture is one of those */
        static uint32_t skipt[8];
        static int nskipt = -1;
        int i;
        if (nskipt < 0) {
            const char *e = getenv("H2VK_SKIP_TEX");
            nskipt = 0;
            while (e && *e && nskipt < 8) {
                char *end;
                skipt[nskipt++] = (uint32_t)strtoul(e, &end, 16);
                e = *end == ',' ? end + 1 : NULL;
            }
        }
        for (i = 0; i < nskipt; i++)
            if (b->xb.tex_valid[0] && b->xb.tex[0].offset == skipt[i])
                return 1;
    }
    {   /* H2VK_SKIP_PROG=<hex>[,<hex>...] (bring-up experiment): skip the draws of
         * those vertex programs */
        static uint32_t skip[8];
        static int nskip = -1;
        int i;
        if (nskip < 0) {
            const char *e = getenv("H2VK_SKIP_PROG");
            nskip = 0;
            while (e && *e && nskip < 8) {
                char *end;
                skip[nskip++] = (uint32_t)strtoul(e, &end, 16);
                e = *end == ',' ? end + 1 : NULL;
            }
        }
        for (i = 0; i < nskip; i++)
            if (skip[i] == hash)
                return 1;
    }
    {   /* H2VK_WHITE_TEX=<hex prog>:<hex stage mask>[,...] (bring-up experiment):
         * those stages of those programs' draws sample the white texture */
        static uint32_t prog[8], mask[8];
        static int n = -1;
        int i;
        if (n < 0) {
            const char *e = getenv("H2VK_WHITE_TEX");
            char *end;
            n = 0;
            while (e && *e && n < 8) {
                prog[n] = (uint32_t)strtoul(e, &end, 16);
                mask[n] = *end == ':' ? (uint32_t)strtoul(end + 1, &end, 16) : 0xF;
                n++;
                e = *end == ',' ? end + 1 : NULL;
            }
        }
        for (i = 0; i < n; i++)
            if (hash == prog[i]) {
                int k;
                for (k = 0; k < 4; k++)
                    if (mask[i] & (1u << k))
                        st.tex[k] = NULL;
            }
    }
    {   /* H2VK_TRACE_VSH=<n> (bring-up): the first n GPU-program draws from flip
         * H2VK_TRACE_FROM_FLIP, one line each */
        static int left = -1, from = -1;
        if (left < 0) {
            left = getenv("H2VK_TRACE_VSH") ? atoi(getenv("H2VK_TRACE_VSH")) : 0;
            from = getenv("H2VK_TRACE_FROM_FLIP") ? atoi(getenv("H2VK_TRACE_FROM_FLIP")) : 0;
        }
        if (left > 0 && s_flips >= (uint32_t)from) {
            const Nv2aRenderState *r = b->xb.state;
            left--;
            fprintf(stderr, "[H2VK-V] f%u surf %08X %ux%u+%u+%u aa %.0fx%.0f | prog %08X ins %u in %u idx %u | "
                            "depth %u/%X w%u %.6g..%.6g zeta %08X | stencil %u | blend %u %X/%X eq %X mask %08X "
                            "alpha %u/%X | stages %05X rc %d tex %08X %08X %08X %08X | fog %u wbuf %u\n",
                    s_flips, s->color_va, s->width, s->height, s->clip_x, s->clip_y, b->aa[0], b->aa[1],
                    hash, b->ninstr, b->ninputs, b->nindices,
                    r->depth_test_enable, r->depth_func, r->depth_write, r->depth_min, r->depth_max, r->zeta_va,
                    r->stencil_enable, r->blend_enable, r->blend_src, r->blend_dst, r->blend_eq, r->color_mask,
                    r->alpha_test_enable, r->alpha_func, st.u.stage_program, b->xb.rc != NULL,
                    b->xb.tex_valid[0] ? b->xb.tex[0].offset : 0, b->xb.tex_valid[1] ? b->xb.tex[1].offset : 0,
                    b->xb.tex_valid[2] ? b->xb.tex[2].offset : 0, b->xb.tex_valid[3] ? b->xb.tex[3].offset : 0,
                    b->fog_enable, (be_reg(0x0290) >> 16) & 1u);   /* SET_CONTROL0 Z_PERSPECTIVE */
            fprintf(stderr, "[H2VK-V]   stencil %u func %X ref %02X mask %02X wmask %02X ops fail %X zfail %X zpass %X\n",
                    r->stencil_enable, r->stencil_func, r->stencil_ref, r->stencil_func_mask,
                    r->stencil_write_mask, r->stencil_fail, r->stencil_zfail, r->stencil_zpass);
            {   /* the stages' textures: format, size, levels, pitch */
                int k;
                for (k = 0; k < 4; k++)
                    if (b->xb.tex_valid[k])
                        fprintf(stderr, "[H2VK-V]   tex%d %08X fmt %02X %ux%u lv %u pitch %u addr %u/%u border %u %08X filter %08X control %08X%s\n", k,
                                b->xb.tex[k].offset, b->xb.tex[k].color, b->xb.tex[k].width,
                                b->xb.tex[k].height, b->xb.tex[k].levels, b->xb.tex[k].pitch,
                                b->xb.tex[k].addr_u, b->xb.tex[k].addr_v, b->xb.tex[k].border_src,
                                b->xb.tex[k].border, b->xb.tex[k].filter, be_reg(0x1B0C + (uint32_t)k * 0x40u),
                                b->xb.tex_cube[k] ? " cube" : "");
            }
            if (b->xb.rc) {   /* the register combiners: the words as the title set them */
                const Nv2aCombiner *rc = b->xb.rc;
                int j;
                fprintf(stderr, "[H2VK-V]   rc control %08X final %08X %08X fc %08X %08X other %08X\n", rc->control,
                        rc->final0, rc->final1, rc->final_c0, rc->final_c1, rc->other_input);
                for (j = 0; j < (int)(rc->control & 0xF) && j < 8; j++)
                    fprintf(stderr, "[H2VK-V]   rc %d: c_icw %08X c_ocw %08X a_icw %08X a_ocw %08X f0 %08X f1 %08X\n", j,
                            rc->color_icw[j], rc->color_ocw[j], rc->alpha_icw[j], rc->alpha_ocw[j],
                            rc->factor0[j], rc->factor1[j]);
            }
        }
    }
    {   /* H2VK_DRAW_LIMIT=<n> with H2VK_LIMIT_FLIP=<f> (test): flip f draws only
         * its first n program draws (numbered as H2VK_TRACE_VSH lists them) --
         * with H2NX_SNAP_FLIP=f, a bisection to the draw that makes a pixel */
        static long lim = -2, lflip = -1;
        static uint32_t seen = 0xFFFFFFFFu, cnt;
        if (lim == -2) {
            lim = getenv("H2VK_DRAW_LIMIT") ? atol(getenv("H2VK_DRAW_LIMIT")) : -1;
            lflip = getenv("H2VK_LIMIT_FLIP") ? atol(getenv("H2VK_LIMIT_FLIP")) : -1;
        }
        if (lim >= 0 && (lflip < 0 || s_flips == (uint32_t)lflip)) {
            if (seen != s_flips) { seen = s_flips; cnt = 0; }
            if (++cnt > (uint32_t)lim)
                return 1;
        }
        {   /* H2VK_LIMIT_STEP=<s> with H2VK_LIMIT_FLIP=<f>: flip f+i draws its
             * first i*s program draws, i up to H2NX_SNAP_COUNT (a bisection in
             * one run: H2NX_SNAP_FLIP=f saves each of those frames) */
            static long step = -2, span = 0, base = 0;   /* H2VK_LIMIT_BASE: the first frame's limit */
            if (step == -2) {
                step = getenv("H2VK_LIMIT_STEP") ? atol(getenv("H2VK_LIMIT_STEP")) : -1;
                span = getenv("H2NX_SNAP_COUNT") ? atol(getenv("H2NX_SNAP_COUNT")) : 1;
                base = getenv("H2VK_LIMIT_BASE") ? atol(getenv("H2VK_LIMIT_BASE")) : 0;
            }
            if (step > 0 && lflip >= 0 && s_flips >= (uint32_t)lflip && s_flips < (uint32_t)(lflip + span)) {
                if (seen != s_flips) { seen = s_flips; cnt = 0; }
                if (++cnt > (uint32_t)(base + (long)(s_flips - (uint32_t)lflip) * step))
                    return 1;
            }
        }
    }
    {
        /* RECOMP_VSH_PROGS_DIR=<folder>: every distinct program drawn on the
         * GPU, as <hash>.vsh (its exported instruction words), which
         * tools/gen_vsh_shaders.py turns into one compiled shader each at
         * build time (nx/vk/CMakeLists.txt, build/vsh-progs). Compiled, a
         * pipeline does not carry the whole interpreter: on the Switch a
         * pipeline with it took 1.5-1.8 s to build. After SSX3NX's
         * vkr_backend.c. Programs come from the game: not in git. */
        static int on = -1, nseen;
        static uint32_t seen[1024];
        static const char *dir;
        int i;
        if (on < 0) {
            dir = getenv("RECOMP_VSH_PROGS_DIR");
            on = dir && *dir;
        }
        if (on) {
            for (i = 0; i < nseen && seen[i] != hash; i++)
                ;
            if (i == nseen && nseen < (int)(sizeof seen / sizeof seen[0])) {
                char path[600];
                FILE *f;
                seen[nseen++] = hash;
                snprintf(path, sizeof path, "%s/%08X.vsh", dir, hash);
                if ((f = fopen(path, "w")) != NULL) {
                    uint32_t s2, w2;
                    fprintf(f, "nins %u nin %u\n", n, b->ninputs);
                    for (s2 = 0; s2 < n; s2++)
                        for (w2 = 0; w2 < 8; w2++)
                            fprintf(f, "%08X%c", s_vprog[s2][w2], w2 == 7 ? '\n' : ' ');
                    fclose(f);
                }
            }
        }
    }
    st.u.fog_enable = no_fog() ? 0 : b->fog_enable;
    st.u.fog_param[0] = b->fog_param[0];
    st.u.fog_param[1] = b->fog_param[1];
    st.u.fog_param[2] = (float)b->fog_mode;
    if (s_frame_batches_limit_hit())
        return 1;
    Nv2aXVsBatch widened;
    h2nx_wide_program(&st, s, b);
    {
        const float (*sea)[4] = h2nx_wide_water(b);
        if (sea) {
            widened = *b;
            widened.consts = sea;
            widened.consts_gen ^= 0x80000000u;      /* not the constants as they were */
            b = &widened;
        }
    }
    RPZ_BEGIN(rpz_sub);
    int drawn = b->nstreams ? draw_vsh_raw(b, n, hash, &st)
                            : vkr_draw_vsh(s_vk, b->inputs, b->nverts, b->ninputs, &s_vprog[0][0], n, hash, b->consts,
                                           b->consts_gen, b->indices, b->nindices, &st);
    RPZ_END(RPZ_DRAW_SUBMIT, rpz_sub);
    if (drawn) {
        s_draws++;
        s_vsh_draws++;
    }
    else
        s_declined++;
    return 1;
}

#if defined(__SWITCH__)
/* The Switch: a frame is submitted without waiting (vkr_flip_submit; the
 * swapchain shows it), and this thread waits for the GPU, copies the frame
 * into guest memory -- for the CPU presenter, should the swapchain not come
 * up -- and hands the slot back. After SSX3NX's vkr_backend.c flip thread:
 * the game and the executor never wait on the GPU here. */
#include <pthread.h>
#include <time.h>
typedef struct { int slot; uint32_t va, pitch, w, h; } FlipJob;
static FlipJob s_jobs[4];
static int s_job_head, s_job_n;
static pthread_mutex_t s_job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_job_cond = PTHREAD_COND_INITIALIZER;

static void *flip_thread(void *unused)
{
    extern void xbox_switch_thread_core(int ideal);   /* win32_compat.c */
    (void)unused;
    xbox_switch_thread_core(1);
    { extern void xbox_nx_thread_name(const char *); xbox_nx_thread_name("FLIP"); }
    for (;;) {
        FlipJob j;
        const uint8_t *px;
        uint32_t y;
        pthread_mutex_lock(&s_job_lock);
        while (!s_job_n)
            pthread_cond_wait(&s_job_cond, &s_job_lock);
        j = s_jobs[s_job_head];
        pthread_mutex_unlock(&s_job_lock);
        px = vkr_frame_pixels(s_vk, j.slot);
        if (px)
            for (y = 0; y < j.h; y++)
                memcpy(GUEST_PTR(j.va + y * j.pitch), px + (size_t)y * j.w * 4, (size_t)j.w * 4);
        pthread_mutex_lock(&s_job_lock);
        s_job_head = (s_job_head + 1) % 4;
        s_job_n--;
        pthread_mutex_unlock(&s_job_lock);
        vkr_frame_release(s_vk, j.slot);
    }
    return NULL;
}

/* H2NX_LAT=1 (test): how long a press takes to reach the screen, and what holds a menu frame up.
 *   [LAT]    at each new button press: the game thread's frame count, the flips the executor has queued and
 *            the frames handed to the display, with the mean and longest time from a flip being queued to its
 *            frame being handed over (since the last line) and the same from one hand-over to the next
 *   [HITCH]  a frame handed over more than 40 ms after the one before, outside a game (the menus draw at 60),
 *            or more than 80 ms in one: textures made and megabytes of texture hashed in between */
extern volatile uint32_t g_h2nx_game_frames;    /* nx_main.c */
static int lat_on(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("H2NX_LAT") != NULL;
    return on;
}
static double lat_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}
static double s_lat_queued_at[64], s_lat_sum, s_lat_max, s_lat_gap_sum, s_lat_gap_max;
static volatile uint32_t s_lat_queued, s_lat_shown, s_lat_n;
void h2nx_lat_queued(void)                      /* nx_render_thread.c rt_flip: the executor */
{
    if (lat_on())
        s_lat_queued_at[++s_lat_queued & 63] = lat_now();
}
static void lat_shown(void)                     /* the renderer, at the hand-over */
{
    static double last;
    static uint32_t last_gen, said;
    static uint64_t last_bytes;
    double now, d, gap;
    uint32_t opts, mode = 0;
    if (!lat_on())
        return;
    now = lat_now();
    d = now - s_lat_queued_at[++s_lat_shown & 63];
    gap = last > 0 ? now - last : 0;
    last = now;
    s_lat_sum += d; s_lat_gap_sum += gap; s_lat_n++;
    if (d > s_lat_max) s_lat_max = d;
    if (gap > s_lat_gap_max) s_lat_gap_max = gap;
    memcpy(&opts, GUEST_PTR(0x4F3218u), 4);
    if (opts >= 0x10000u && opts < 0x84000000u - 0x20u)
        memcpy(&mode, GUEST_PTR(opts + 8), 4);
    if (gap > ((mode == 1 || mode == 2) ? 80.0 : 40.0) && said < 400) {
        said++;
        fprintf(stderr, "[HITCH] %.0f ms before frame %u (state %u): %u textures made, %.1f MB hashed; queued to shown %.0f ms\n",
                gap, s_lat_shown, mode, vkr_tex_gen(s_vk) - last_gen, (double)(s_hashed_bytes - last_bytes) / 1048576.0, d);
    }
    last_gen = vkr_tex_gen(s_vk);
    last_bytes = s_hashed_bytes;
}
static void lat_press(unsigned port, uint16_t buttons)      /* the game thread, at a pad read */
{
    static uint16_t was[4];
    static uint32_t said;
    uint16_t down = (uint16_t)(buttons & ~was[port]);
    was[port] = buttons;
    if (!lat_on() || !down || said >= 600)
        return;
    said++;
    fprintf(stderr, "[LAT] press %04X: game frame %u, queued %u, shown %u | queued to shown %.1f ms (longest %.1f), shown every %.1f ms (longest %.1f) over %u frames\n",
            down, g_h2nx_game_frames, s_lat_queued, s_lat_shown, s_lat_n ? s_lat_sum / s_lat_n : 0.0, s_lat_max,
            s_lat_n ? s_lat_gap_sum / s_lat_n : 0.0, s_lat_gap_max, s_lat_n);
    s_lat_sum = s_lat_max = s_lat_gap_sum = s_lat_gap_max = 0;
    s_lat_n = 0;
}

static int flip_async(uint32_t color_va)
{
    static int started;
    FlipJob j;
    if (!started) {
        pthread_t th;
        if (pthread_create(&th, NULL, flip_thread, NULL) != 0)
            return 0;
        pthread_detach(th);
        started = 1;
    }
    j.slot = vkr_flip_submit(s_vk);
    lat_shown();
    if (j.slot < 0)
        return 0;
    j.va = color_va; j.pitch = s_pitch; j.w = s_w; j.h = s_h;
    pthread_mutex_lock(&s_job_lock);
    s_jobs[(s_job_head + s_job_n) % 4] = j;   /* at most the renderer's frames in flight: never full */
    s_job_n++;
    pthread_cond_signal(&s_job_cond);
    pthread_mutex_unlock(&s_job_lock);
    return 1;
}
#endif

/* The finished frame into guest memory, for the window and the game. */
/* ── The first start's screen ──────────────────────────────────────
 * With no pipeline cache from an earlier run the list shipped with the build is compiled before the game
 * is shown (vkr.c pcache_warm; 37 s on the console for 908, run 89), behind a screen that says so: a
 * picture made once on the CPU (letters as dots, 5x7) and a bar of plain quads. The game's own frames wait:
 * the executor is held in this flip. H2NX_FIRST_START=0: no screen, the list is built behind the game as
 * before. H2NX_FIRST_START_TEST=<frames> (any build): the screen over the game's frames, the bar filling
 * over that many, to look at it. */
#define FS_W 1280
#define FS_H 720
static const char *fs_glyph(char ch)
{
    switch (ch) {
    case 'A': return ".###.#...##...#######...##...##...#";
    case 'B': return "####.#...##...#####.#...##...#####.";
    case 'C': return ".###.#...##....#....#....#...#.###.";
    case 'D': return "####.#...##...##...##...##...#####.";
    case 'E': return "######....#....####.#....#....#####";
    case 'F': return "######....#....####.#....#....#....";
    case 'G': return ".###.#...##....#.####...##...#.####";
    case 'H': return "#...##...##...#######...##...##...#";
    case 'I': return ".###...#....#....#....#....#...###.";
    case 'L': return "#....#....#....#....#....#....#####";
    case 'M': return "#...###.###.#.##.#.##...##...##...#";
    case 'N': return "#...###..##.#.##..###...##...##...#";
    case 'O': return ".###.#...##...##...##...##...#.###.";
    case 'P': return "####.#...##...#####.#....#....#....";
    case 'R': return "####.#...##...#####.#.#..#..#.#...#";
    case 'S': return ".#####....#.....###.....#....#####.";
    case 'T': return "#####..#....#....#....#....#....#..";
    case 'U': return "#...##...##...##...##...##...#.###.";
    case 'Y': return "#...##...#.#.#...#....#....#....#..";
    case '.': return "................................#..";
    case '1': return "..#...##....#....#....#....#...###.";
    case '2': return ".###.#...#....#...#...#...#...#####";
    case '5': return "######....####.....#....##...#.###.";
    case '3': return "####.....#....#.###.....#....#####.";
    case '0': return ".###.#...##..###.#.###..##...#.###.";
    default:  return "...................................";
    }
}
static void fs_text(uint32_t *px, const char *s, int cy, int cell, uint32_t rgb)
{
    int n = (int)strlen(s), x0 = (FS_W - (n * 6 - 1) * cell) / 2, i, gx, gy, x, y;
    float r = cell * 0.46f;
    for (i = 0; i < n; i++) {
        const char *g = fs_glyph(s[i]);
        for (gy = 0; gy < 7; gy++)
            for (gx = 0; gx < 5; gx++) {
                if (g[gy * 5 + gx] != '#')
                    continue;
                for (y = 0; y < cell; y++)
                    for (x = 0; x < cell; x++) {     /* a round dot with a soft edge */
                        float dx = x + 0.5f - cell * 0.5f, dy = y + 0.5f - cell * 0.5f;
                        float d = r - sqrtf(dx * dx + dy * dy), a = d >= 1.0f ? 1.0f : d <= 0.0f ? 0.0f : d;
                        int X = x0 + (i * 6 + gx) * cell + x, Y = cy + gy * cell + y;
                        uint32_t *p, c[3];
                        int k;
                        if (a <= 0.0f || X < 0 || X >= FS_W || Y < 0 || Y >= FS_H)
                            continue;
                        p = &px[Y * FS_W + X];
                        for (k = 0; k < 3; k++) {
                            float bg = (float)((*p >> (k * 8)) & 255u), fg = (float)((rgb >> (k * 8)) & 255u);
                            c[k] = (uint32_t)(bg + (fg - bg) * a + 0.5f);
                        }
                        *p = 0xFF000000u | c[2] << 16 | c[1] << 8 | c[0];
                    }
            }
    }
}
static VkrTex *fs_picture(void)
{
    static const uint64_t key = 0x4832464952535435ull;      /* "H2FIRST5" */
    VkrTex *t = vkr_tex_find(s_vk, key);
    uint32_t *px;
    int x, y;
    if (t)
        return t;
    if (!(px = (uint32_t *)malloc((size_t)FS_W * FS_H * 4)))
        return NULL;
    for (y = 0; y < FS_H; y++)
        for (x = 0; x < FS_W; x++) {        /* night blue, lighter around the middle, a little grain against banding */
            float u = (x - FS_W * 0.5f) / (FS_W * 0.62f), v = (y - FS_H * 0.56f) / (FS_H * 0.75f);
            float g = 1.0f - (u * u + v * v), n = (float)((x * 7 + y * 13 + ((x ^ y) & 3) * 5) & 7) / 7.0f - 0.5f;
            int r, gg, b;
            if (g < 0.0f) g = 0.0f;
            g = g * g;
            r = (int)(3.0f + 5.0f * g + n); gg = (int)(6.0f + 20.0f * g + n); b = (int)(12.0f + 44.0f * g + n);
            px[y * FS_W + x] = 0xFF000000u | (uint32_t)(r < 0 ? 0 : r) << 16 | (uint32_t)(gg < 0 ? 0 : gg) << 8
                             | (uint32_t)(b < 0 ? 0 : b);
        }
    fs_text(px, "PREPARING GRAPHICS", 268, 7, 0xE6F2FFu);
    fs_text(px, "FIRST START ONLY. 15 TO 25 MINUTES.", 448, 4, 0x8FB4DAu);
    t = vkr_tex_create(s_vk, key, FS_W, FS_H, px);
    free(px);
    return t;
}
static void fs_quad(float x0, float y0, float x1, float y1, float r, float g, float b, VkrTex *t)
{
    static const float corner[6][2] = { {0,0},{1,0},{1,1},{0,0},{1,1},{0,1} };
    VkrDrawState st;
    VkrVertex q[6];
    int i;
    memset(&st, 0, sizeof st);
    memset(q, 0, sizeof q);
    st.write_mask = 0xF;
    st.depth_func = 0x207;
    if (t) {
        st.tex[0] = t;
        st.addr_u[0] = st.addr_v[0] = 3;
        st.u.stage_program = 1;
        st.u.tex_scale[0][0] = st.u.tex_scale[0][1] = 1.0f;
    }
    for (i = 0; i < 6; i++) {
        q[i].pos[0] = (x0 + corner[i][0] * (x1 - x0)) * (float)s_w;
        q[i].pos[1] = (y0 + corner[i][1] * (y1 - y0)) * (float)s_h;
        q[i].pos[3] = 1.0f;
        q[i].d0[0] = r; q[i].d0[1] = g; q[i].d0[2] = b; q[i].d0[3] = 1.0f;
        q[i].fog[0] = 1.0f;
        q[i].tex[0][0] = corner[i][0]; q[i].tex[0][1] = corner[i][1]; q[i].tex[0][3] = 1.0f;
    }
    vkr_draw(s_vk, q, 6, seq_indices(6), 6, &st);
}
/* The screen with the bar at `part` (0 to 1); `frame` moves the glint along it. */
static void fs_draw(float part, uint32_t frame)
{
    const float bx0 = 0.30f, bx1 = 0.70f, by0 = 0.560f, by1 = 0.568f;
    float fill = bx0 + (bx1 - bx0) * (part < 0.0f ? 0.0f : part > 1.0f ? 1.0f : part);
    float gl = bx0 + (bx1 - bx0) * (float)(frame % 150u) / 150.0f;
    VkrTex *t = fs_picture();
    vkr_offscreen_done(s_vk);
    vkr_use_zeta(s_vk, 0);
    vkr_set_scissor(s_vk, 0, 0, s_w, s_h);
    if (t)
        fs_quad(0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, t);
    else
        fs_quad(0.0f, 0.0f, 1.0f, 1.0f, 0.02f, 0.04f, 0.09f, NULL);
    fs_quad(bx0, by0, bx1, by1, 0.07f, 0.13f, 0.22f, NULL);                 /* the track */
    if (fill > bx0)
        fs_quad(bx0, by0, fill, by1, 0.37f, 0.71f, 1.0f, NULL);
    if (gl < fill - 0.02f)
        fs_quad(gl, by0, gl + 0.02f, by1, 0.75f, 0.90f, 1.0f, NULL);        /* a glint moving along what is filled */
}
static void first_start_screen(uint32_t color_va)
{
    static int state = -1, test;
    static uint32_t frame;
    uint32_t done = 0, total = 0;
    if (state < 0) {
        const char *e = getenv("H2NX_FIRST_START"), *t = getenv("H2NX_FIRST_START_TEST");
        state = !(e && *e == '0');
        test = t ? atoi(t) : 0;
    }
    if (test > 0) {                         /* over the game's frames */
        fs_draw((float)(frame % (uint32_t)test) / (float)test, frame);
        frame++;
        return;
    }
    if (state != 1)
        return;
#if defined(__SWITCH__)
    /* Run 91: the screen never came. The first flips are before the renderer presents (it starts in the
     * first vkr_flip_submit), and the one look had been spent on them. */
    if (!vkr_presenting(s_vk))
        return;
    state = 0;                              /* once a run */
    if (!vkr_warm_progress(s_vk, &done, &total)) {
        h2nx_boot_boost(0);                 /* loaded: the game's own clocks */
        return;
    }
    {
        float shown = 0.0f;
        uint32_t held = 0;
        fprintf(stderr, "[VKR] first start: the pipeline list is built behind a screen\n");
        for (;;) {
            int going = vkr_warm_progress(s_vk, &done, &total);
            float want = !going ? 1.0f : total ? (float)done / (float)total : 0.0f;
            shown += (want - shown) * 0.08f;        /* the bar glides */
            if (!going && shown > 0.995f && ++held > 20)
                break;
            if (frame > 60u * 2400u)                /* 40 minutes: something is wrong, on with the game (not
                                                     * ten: without a cache from the computer it takes up to 25) */
                break;
            fs_draw(shown, frame++);
            if (!flip_async(color_va))
                break;
        }
        fprintf(stderr, "[VKR] first start: %u frames of the screen\n", frame);
        h2nx_boot_boost(0);                 /* the list is compiled at the boost's 1785 MHz, not 1020 */
    }
#else
    state = 0;
    (void)color_va; (void)done; (void)total;
#endif
}

static int be_readback(uint32_t color_va)
{
    static uint8_t *frame;
    static size_t frame_n;
    uint32_t y;
    {   /* H2VK_TRACE_VSH (bring-up): which surface each traced frame presents */
        static int on = -1, from = -1;
        if (on < 0) {
            on = getenv("H2VK_TRACE_VSH") != NULL;
            from = getenv("H2VK_TRACE_FROM_FLIP") ? atoi(getenv("H2VK_TRACE_FROM_FLIP")) : 0;
        }
        if (on && s_flips >= (uint32_t)from && s_flips < (uint32_t)from + 3)
            fprintf(stderr, "[H2VK-V] f%u FLIP presents %08X\n", s_flips, color_va);
    }
    note_front(color_va);
    if (!s_w || !s_h || !s_pitch)
        return 0;
    vkr_offscreen_done(s_vk);
    first_start_screen(color_va);
    {   /* H2VK_SHOW=<hex address> (bring-up): show that GPU target instead of the frame */
        const char *show = getenv("H2VK_SHOW");
        VkrTex *ot = show ? vkr_offscreen_tex(s_vk, (uint32_t)strtoul(show, NULL, 16)) : NULL;
        if (ot) {
            uint32_t ow = 0, oh = 0;
            VkrDrawState st;
            VkrVertex q[6];
            static const float corner[6][2] = { {0,0},{1,0},{1,1},{0,0},{1,1},{0,1} };
            int i;
            vkr_offscreen_size(s_vk, (uint32_t)strtoul(show, NULL, 16), &ow, &oh);
            memset(&st, 0, sizeof st);
            memset(q, 0, sizeof q);
            st.write_mask = 0xF;
            st.depth_func = 0x207;
            st.tex[0] = ot;
            st.addr_u[0] = st.addr_v[0] = 3;
            st.u.stage_program = 1;
            st.u.tex_scale[0][0] = st.u.tex_scale[0][1] = 1.0f;
            vkr_set_scissor(s_vk, 0, 0, s_w, s_h);
            for (i = 0; i < 6; i++) {
                q[i].pos[0] = corner[i][0] * s_w; q[i].pos[1] = corner[i][1] * s_h;
                q[i].pos[3] = 1.0f;
                q[i].d0[0] = q[i].d0[1] = q[i].d0[2] = q[i].d0[3] = 1.0f;
                q[i].fog[0] = 1.0f;
                q[i].tex[0][0] = corner[i][0]; q[i].tex[0][1] = corner[i][1]; q[i].tex[0][3] = 1.0f;
            }
            vkr_use_zeta(s_vk, 0);
            vkr_draw(s_vk, q, 6, seq_indices(6), 6, &st);
        }
    }
    if (decal_cycle_mode() >= 0) {      /* H2VK_DECAL_CYCLE's square */
        static const float col[4][3] = { {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 1} };
        static const float corner[6][2] = { {0,0},{1,0},{1,1},{0,0},{1,1},{0,1} };
        const float *cc = col[decal_cycle_mode()];
        VkrDrawState st;
        VkrVertex q[6];
        int i;
        memset(&st, 0, sizeof st);
        memset(q, 0, sizeof q);
        st.write_mask = 0xF;
        st.depth_func = 0x207;
        vkr_set_scissor(s_vk, 0, 0, s_w, s_h);
        for (i = 0; i < 6; i++) {
            q[i].pos[0] = 16.0f + corner[i][0] * 32.0f; q[i].pos[1] = 16.0f + corner[i][1] * 32.0f;
            q[i].pos[3] = 1.0f;
            q[i].d0[0] = cc[0]; q[i].d0[1] = cc[1]; q[i].d0[2] = cc[2]; q[i].d0[3] = 1.0f;
            q[i].fog[0] = 1.0f;
        }
        vkr_use_zeta(s_vk, 0);
        vkr_draw(s_vk, q, 6, seq_indices(6), 6, &st);
    }
#if defined(__SWITCH__)
    (void)frame; (void)frame_n; (void)y;
    return flip_async(color_va);
#endif
    if ((size_t)s_w * s_h * 4 > frame_n) {
        uint8_t *n = realloc(frame, (size_t)s_w * s_h * 4);
        if (!n)
            return 0;
        frame = n;
        frame_n = (size_t)s_w * s_h * 4;
    }
    char *crt_shot = NULL;
    {   /* H2NX_CRT_SHOT=<n> (test): every n-th frame also through the settings page's CRT style (Guest Advanced
         * if none), its handheld preset at 1280x720 (H2NX_CRT_SHOT_DOCKED=1: docked, 1920x1080),
         * H2NX_SNAP_DIR/crt-<flip>.ppm, and the frame itself as raw-<flip>.ppm */
        static char shot[1024];
        static int every = -1, dk;
        if (every < 0) {
            const char *st = h2nx_settings_switch("H2NX_CRT_STYLE");
            every = getenv("H2NX_CRT_SHOT") && getenv("H2NX_SNAP_DIR") ? atoi(getenv("H2NX_CRT_SHOT")) : 0;
            dk = getenv("H2NX_CRT_SHOT_DOCKED") && getenv("H2NX_CRT_SHOT_DOCKED")[0] == '1';
            if (every > 0)
                vkr_set_crt(s_vk, st && *st ? st : H2NX_CRT_STYLE_DEFAULT, dk);
        }
        if (every > 0 && s_flips % (uint32_t)every == 0) {
            snprintf(shot, sizeof shot, "%s/crt-%06u.ppm", getenv("H2NX_SNAP_DIR"), s_flips);
            vkr_crt_shot(s_vk, shot, dk ? 1920 : 1280, dk ? 1080 : 720);
            crt_shot = shot;
        }
    }
    if (!vkr_read_back(s_vk, frame))
        return 0;
    if (crt_shot) {                     /* and the frame itself */
        FILE *f;
        snprintf(crt_shot, 1024, "%s/raw-%06u.ppm", getenv("H2NX_SNAP_DIR"), s_flips);
        if ((f = fopen(crt_shot, "wb")) != NULL) {
            fprintf(f, "P6\n%u %u\n255\n", s_w, s_h);
            for (y = 0; y < s_w * s_h; y++) {
                uint8_t rgb[3] = { frame[4 * y + 2], frame[4 * y + 1], frame[4 * y] };
                fwrite(rgb, 1, 3, f);
            }
            fclose(f);
        }
    }
    for (y = 0; y < s_h; y++)
        memcpy(GUEST_PTR(color_va + y * s_pitch), frame + (size_t)y * s_w * 4, (size_t)s_w * 4);
    {   /* H2NX_SNAP_FLIP=<f> (test): flip f's frame as H2NX_SNAP_DIR/flip-f.bmp */
        static long at = -2, count = 1;
        if (at == -2) {
            at = getenv("H2NX_SNAP_FLIP") && getenv("H2NX_SNAP_DIR") ? atol(getenv("H2NX_SNAP_FLIP")) : -1;
            count = getenv("H2NX_SNAP_COUNT") ? atol(getenv("H2NX_SNAP_COUNT")) : 1;
        }
        if (at >= 0 && s_flips >= (uint32_t)at && s_flips < (uint32_t)(at + count)) {
            extern int h2nx_snap_write_va(const char *path, uint32_t va, uint32_t pitch);
            char path[1024];
            snprintf(path, sizeof path, "%s/flip-%u.bmp", getenv("H2NX_SNAP_DIR"), s_flips);
            fprintf(stderr, "[SNAP] %s: %s\n", path, h2nx_snap_write_va(path, color_va, s_pitch) ? "written" : "failed");
        }
    }
    return 1;
}

#if defined(__SWITCH__)
/* What goes to the screen.
 * Handheld: up to the panel's 720 lines, by the GPU's time.
 * Docked: drawn at the dock's resolution. Where the GPU cannot draw that much
 *   in a frame's time, at 900 or 720 lines until it can again.
 * The settings page's CRT effect (H2NX_CRT=1, H2NX_CRT_STYLE=<style>,
 *   third_party/crt/styles.txt): the game drawn at the style's lines (480 at
 *   least), 640 across, and held there; the style draws it onto the whole
 *   screen (vkr.c crt_ready). Off, as without.
 * H2NX_DOCK_RES=<lines>: docked, always so many (480: as run 66).
 * H2NX_DOCK_60=1: docked, 60 frames a second -- the game's frame target one
 *   vblank and upstream's smooth motion between its 30 Hz updates
 *   (src/h2_interp.c) -- with half the GPU time a frame, so the resolution
 *   steps go further down. Handheld stays the game's own 30.
 * H2NX_HANDHELD_60=1 (test): handheld too, by the same rules. */
#include <switch.h>

/* vkr.c, H2NX_PRESENT_CROP: the next buffers shown are cropped to w x h from their top-left corner,
 * which the display scales to the screen (0 x 0: no crop). */
void h2nx_window_crop(uint32_t w, uint32_t h)
{
    static int said;
    NWindow *nw = nwindowGetDefault();
    Result r = nwindowSetCrop(nw, 0, 0, (s32)w, (s32)h);
    if (said < 6) {
        said++;
        fprintf(stderr, "[VKR] window crop %ux%u%s (scaling mode %u)\n", w, h, R_FAILED(r) ? ": refused" : "",
                (unsigned)nw->scaling_mode);
    }
}

void h2nx_pad_seen(unsigned port, uint16_t buttons)     /* xinput_device.c, at each read */
{
    if (port > 3)
        return;
    lat_press(port, buttons);
}

static double s_gpu_full = 48.8;            /* ms of the GPU a frame: lower the resolution */
static double s_gpu_room = 40.7;            /* it would take so many at the next one up: raise it */
static int s_dock_60;                       /* docked now, at 60 frames a second */
extern int g_halo2_single_vblank;           /* nx_main.c: the game's frame target */
void h2_interp_set_enabled(int on);         /* src/h2_interp.c */

static int s_dock_h;                        /* the most lines to draw (the dock's, 720 handheld); 0: fixed */

static int s_narrow;    /* test (knock-out 43): 640 across in widescreen, the Xbox's own frame */
static int s_handheld;  /* the last display_follow found the console handheld */

/* H2NX_HANDHELD_NARROW=1 (the settings page's "Handheld resolution: Original"): handheld draws 640 across in
 * widescreen like the Xbox, stretched by the copy and the display (run 142: 14.2 to 15.6 ms of main drawing
 * against 17.7 to 17.9 at 853 across, Delta Towers). Docked is unchanged. */
static int handheld_narrow(void)
{
    const char *v = h2nx_settings_switch("H2NX_HANDHELD_NARROW");   /* the page's, live */
    return v && v[0] == '1';
}

static void dock_res(int win_w, int win_h, int lines)
{
    int narrow = s_narrow || (s_handheld && handheld_narrow());
    float sy = (float)lines / 480.0f, sx = h2nx_wide() && !narrow ? sy * 4.0f / 3.0f : sy;
    vkr_set_display_xy(s_vk, (uint32_t)win_w, (uint32_t)win_h, sx, sy);
    fprintf(stderr, "[RES] window %dx%d, drawn at %dx%d\n", win_w, win_h, (int)(640.0f * sx + 0.5f), lines);
}

/* The resolution the GPU can draw in a frame's time, looked at once a second. */
static void dock_follow(int win_w, int win_h, int *lines)
{
    static const int steps[] = { 1080, 900, 720, 600, 480 };
    static uint32_t since, room, said, over;
    const int nsteps = s_dock_60 || s_dock_h <= 720 ? 5 : 3;   /* docked at 30: not under 720 lines */
    double worst, ms;
    unsigned n;
    int k;
    if (++since < (s_dock_60 ? 60u : 30u))
        return;
    since = 0;
    ms = vkr_gpu_ms(s_vk, &worst, &n);
    {
        /* H2NX_RES_LOG=1: every second, not every 5th */
        static int every = -1;
        if (every < 0) {
            const char *e = getenv("H2NX_RES_LOG");
            every = e && *e == '1';
        }
        if (every || ++said % 5 == 0)
            fprintf(stderr, "[RES] the GPU: %.1f ms a frame (worst %.1f) at %d lines\n", ms, worst, *lines);
    }
    {   /* H2NX_TEST_RES_CYCLE=720,480,240 (test): in a game, a new number of lines every 10 s, in turn,
         * and no following the GPU. The GPU's time a frame at each, in the same stretch of play, splits it
         * into a part that grows with the pixels and a part that does not ([RES] lines, H2NX_RES_LOG=1). */
        /* H2NX_TEST_KNOCK=1 (test, with it): at each step the next of the renderer's knock-outs (vkr.c
         * draw_indexed): all drawn, no pixels, no draws. Menus and loading screens are drawn in full. */
        static int nc = -1, cyc[4], at, knock = -1, kmode;
        static uint32_t secs;
        /* in turn: all drawn and one triangle a draw, each with the vertex programs as built and with
         * their second build (one register count); the copy to the screen into a quarter of it, then
         * into an image of our own; no draws */
        static int korder[6] = { 0, 26, 27, 28, 29, 30 }, kn = 6, kparsed;   /* H2NX_TEST_KNOCK_ORDER=0,28,... */
        static const char *const kname[44] = { "all drawn", "no pixels", "no draws", "one triangle a draw",
                                               "one triangle, descriptors kept", "one triangle, state kept",
                                               "one triangle, state kept, new vertex shaders only",
                                               "one triangle a draw, programs interpreted",
                                               "all drawn, programs interpreted",
                                               "all drawn, no barriers", "no draws, no barriers",
                                               "all drawn, copy to a quarter of the screen",
                                               "all drawn, copy to an image of our own",
                                               "all drawn, one register count",
                                               "one triangle a draw, one register count",
                                               "all drawn, the copy writes black (no frame read)",
                                               "all drawn, the copy reads an uncompressed still",
                                               "all drawn, test: black drawn, 1 byte a pixel",
                                               "all drawn, test: black drawn, 4 bytes a pixel",
                                               "all drawn, test: black drawn, 8 bytes a pixel",
                                               "all drawn, test: 4 bytes a pixel cleared",
                                               "all drawn, test: the frame copied by the copy engine",
                                               "all drawn, test 18 at the copy's start, own queries",
                                               "all drawn, test 18 at the copy's start, full barriers round it",
                                               "all drawn, test 18 at the frame's start",
                                               "all drawn, test 18 at the end of the frame's own submit",
                                               "all drawn, test 18 after the copy",
                                               "all drawn, test 18 at the frame's start, the renderer waiting for the frame",
                                               "all drawn, test 18 in its own submit after the frame",
                                               "all drawn, test 18 in its own submit after the frame, waited for",
                                               "all drawn, test 18 in its own submit on an idle GPU, waited for",
                                               "all drawn, 30 into an image made at flip 30",
                                               "all drawn, 30 into an image made at flip 30, + transfer source",
                                               "all drawn, 30 into an image made in the level",
                                               "all drawn, 30 into an image made in the level, + transfer source",
                                               "all drawn, the copy at the frame's size, the display scaling it (crop)",
                                               "all drawn, the second build (small ifs flattened)",
                                               "all drawn, every texture one white texel",
                                               "all drawn, mip levels not blended (bilinear)",
                                               "all drawn, depth in memory of its own (compressed)",
                                               "all drawn, depth and colour targets in memory of their own (compressed)",
                                               "all drawn, depth without a zcull plane (no zcull store and load a pass)",
                                               "all drawn, compiled vertex programs built for any input format",
                                               "all drawn, 640 across (the Xbox's own width), widened by the copy and the display" };
        if (knock < 0)
            knock = getenv("H2NX_TEST_KNOCK") && getenv("H2NX_TEST_KNOCK")[0] == '1';
        if (!kparsed) {
            const char *e = getenv("H2NX_TEST_KNOCK_ORDER");
            int n = 0;
            kparsed = 1;
            while (e && *e && n < 6) {
                int v = atoi(e);
                if (v >= 0 && v <= 43)
                    korder[n++] = v;
                e = strchr(e, ',');
                e = e ? e + 1 : NULL;
            }
            if (n)
                kn = n;
        }
        if (knock && kmode && !s_dock_h) {
            kmode = 0;
            s_narrow = 0;
            vkr_set_knock(s_vk, 0);
            fprintf(stderr, "[RES] test knock-out: all drawn (menus or loading)\n");
        }
        if (nc < 0) {
            const char *e = getenv("H2NX_TEST_RES_CYCLE");
            nc = 0;
            while (e && *e && nc < 4) {
                int v = atoi(e);
                if (v >= 240 && v <= 1080)
                    cyc[nc++] = v;
                e = strchr(e, ',');
                e = e ? e + 1 : NULL;
            }
            if (nc)
                fprintf(stderr, "[RES] H2NX_TEST_RES_CYCLE: %d steps, 10 s each\n", nc);
        }
        if (nc > 0) {
            if (s_dock_h && ++secs >= 10) {
                secs = 0;
                at = (at + 1) % nc;
                *lines = cyc[at];
                if (knock) {
                    static int ki;
                    ki = (ki + 1) % kn;
                    kmode = korder[ki];
                    s_narrow = kmode == 43;     /* (the renderer draws all: its knock-out 0) */
                    vkr_set_knock(s_vk, kmode == 43 ? 0 : kmode);
                }
                fprintf(stderr, "[RES] test cycle: %d lines%s%s\n", *lines, knock ? ", knock-out: " : "",
                        knock ? kname[kmode] : "");
                dock_res(win_w, win_h, *lines);
                vkr_gpu_ms(s_vk, NULL, NULL);
            }
            return;
        }
    }
    if (!s_dock_h || ms <= 0.0)             /* a fixed resolution */
        return;
    over = ms > s_gpu_full ? over + 1 : 0;
    if (over >= 3) {                        /* three checks in a row: a load or one heavy second is not a reason */
        over = 0;
        for (k = 0; k < nsteps; k++)
            if (steps[k] < *lines) {
                *lines = steps[k];
                fprintf(stderr, "[RES] %.1f ms of the GPU a frame: down\n", ms);
                dock_res(win_w, win_h, *lines);
                vkr_gpu_ms(s_vk, NULL, NULL);
                break;
            }
        room = 0;
        return;
    }
    for (k = 4; k >= 0; k--)
        if (steps[k] > *lines && steps[k] <= s_dock_h) {
            double more = ms * (double)(steps[k] * steps[k]) / (double)(*lines * *lines);
            room = more < s_gpu_room ? room + 1 : 0;
            if (room >= 8) {
                *lines = steps[k];
                fprintf(stderr, "[RES] %.1f ms of the GPU a frame: up\n", ms);
                dock_res(win_w, win_h, *lines);
                vkr_gpu_ms(s_vk, NULL, NULL);
                room = 0;
            }
            break;
        }
}

/* H2NX_CLOCK_TEST=1 (test): can this program set the clocks? Some 20 s after the picture starts, a thread
 * lists the rates the CPU and GPU accept, asks for CPU 1785 MHz (the speed the system's own boost mode
 * uses) and GPU 768 MHz (docked's own), reads back what came, holds 20 s, and puts the rates it found back.
 * Within Nintendo's own speeds only. Logs [CLKTEST]. */
static void *clock_test(void *arg)
{
    static const PcvModuleId mods[2] = { PcvModuleId_CpuBus, PcvModuleId_GPU };
    static const char *names[2] = { "cpu", "gpu" };
    static const u32 want[2] = { 1785000000u, 768000000u };
    ClkrstSession cs[2];
    u32 was[2] = {0, 0}, now[2] = {0, 0};
    int open[2] = {0, 0}, m, k;
    (void)arg;
    svcSleepThread(20000000000ll);
    if (R_FAILED(clkrstInitialize())) {
        fprintf(stderr, "[CLKTEST] clkrst: no\n");
        return NULL;
    }
    {
        FILE *f = fopen("sdmc:/atmosphere/contents/00FF0000636C6BFF/exefs.nsp", "rb");
        fprintf(stderr, "[CLKTEST] sys-clk %s\n", f ? "installed" : "not installed");
        if (f)
            fclose(f);
    }
    for (m = 0; m < 2; m++) {
        u32 rates[32];
        s32 n = 0;
        PcvClockRatesListType type = PcvClockRatesListType_Invalid;
        Result r = clkrstOpenSession(&cs[m], mods[m], 3);
        char line[400], *p = line;
        if (R_FAILED(r)) {
            fprintf(stderr, "[CLKTEST] %s: no session (%X)\n", names[m], r);
            continue;
        }
        open[m] = 1;
        clkrstGetClockRate(&cs[m], &was[m]);
        r = clkrstGetPossibleClockRates(&cs[m], rates, 32, &type, &n);
        p += snprintf(p, sizeof line, "[CLKTEST] %s now %u MHz; rates (%X, type %d):", names[m], was[m] / 1000000u,
                      r, (int)type);
        for (k = 0; R_SUCCEEDED(r) && k < n && k < 32; k++)
            p += snprintf(p, sizeof line - (size_t)(p - line), " %u", rates[k] / 1000000u);
        fprintf(stderr, "%s\n", line);
    }
    for (m = 0; m < 2; m++) {
        Result r;
        if (!open[m])
            continue;
        r = clkrstSetClockRate(&cs[m], want[m]);
        svcSleepThread(100000000ll);
        clkrstGetClockRate(&cs[m], &now[m]);
        fprintf(stderr, "[CLKTEST] %s: asked %u MHz: %X, now %u MHz\n", names[m], want[m] / 1000000u, r,
                now[m] / 1000000u);
    }
    for (k = 0; k < 4; k++) {               /* held? (the system may put its own back) */
        svcSleepThread(5000000000ll);
        for (m = 0; m < 2; m++)
            if (open[m])
                clkrstGetClockRate(&cs[m], &now[m]);
        fprintf(stderr, "[CLKTEST] after %d s: cpu %u gpu %u MHz\n", (k + 1) * 5, now[0] / 1000000u, now[1] / 1000000u);
    }
    for (m = 0; m < 2; m++)
        if (open[m]) {
            clkrstSetClockRate(&cs[m], was[m]);
            clkrstGetClockRate(&cs[m], &now[m]);
            clkrstCloseSession(&cs[m]);
        }
    fprintf(stderr, "[CLKTEST] put back: cpu %u gpu %u MHz\n", now[0] / 1000000u, now[1] / 1000000u);
    return NULL;
}

/* Handheld 60's GPU speed (h2nx_clock.c decides): looked at when the frame rate or the dock changes, and
 * about once a second, since the system can put its own speed back (after sleep). The flip thread and the
 * close (h2nx_clock_at_close) share it. H2NX_HANDHELD_60_GPU (MHz, test switch): 460, or 0 for none;
 * default 384. Logs [CLK] when it sets a speed. */
static pthread_mutex_t s_gpu_lock = PTHREAD_MUTEX_INITIALIZER;
static H2nxGpuClock s_gpu_clk;
static ClkrstSession s_gpu_cs;
static int s_gpu_cs_ok = -1, s_gpu_fails;
static uint32_t s_gpu_boost;

static void gpu_follow(int want, int docked, const char *why)
{
    u32 now = 0, set, after = 0;
    Result r;
    int yielded;
    pthread_mutex_lock(&s_gpu_lock);
    yielded = s_gpu_clk.yielded;
    if (s_gpu_cs_ok < 0) {
        s_gpu_boost = h2nx_gpu_boost_hz(getenv("H2NX_HANDHELD_60_GPU"));
        s_gpu_cs_ok = R_SUCCEEDED(clkrstInitialize()) && R_SUCCEEDED(clkrstOpenSession(&s_gpu_cs, PcvModuleId_GPU, 3));
        if (!s_gpu_cs_ok)
            fprintf(stderr, "[CLK] no GPU clock session: handheld 60 keeps the system's speed\n");
    }
    if (s_gpu_cs_ok > 0 && R_SUCCEEDED(clkrstGetClockRate(&s_gpu_cs, &now))
        && (set = h2nx_gpu_clock_step(&s_gpu_clk, want, docked, now, s_gpu_boost)) != 0) {
        r = clkrstSetClockRate(&s_gpu_cs, set);
        clkrstGetClockRate(&s_gpu_cs, &after);
        fprintf(stderr, "[CLK] GPU %u -> %u MHz (%s): %s, now %u MHz\n", now / 1000000u, set / 1000000u, why,
                R_SUCCEEDED(r) ? "set" : "refused", after / 1000000u);
        if (R_FAILED(r) || after != set) {
            if (++s_gpu_fails >= 3) {   /* asked every second otherwise */
                s_gpu_cs_ok = 0;
                fprintf(stderr, "[CLK] the GPU speed would not change: left to the system from now on\n");
            }
        } else {
            s_gpu_fails = 0;
        }
    }
    if (s_gpu_clk.yielded && !yielded)
        fprintf(stderr, "[CLK] the GPU was put back to %u MHz three times in a row (a clock tool's profile?): "
                "left to it until 60 is chosen again\n", now / 1000000u);
    pthread_mutex_unlock(&s_gpu_lock);
}

/* The system closing the program (vkr.c xbox_nx_before_close): the speed before handheld 60 back. */
void h2nx_clock_at_close(void)
{
    gpu_follow(0, appletGetOperationMode() == AppletOperationMode_Console, "closing");
    h2nx_cpu_at_close();
}

static void display_follow(void)
{
    {
        static int clk = -1;
        if (clk < 0) {
            pthread_t th;
            clk = getenv("H2NX_CLOCK_TEST") && getenv("H2NX_CLOCK_TEST")[0] == '1';
            if (clk && pthread_create(&th, NULL, clock_test, NULL) == 0)
                pthread_detach(th);
        }
    }
    static int env = -1, fixed, hfixed, last = -1, lines = 480, win_w, win_h, want60, ui_res, hh60, crt_lines;
    static char crt_style[32];
    static unsigned changes;
    uint32_t opts, mode = 0, net = 0;
    int docked, ui, key;
    /* The settings page's rows (h2nx_settings.c) are read here, at start and again whenever the page changes
     * one: the resolution is chosen again and the CRT style set again on this flip, and the frame rate
     * follows at once in a one-player campaign. */
    if (env >= 0 && changes != h2nx_settings_changes()) {
        env = -1;
        last = -1;
        fprintf(stderr, "[RES] the settings page changed: frame rates, resolution and CRT style read again\n");
    }
    if (env < 0) {
        const char *e = h2nx_settings_switch("H2NX_CRT"), *r = h2nx_settings_switch("H2NX_DOCK_RES");
        const char *f = h2nx_settings_switch("H2NX_DOCK_60"), *h = h2nx_settings_switch("H2NX_HANDHELD_60");
        const char *st = h2nx_settings_switch("H2NX_CRT_STYLE");
        changes = h2nx_settings_changes();
        env = e && *e == '1';               /* the CRT effect: off unless asked for */
        snprintf(crt_style, sizeof crt_style, "%s", st && *st ? st : H2NX_CRT_STYLE_DEFAULT);
        if (env && crt_style_find(crt_style) < 0) {    /* e.g. one taken out since (run 151), set in h2nx env.txt */
            fprintf(stderr, "[CRT] no style \"%s\" in this build: %s instead\n", crt_style, H2NX_CRT_STYLE_DEFAULT);
            snprintf(crt_style, sizeof crt_style, "%s", H2NX_CRT_STYLE_DEFAULT);
        }
        want60 = !(f && *f == '0');         /* docked campaign at 60 unless H2NX_DOCK_60=0 */
        hh60 = h && *h == '1';
        fixed = r ? atoi(r) : 0;
        if (fixed < 480 || fixed > 1080)
            fixed = 0;
        /* Handheld: up to the screen's own 720 lines at 30 frames a second, by the GPU's time like the dock
         * (run 81: 7 to 12 ms at 480 lines in play at 307 MHz). H2NX_HANDHELD_RES=480: the original's 480
         * lines always, as before; any number from 480 to 720 is kept. */
        r = getenv("H2NX_HANDHELD_RES");
        hfixed = r ? atoi(r) : 0;
        if (hfixed < 480 || hfixed > 720)
            hfixed = 0;
    }
    if (!vkr_presenting(s_vk))
        return;
    docked = appletGetOperationMode() == AppletOperationMode_Console;
    s_handheld = !docked;
    /* The game's options (*(0x4F3218) + 8, h2_coop.c): +0 the mode (1 campaign, 2 multiplayer; 3 in the menus and
     * through the loading screen before a game, desktop 2026-12-12), +4 the network mode (1 local). */
    memcpy(&opts, GUEST_PTR(0x4F3218u), 4);
    if (opts >= 0x10000u && opts < 0x84000000u - 0x20u) {
        memcpy(&mode, GUEST_PTR(opts + 8), 4);
        memcpy(&net, GUEST_PTR(opts + 12), 1);
    }
    /* Menus and loading screens start at the screen's own lines again, whatever the last game had stepped
     * down to. H2NX_UI_RES=0: no such reset. */
    if (!ui_res)
        ui_res = getenv("H2NX_UI_RES") && getenv("H2NX_UI_RES")[0] == '0' ? -1 : 1;
    ui = ui_res > 0 && mode != 1 && mode != 2;
    key = docked | ui << 1;
    if (key != last) {
        s32 w = 1280, h = 720;
        last = key;
        if (docked) {
            if (R_FAILED(appletGetDefaultDisplayResolution(&w, &h)) || w < 1280 || h < 720 || w > 1920 || h > 1080) {
                w = 1920;
                h = 1080;
            }
        } else if (!env && hfixed == 480) {   /* with a CRT style: the panel's own 1280x720 */
            w = 854;
            h = 480;
        }
        win_w = (int)w;
        win_h = (int)h;
        s_dock_h = docked ? (fixed ? 0 : win_h) : hfixed ? 0 : 720;
        lines = docked ? (fixed ? fixed : win_h) : hfixed ? hfixed : 720;
        /* Handheld menus stay at 480 lines: they draw 60 frames a second, and at 720 and 600 lines the GPU
         * at 307 MHz took 20 to 100 ms a frame by its fence where the measure said 7 to 27 (run 86): frames
         * queued behind it, a press showed 30 to 100 ms late and the heavier screens ran at 17 to 24 frames a
         * second. At 480 lines the same screens measured 3 ms (run 84). H2NX_UI_RES=0 lets them follow. */
        if (!docked && ui && !hfixed) {
            s_dock_h = 0;
            lines = 480;
        }
        fprintf(stderr, "[RES] %s, %s\n", docked ? "docked" : "handheld", ui ? "menus or loading" : "in a game");
        /* The CRT style: the game at the style's lines, 480 at least, 640 across (what the style's first
         * step is given: little or nothing to scale), and no resolution steps. */
        crt_lines = env ? (int)crt_style_lines(crt_style_find(crt_style), docked) : 0;
        vkr_set_crt(s_vk, env ? crt_style : NULL, docked);
        if (env && crt_lines > 0) {
            s_dock_h = 0;
            lines = crt_lines > 480 ? crt_lines : 480;
            vkr_set_display_xy(s_vk, (uint32_t)win_w, (uint32_t)win_h, 1.0f, (float)lines / 480.0f);
            fprintf(stderr, "[RES] window %dx%d, drawn at 640x%d for the CRT style %s\n", win_w, win_h, lines, crt_style);
        } else if (lines == 480 && win_h == 480 && !(s_handheld && handheld_narrow()))   /* Original: 640 across */
            vkr_set_display_xy(s_vk, (uint32_t)win_w, (uint32_t)win_h, 1.0f, 1.0f);
        else
            dock_res(win_w, win_h, lines);
        vkr_gpu_ms(s_vk, NULL, NULL);
    }
    {   /* 60 frames a second: docked, and only in a campaign game on this console alone. The game's options
         * (*(0x4F3218) + 8, h2_coop.c): +0 the mode (1 campaign, 2 multiplayer; the menus are neither), +4 the
         * network mode (1 local). Multiplayer, System Link and Live stay at the game's own 30, as do the menus.
         * The game's loop reads the target each frame; the blend switches at a frame's start. */
        /* one player on this console: the count of local players with a profile at 0x56B000 (h2_diag.c; 1 in
         * a solo level on the desktop). Two players' campaign on one console reads mode 1, network mode 1 as
         * well, draws two views, and has not been run at 60: it stays at 30. */
        uint32_t local = 0;
        int solo;
        memcpy(&local, GUEST_PTR(0x56B000u), 4);
        solo = mode == 1 && net == 1 && local == 1;
        /* docked by H2NX_DOCK_60, handheld by H2NX_HANDHELD_60, each on its own (the settings page has a row
         * for each: docked at 30 does not take handheld 60 away) */
        int on = solo && (docked ? want60 : hh60);
        if (on != s_dock_60) {
            s_dock_60 = on;
            g_halo2_single_vblank = on;
            h2_interp_set_enabled(on);
            /* Runs 71 and 73: at 1080 lines with 11.4 ms measured the frames came at 45 a second and the
             * game thread spun in the title's wait for push-buffer room (sub_00404A50); at 900 lines
             * with 8.9 ms they came at 60. The measure leaves out part of a frame's GPU time. */
            fprintf(stderr, "[RES] %s\n", !on ? "30 frames a second" : docked ? "60 frames a second (docked campaign)"
                                                                     : "60 frames a second (handheld campaign, H2NX_HANDHELD_60)");
        }
    }
    /* Handheld at 30: the menus at 720 lines measured 27 to 36 ms and lost frames (run 81), and the measure
     * leaves out part of a frame's GPU time: down from 26 ms, up when the next step would stay under 20. */
    /* Run 86: the pause menu over a game at 720 lines measured 24.7 ms and came every 42 ms; play at 19.6
     * kept 30. Down from 22. */
    /* Those were the GPU timer's readings, which were 384/625 of the real time until run 112 (vkr.c
     * ts_period); the same limits in real ms: 22 -> 35.8, 17 -> 27.7, 10.5 -> 17.1, 8 -> 13.0, 30 -> 48.8,
     * 25 -> 40.7. So the measure never left anything out: "the menus at 27 to 36 ms" were 44 to 59 real. */
    {   /* handheld 60's GPU speed: on a change at once, else about once a second */
        static int last_gpu = -1;
        static unsigned gpu_tick;
        int g = (s_dock_60 && !docked) | docked << 1;
        if (g != last_gpu || ++gpu_tick % 60 == 0) {
            gpu_follow(s_dock_60 && !docked, docked, g != last_gpu ? (s_dock_60 && !docked ? "handheld 60" : docked ? "docked" : "handheld 30") : "check");
            last_gpu = g;
        }
    }
    s_gpu_full = s_dock_60 ? 17.1 : docked ? 48.8 : 35.8;
    s_gpu_room = s_dock_60 ? 13.0 : docked ? 40.7 : 27.7;
    dock_follow(win_w, win_h, &lines);
}
#endif

static void be_flip(void)
{
    static uint32_t last_draws, last_declined, last_vsh, last_full;
    static uint64_t last_bytes;
    s_flips++;
    s_frame_batches = 0;
    h2nx_wide_flip();
#if defined(__SWITCH__)
    if (s_flips == 600)             /* whatever happened to the first pictures, no boost in play */
        h2nx_boot_boost(0);
    display_follow();
#endif
    if (getenv("H2VK_TRACE"))
        fprintf(stderr, "[H2VK-T] --- flip %u\n", s_flips);
    if (s_flips % 300 == 0) {
        static uint32_t last_wbuf, last_zbias;
        fprintf(stderr, "[H2VK] flip %u: %u draws (%u with the vertex program on the GPU, %u W-buffered,"
                " %u with a polygon offset), %u declined in the last 300 flips\n",
                s_flips, s_draws - last_draws, s_vsh_draws - last_vsh, s_wbuf_draws - last_wbuf,
                s_zbias_draws - last_zbias, s_declined - last_declined);
        last_wbuf = s_wbuf_draws;
        last_zbias = s_zbias_draws;
        fprintf(stderr, "[H2VK]   textures created: %u new, %u with new contents, %u created before; %u binds without a texture\n",
                s_tex_new, s_tex_changed, s_tex_again, s_tex_fail);
        s_tex_new = s_tex_changed = s_tex_again = s_tex_fail = 0;
        fprintf(stderr, "[H2VK]   textures hashed in full: %u a frame, %.1f MB a frame (in 300 flips: %u not in the table, "
                "%u re-verified, %u with a new fingerprint)\n",
                (s_full_hashes - last_full) / 300, (double)(s_hashed_bytes - last_bytes) / 300.0 / 1048576.0,
                s_hash_new, s_hash_reverify, s_hash_changed);
        s_hash_new = s_hash_reverify = s_hash_changed = 0;
        if (s_glyph_changes)
            fprintf(stderr, "[H2VK]   text: new letters seen %u times, in %u images\n", s_glyph_changes, s_glyph_images);
        s_glyph_changes = s_glyph_images = 0;
        if (s_vmemo)
            fprintf(stderr, "[H2VK]   vertex programs decoded: %u, reused: %u, the last one's: %u\n",
                    s_vmemo_misses, s_vmemo_hits, s_vprog_same);
        s_vmemo_hits = s_vmemo_misses = s_vprog_same = 0;
        last_full = s_full_hashes;
        last_bytes = s_hashed_bytes;
        last_draws = s_draws;
        last_declined = s_declined;
        last_vsh = s_vsh_draws;
        surf_stats_report();
    }
}

/* Visibility tests (D3D Begin/EndVisibilityTest): occlusion queries in the
 * Vulkan core (vkr_zpass); a report is written when its frame is done.
 * be_zpass_count answers what the core cannot (no queries, H2VK_NO_OCCLUSION,
 * a full queue): visible, as before. */
static void be_zpass(int op)
{
    if (s_vk)
        vkr_zpass(s_vk, op == NV2A_ZPASS_BEGIN ? 1 : op == NV2A_ZPASS_END ? 0 : 2);
}
static uint32_t be_zpass_count(void) { return 0x10000; }

static void zpass_write(uint32_t va, uint64_t stamp, uint32_t count)
{
    uint8_t *p = XBOX_HOST(va);
    memcpy(p, &stamp, 8);
    memcpy(p + 8, &count, 4);
    __atomic_store_n((uint32_t *)(void *)(p + 12), 0u, __ATOMIC_RELEASE);   /* done */
}

static int be_zpass_report(uint32_t va, uint64_t stamp)
{
    return s_vk ? vkr_zpass_report(s_vk, va, stamp) : 0;
}

static void be_poll(void)
{
    if (s_vk)
        vkr_zpass_poll(s_vk, zpass_write);
}

static const Nv2aBackend k_backend = { be_clear, be_draw, be_flip };
static const Nv2aBackendExt k_backend_ext = {
    .draw = be_xdraw,
    .draw_vsh = be_draw_vsh,
    .readback = be_readback,
    .zpass = be_zpass,
    .zpass_count = be_zpass_count,
    .zpass_report = be_zpass_report,
    .vsh_raw_ok = be_vsh_raw_ok,
    .poll = be_poll,
};

/* H2VK_RC_TEST=1 (bring-up): the uber shader against the toolkit's CPU combiner
 * (nv2a_rc_eval) on one pixel, for Halo 2's bump-mapped surface program and a
 * few simple ones. Prints both results and exits. All stages 2D, 1x1 textures. */
static void rc_test(void)
{
    static const Nv2aCombiner progs[] = {
        {   /* the title scene's base pass (flip 1150) */
            { 0x4A6B4A45, 0x0C010D02, 0x0C120000, 0x0C080108 }, { 0, 0, 0, 0x0D180000 },
            { 0x000030CD, 0x00000C00, 0x000020D0, 0x00010C00 }, { 0, 0, 0, 0x00010040 },
            { 0, 0x00404040, 0, 0x00101010 }, { 0, 0x00282828, 0xC0000000, 0 },
            0x140F000C, 0x09110080, 0xFF000000, 0, 0x00011104, 0x8421 },
        {   /* one stage: tex0 * v0, final = spare0 */
            { 0x08040000 }, { 0x18140000 }, { 0x00000C00 }, { 0x00000C00 },
            { 0 }, { 0 }, 0x0000000C, 0x00001C80, 0, 0, 0x00000001, 0x8421 },
        {   /* the glow chain's bright-pass downsample (The Armory) */
            { 0x08200920, 0x0A200B20, 0x0C200D20, 0x0C200140 },
            { 0x18201920, 0x1A201B20, 0x1C201D20, 0x1C110000 },
            { 0x00030C00, 0x00030D00, 0x00030C00, 0x00020D00 },
            { 0x00030C00, 0x00030D00, 0x00030C00, 0x00010D00 },
            { 0, 0, 0, 0x204D4D4D }, { 0, 0, 0, 0 },
            0x000F000D, 0x0C110000, 0, 0, 0x00011004, 0x8421 },
        {   /* the glow blur */
            { 0x08200920, 0x0A200B20, 0x0C200D20 }, { 0x18201920, 0x1A201B20, 0x1C121D12 },
            { 0x00030C00, 0x00030D00, 0x00030C00 }, { 0x00030C00, 0x00030D00, 0x00000C00 },
            { 0 }, { 0, 0, 0xB2000000 }, 0x0000000C, 0x00001C00, 0, 0, 0x00011003, 0x8421 },
        {   /* the glow composite */
            { 0x08011800 }, { 0 }, { 0x00010C00 }, { 0 }, { 0xFF606060 }, { 0 },
            0x0000000C, 0, 0, 0, 0x00011001, 0x0001 },
    };
    static const float v0[4] = { 0.5f, 0.6f, 0.7f, 0.8f }, v1[4] = { 0.3f, 0.4f, 0.5f, 0.6f };
    static const float t[4][4] = { { 0.9f, 0.8f, 0.7f, 1.0f }, { 0.2f, 0.4f, 0.6f, 0.5f },
                                   { 0.6f, 0.5f, 0.9f, 0.7f }, { 0.4f, 0.7f, 0.3f, 0.2f } };
    static const float fog[4] = { 0.1f, 0.2f, 0.3f, 1.0f };
    uint8_t px[16 * 16 * 4];
    size_t pi;
    if (!vkr_set_target(s_vk, 16, 16, 16777215.0f)) {
        fprintf(stderr, "[RC-TEST] no target\n");
        exit(1);
    }
    for (pi = 0; pi < sizeof progs / sizeof progs[0]; pi++) {
        VkrDrawState st;
        VkrVertex q[6];
        float cpu[4];
        static const float corner[6][2] = { {0,0},{1,0},{1,1},{0,0},{1,1},{0,1} };
        int i, k;
        nv2a_rc_eval(&progs[pi], v0, v1, fog, t, cpu);
        memset(&st, 0, sizeof st);
        memset(q, 0, sizeof q);
        st.write_mask = 0xF;
        st.depth_func = 0x207;
        memcpy(st.u.color_icw, progs[pi].color_icw, sizeof st.u.color_icw);
        memcpy(st.u.alpha_icw, progs[pi].alpha_icw, sizeof st.u.alpha_icw);
        memcpy(st.u.color_ocw, progs[pi].color_ocw, sizeof st.u.color_ocw);
        memcpy(st.u.alpha_ocw, progs[pi].alpha_ocw, sizeof st.u.alpha_ocw);
        memcpy(st.u.factor0, progs[pi].factor0, sizeof st.u.factor0);
        memcpy(st.u.factor1, progs[pi].factor1, sizeof st.u.factor1);
        st.u.final0 = progs[pi].final0; st.u.final1 = progs[pi].final1;
        st.u.final_c0 = progs[pi].final_c0; st.u.final_c1 = progs[pi].final_c1;
        st.u.control = progs[pi].control; st.u.stage_program = progs[pi].stage_program;
        st.u.rc_seen = 1;
        st.u.fog_enable = 1; st.u.fog_param[2] = -1.0f;
        st.u.fog_color[0] = fog[0]; st.u.fog_color[1] = fog[1]; st.u.fog_color[2] = fog[2];
        for (k = 0; k < 4; k++) {
            uint32_t argb = (uint32_t)(t[k][3] * 255.0f + 0.5f) << 24 | (uint32_t)(t[k][0] * 255.0f + 0.5f) << 16
                          | (uint32_t)(t[k][1] * 255.0f + 0.5f) << 8 | (uint32_t)(t[k][2] * 255.0f + 0.5f);
            st.tex[k] = vkr_tex_create(s_vk, 0xC0FFEE00ull + pi * 8 + k, 1, 1, &argb);
            st.addr_u[k] = st.addr_v[k] = 3;
            st.u.tex_scale[k][0] = st.u.tex_scale[k][1] = 1.0f;
        }
        vkr_set_scissor(s_vk, 0, 0, 16, 16);
        for (i = 0; i < 6; i++) {
            q[i].pos[0] = corner[i][0] * 16; q[i].pos[1] = corner[i][1] * 16; q[i].pos[3] = 1.0f;
            memcpy(q[i].d0, v0, 16); memcpy(q[i].d1, v1, 16);
            q[i].fog[0] = fog[3];
            for (k = 0; k < 4; k++) {
                q[i].tex[k][0] = 0.5f; q[i].tex[k][1] = 0.5f; q[i].tex[k][3] = 1.0f;
            }
        }
        vkr_draw(s_vk, q, 6, seq_indices(6), 6, &st);
        if (!vkr_read_back(s_vk, px)) {
            fprintf(stderr, "[RC-TEST] read back failed\n");
            exit(1);
        }
        fprintf(stderr, "[RC-TEST] program %zu: CPU r %.3f g %.3f b %.3f a %.3f | GPU r %.3f g %.3f b %.3f a %.3f\n",
                pi, cpu[0], cpu[1], cpu[2], cpu[3], px[8 * 64 + 32 + 2] / 255.0, px[8 * 64 + 32 + 1] / 255.0,
                px[8 * 64 + 32] / 255.0, px[8 * 64 + 32 + 3] / 255.0);
    }
    exit(0);
}

int h2nx_vk_install(void)
{
    const char *gpu = getenv("RECOMP_GPU");
    if (gpu && strcmp(gpu, "vulkan") != 0) {
        fprintf(stderr, "[H2VK] RECOMP_GPU=%s: Vulkan renderer off\n", gpu);
        return 0;
    }
    s_vk = vkr_create();
    if (!s_vk) {
        fprintf(stderr, "[H2VK] no Vulkan device: the software rasteriser draws\n");
        return 0;
    }
    vkr_set_present_fill(s_vk, h2nx_wide());
    if (getenv("H2VK_RC_TEST"))
        rc_test();
    {
        extern int h2_gpu_software_method(uint32_t value);   /* nx_main.c */
        h2nx_rt_install(&k_backend, &k_backend_ext, zpass_write, h2_gpu_software_method);
    }
    fprintf(stderr, "[H2VK] Vulkan renderer on (vertex programs on the CPU)\n");
    return 1;
}
