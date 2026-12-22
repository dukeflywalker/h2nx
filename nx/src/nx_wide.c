/* nx_wide.c: the 2D layer in widescreen.
 *
 * With the console's widescreen setting on (RECOMP_VIDEO_WIDESCREEN=1, the
 * default on the Switch) Halo 2 draws as on an Xbox set to a 16:9 television:
 * still 640x480, with a view a third wider and the cutscenes framed for the
 * wide screen, and the television stretches the picture across. The 3D view
 * comes out right; the HUD, menus and text, which the game still lays out for
 * 4:3, came out a third too wide. Here each 2D draw is narrowed to 3/4 (a
 * Vulkan viewport, vkr.c) so that it is its own shape on the stretched
 * picture: about the screen's centre, or, for the HUD in play, about the
 * screen's left or right edge for the pieces in its outer thirds, so they
 * stay at the edges.
 *
 * What is 2D, the marker and zoom textures, the HUD's thirds and the rules
 * that keep a line of text and a menu together are upstream's (Windows
 * version, src/gpu/d3d11_backend.c wide_kind_of, hud_anchor and vsh_hlsl.c's
 * geometry shader). There each triangle is looked at on the GPU; here each
 * draw's vertices are run through its program on the CPU.
 *
 *   H2NX_WIDE_2D=0        leave the 2D layer stretched, as the Xbox shows it
 *   H2NX_WIDE_HUD=0       the HUD in the middle 4:3 (1: at the edges)
 *   H2NX_WIDE_LOG=1       each new kind of 2D draw, once
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/guest_ptr.h"
#include "kernel/nv2a_vsh_interp.h"
#include "nx_wide.h"

#define GUEST_PTR(va) ((const uint8_t *)XBOX_HOST((uint32_t)(va)))
#define SQUEEZE 0.75f

extern ptrdiff_t g_xbox_mem_offset;
extern float g_h2_wide_fov;                 /* nx_hooks.c: the main menu's 3D view */

static uint32_t s_flip;
static int s_2d, s_hud, s_log;

int h2nx_wide(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_VIDEO_WIDESCREEN"), *d = getenv("H2NX_WIDE_2D"), *h = getenv("H2NX_WIDE_HUD");
        on = e && strcmp(e, "1") == 0;      /* as kernel_xbox.c video_flags */
        s_2d = !(d && d[0] == '0');
        s_hud = !(h && h[0] == '0');
        s_log = getenv("H2NX_WIDE_LOG") != NULL;
        fprintf(stderr, "[WIDE] widescreen %s%s\n", on ? "on" : "off",
                !on ? "" : !s_2d ? ", the 2D layer stretched" : s_hud ? ", the HUD at the edges" : ", the HUD in the middle");
    }
    return on;
}

static uint32_t rd32(uint32_t va)
{
    uint32_t v;
    memcpy(&v, GUEST_PTR(va), 4);
    return v;
}

static int guest_ok(uint32_t va) { return (va >= 0x10000u && va < 0x08000000u) || (va >= 0x80000000u && va < 0x84000000u); }

/* The game options' state (*(0x4F3218) + 8): 1 campaign, 2 multiplayer, 3 the menus. */
static uint32_t game_state(void)
{
    uint32_t o = rd32(0x4F3218u);
    return guest_ok(o) ? rd32(o + 8) : 0;
}

/* Playing: a level, and no cutscene (the record at *(0x51DF50): byte +5). */
static int in_play(void)
{
    uint32_t st = game_state(), rec = rd32(0x51DF50u);
    return (st == 1 || st == 2) && !(guest_ok(rec) && GUEST_PTR(rec)[5]);
}

/* ---- the textures that are handled their own way ------------------------- */
enum { WIDE_NONE, WIDE_MARKER, WIDE_SCOPE, WIDE_KEEP };

static uint64_t h2_hash(const uint8_t *p, size_t n)     /* upstream's hash_bytes */
{
    uint64_t h = 1469598103934665603ull;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t v;
        memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

/* upstream's table (d3d11_backend.c), by the first level's bytes */
static uint8_t wide_kind_of(uint64_t h)
{
    static const uint64_t marker[] = {
        0x06cb9e49273ad1f7ull, 0x4c46850734292b85ull, 0x234dd3704a29a9eaull, 0x5bfc312935c9c07cull,
        0x4f6074e9526f36cbull, 0x06521ef4196f5787ull, 0xb676b38e651cf235ull, 0x904dc9b01e1db72dull,
        0xff71ab3bcfab0445ull, 0x8a90a0d26dc857a4ull, 0x3c99ab5ff5ebadabull, 0xd0236cd560725870ull,
        0xa6dacbb81dc29071ull,
        /* lens flares: tags under effects\bitmaps\lens_flares\ and the Warthog's headlight_flares (38, from the
         * texture extraction's manifest.csv) */
        0x03ac3c319c934dc1ull, 0x074344faf8fa6735ull, 0x090e516bfb5daa12ull, 0x16e9962e5c003548ull,
        0x2df94f08ba3ddcd5ull, 0x2ec4d072507bb094ull, 0x3833dfcbafca2591ull, 0x3898f4dbba467f44ull,
        0x38aa8eccc30e0e35ull, 0x4ac5b43fa56b09c2ull, 0x4af9b9b3ed6b6a00ull, 0x4d797c48e059796full,
        0x4e4b10a36abdd3ffull, 0x4ea68b3d2d74ce90ull, 0x5aadc2609e1d91a5ull, 0x5bb48fc6a4a97ae2ull,
        0x62096246ea8154f7ull, 0x628f661e2b2f0253ull, 0x639323caf8fd6d9eull, 0x669fc3762b7dcd50ull,
        0x67dc78bc95290dcdull, 0x796694461c111301ull, 0x9484666c3cd9dac1ull, 0x94afb4266470bea5ull,
        0xab5de3c7f8be725bull, 0xabb0a467ba8f04b8ull, 0xb3471400b0e5b551ull, 0xb34ff5ac5a462972ull,
        0xc392a805ca0aafb1ull, 0xc5f1c69184eec90aull, 0xc7d803b73dfa22f7ull, 0xccfccfc423335671ull,
        0xd90e5da5cffe71ddull, 0xf0c1b8b373d7f582ull, 0xf37da4b5a75f478aull, 0xf477d8ae2ad54bdfull,
        0xf87b130de182afb2ull, 0xfc931595d8fce12cull };

    /* the box over a vehicle or object to go to: ui\hud\bitmaps\new_hud\icon_border (2x4),
     * stretched into 9 line pieces a frame around the object; seen only in frames showing the box */
    static const uint64_t keep = 0x6e730add30c05452ull;
    static const uint64_t scope[] = {
        0x06c24b5f3956bac3ull, 0x09d5a4838e522cf3ull, 0x0c67dd7280d647a8ull, 0x191d45eaa21bc2d6ull,
        0x2425fe2e2f8aeeb9ull, 0x26a4301114d49ffeull, 0x3998a933ed21f54cull, 0x3c7b5c7f7113ad19ull,
        0x40e4859a1c14f2e4ull, 0x44af05238fabc3a9ull, 0x45273e544c385d54ull, 0x47982751367e793cull,
        0x4f232baad68810e9ull, 0x523490614e292654ull, 0x6051bd2653ebf85bull, 0x6e0bd8d8d0f506d8ull,
        0x7a77b656aae0d35aull, 0x8ac7c6031fbfe734ull, 0x91bd66399556cc9bull, 0x91c0075a57babcb8ull,
        0x95149b384fa0f8b9ull, 0x98f71cc4300cc95cull, 0x9ea2db7e2363356full, 0xa7bc7f14008bf64full,
        0xaadb5c97b9c1391bull, 0xcc9378e5aa7e6078ull, 0xe6f0f2973986b4c4ull, 0xeb404e8f8e1c5b25ull,
        0xf25c6a41d132cc5cull, 0xf4bd387f553fc2e1ull, 0xf53a8c5baf0ffd78ull };
    size_t i;
    for (i = 0; i < sizeof marker / sizeof marker[0]; i++)
        if (marker[i] == h) return WIDE_MARKER;
    for (i = 0; i < sizeof scope / sizeof scope[0]; i++)
        if (scope[i] == h) return WIDE_SCOPE;
    if (h == keep)
        return WIDE_KEEP;
    return WIDE_NONE;
}


/* A texture's first level as the game stores it (0: not one of these kinds). */
static size_t level0_bytes(const Nv2aTexture *t)
{
    size_t w = t->width, h = t->height;
    switch (t->color) {
    case 0x0C: return ((w + 3) / 4) * ((h + 3) / 4) * 8;
    case 0x0E: case 0x0F: return ((w + 3) / 4) * ((h + 3) / 4) * 16;
    /* swizzled */
    case 0x00: case 0x01: case 0x0B: case 0x19: return w * h;
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x1A: case 0x27: case 0x28: case 0x29: return w * h * 2;
    case 0x06: case 0x07: case 0x3A: case 0x3B: case 0x3C: return w * h * 4;
    /* by lines */
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F: case 0x20:
    case 0x3F: case 0x40: case 0x41: return t->pitch * h;
    default: return 0;
    }
}

static int texture_kind(const Nv2aTexture *t)
{
    static struct { uint32_t va, w, h, fmt, flip, used; uint8_t kind; } seen[512];
    uint32_t i = ((t->offset >> 7) * 2654435761u ^ t->color ^ t->width << 5) >> 23 & 511u;
    size_t n = level0_bytes(t);
    if (!n || n > 256u << 10 || (uint64_t)t->offset + n > 0x84000000ull)
        return WIDE_NONE;
    if (!seen[i].used || seen[i].va != t->offset || seen[i].w != t->width || seen[i].h != t->height
        || seen[i].fmt != t->color || s_flip - seen[i].flip > 30) {
        seen[i].used = 1;
        seen[i].va = t->offset; seen[i].w = t->width; seen[i].h = t->height; seen[i].fmt = t->color;
        seen[i].flip = s_flip;
        seen[i].kind = (uint8_t)wide_kind_of(h2_hash(GUEST_PTR(t->offset), n));
    }
    return seen[i].kind;
}

/* ---- where a draw's vertices land ---------------------------------------- */
typedef struct { float lo, hi, top, bot; int flat; } Extent;

static int input_at(const Nv2aXVsBatch *b, uint32_t i, float in[16][4])
{
    uint32_t k, r;
    for (k = 0, r = 0; r < 16; r++) {
        const Nv2aXVsInput *d;
        const Nv2aXVsStream *sm;
        const uint8_t *p;
        uint32_t n, j;
        float *o = in[r];
        o[0] = o[1] = o[2] = 0.0f; o[3] = 1.0f;
        if (!(b->input_mask >> r & 1u))
            continue;
        if (k >= b->ninputs)
            return 0;
        if (!b->nstreams) {
            memcpy(o, b->inputs + ((size_t)i * b->ninputs + k) * 4, 16);
            k++;
            continue;
        }
        d = &b->in[k++];
        if (d->stream >= b->nstreams)
            return 0;
        sm = &b->streams[d->stream];
        n = d->conv & 15u;
        if (n > 4) n = 4;
        {
            size_t at = (size_t)i * sm->stride + d->offset;
            if (at + 16 > sm->bytes) {      /* near the end: from a copy */
                static uint8_t tail[16];
                if (at >= sm->bytes)
                    return 0;
                memset(tail, 0, sizeof tail);
                memcpy(tail, (const uint8_t *)sm->data + at, sm->bytes - at);
                p = tail;
            } else
                p = (const uint8_t *)sm->data + at;
        }
        switch (d->conv >> 4) {
        case NV2A_XVS_FLOAT: memcpy(o, p, 4 * n); break;
        case NV2A_XVS_CONST: memcpy(o, p, 16); break;
        case NV2A_XVS_COLOR:
            o[0] = p[2] / 255.0f; o[1] = p[1] / 255.0f; o[2] = p[0] / 255.0f; o[3] = p[3] / 255.0f;
            break;
        case NV2A_XVS_UBYTE: for (j = 0; j < n; j++) o[j] = p[j] / 255.0f; break;
        case NV2A_XVS_SHORT: case NV2A_XVS_SHORT_NORM:
            for (j = 0; j < n; j++) {
                int16_t v;
                memcpy(&v, p + 2 * j, 2);
                o[j] = d->conv >> 4 == NV2A_XVS_SHORT ? (float)v : (float)v / 32767.0f;
            }
            break;
        default: break;                     /* packed normals: never a position */
        }
    }
    return 1;
}

#define LOOK 96                             /* vertices looked at in one draw */

static int program_extent(const Nv2aXVsBatch *b, Extent *e)
{
    uint32_t i, step = b->nverts > LOOK ? b->nverts / LOOK + 1 : 1;
    float w0 = 0.0f;
    e->lo = e->top = 1e30f; e->hi = e->bot = -1e30f; e->flat = 1;
    if (!b->nverts || !b->consts || !b->program)
        return 0;
    for (i = 0; i < b->nverts; i += step) {
        float in[16][4], pos[4];
        if (!input_at(b, i, in) || !nv2a_vsh_eval_pos(b->program, b->ninstr, b->consts,
                                                      (const float (*)[4])in, pos))
            return 0;
        if (!(isfinite(pos[0]) && isfinite(pos[3])) || !(pos[3] > 0.0f))
            return 0;
        if (i == 0)
            w0 = pos[3];
        else if (fabsf(pos[3] - w0) > 1e-4f * w0) {
            e->flat = 0;                    /* the 3D view: no need to go on */
            return 1;
        }
        if (pos[0] < e->lo) e->lo = pos[0];
        if (pos[0] > e->hi) e->hi = pos[0];
        if (pos[1] < e->top) e->top = pos[1];
        if (pos[1] > e->bot) e->bot = pos[1];
    }
    return 1;
}

/* ---- where it goes ------------------------------------------------------- */
/* Which way a piece of the HUD goes: with the pieces it touches or lies on,
 * or, the first of a group, by the third of the screen it is in. (Upstream
 * has a rule for a line of text in several draws only: a hint's box came apart,
 * its two ends at the screen's edges and its words over the left one.)
 * And upstream's rule for a menu over play: once a wide 2D draw comes after
 * HUD pieces were moved, nothing more moves in this frame. A 3D draw after
 * that means the game drew its scene again: start over. */
enum { SIDE_NONE, SIDE_MID, SIDE_LEFT, SIDE_RIGHT };
#define PIECES 256
static struct Piece { float lo, hi, top, bot, cl, cw; int side; } s_piece[PIECES];
static uint32_t s_hud_flip;
static int s_hud_menu, s_hud_moved, s_playing, s_pieces;

static void hud_reset(void) { s_hud_menu = s_hud_moved = s_pieces = 0; }

/* The game stopped: the pause menu in a campaign level. It draws no HUD and nothing 60% wide after its
 * background, so by the rules above its list went to the left edge and the objectives and the button hints to
 * the right one (seen on the console, 2026-12-12; desktop at 16:9, Outskirts). The tick counter holding for 6 flips
 * (at 60 frames a second it holds for 2) keeps every piece in the middle. A multiplayer game goes on behind
 * its menu: not covered. */
static uint32_t s_tick, s_tick_flip;
static int game_stopped(void) { return s_flip - s_tick_flip >= 6; }

/* A menu screen is open: the game's window manager (title update 1.5: 0x55C428; c_window_manager in
 * halo2-decompiled's include/unknown_234c64.h, GPL-3.0-or-later, whose function_148262 maps a channel and an
 * index to a window: read here from its lifted form, sub_0014AD9F) holds each window's current and next screen
 * at +8 and +0xC. Desktop, Outskirts: none in play, channel 5 window 4 under the pause menu and its settings
 * screen, none again after Resume. Covers the menus a multiplayer game goes on behind, which the stopped
 * tick does not. */
static int menu_open(void)
{
    static const struct { uint32_t va, size; int n; } ch[] = {
        { 0x55C454u, 0, 1 },        /* the default window */
        { 0x55C4BCu, 0x40, 5 },     /* channel 5 */
        { 0x55C5FCu, 0x38, 5 },     /* channel 3 */
        { 0x55C714u, 0x38, 5 },     /* channel 1 */
        { 0x55C82Cu, 0, 1 },        /* channel 0 */
        { 0x55C870u, 0, 1 },        /* channel 4 */
        { 0x55CA38u, 0, 1 },        /* channel 2 */
    };
    unsigned i;
    int k;
    for (i = 0; i < sizeof ch / sizeof ch[0]; i++)
        for (k = 0; k < ch[i].n; k++) {
            uint32_t w = ch[i].va + (uint32_t)k * ch[i].size;
            if (rd32(w + 8) || rd32(w + 12))
                return 1;
        }
    return 0;
}

static int hud_side(const Extent *e, float cl, float cw)
{
    float mid = (e->lo + e->hi) * 0.5f - cl;
    int side = SIDE_NONE, i;
    if (s_hud_flip != s_flip) {
        s_hud_flip = s_flip;
        s_playing = in_play() && !menu_open();
        hud_reset();
    }
    if (!s_hud || !s_playing || game_stopped())
        return SIDE_MID;
    if (e->hi - e->lo > cw * 0.6f) {
        if (s_hud_moved)
            s_hud_menu = 1;
        side = SIDE_MID;
    } else if (s_hud_menu)
        return SIDE_MID;
    for (i = s_pieces - 1; i >= 0 && side == SIDE_NONE; i--) {  /* the last one first: text runs on */
        const struct Piece *p = &s_piece[i];
        float over = fminf(e->bot, p->bot) - fmaxf(e->top, p->top);
        float high = fminf(e->bot - e->top, p->bot - p->top);
        float gap = fmaxf(e->lo, p->lo) - fminf(e->hi, p->hi);  /* across: < 0, they overlap */
        /* only within one area: in split screen the bar between the two views, drawn across the whole
         * screen, touches the right player's HUD and went with it to the screen's left edge (seen on the
         * console, 2026-12-20, co-op) */
        if (p->cl == cl && p->cw == cw && over >= 0.3f * high && over > 0.0f && gap <= (e->lo > p->lo ? 12.0f : 3.0f))
            side = p->side;
    }
    if (side == SIDE_NONE)
        side = mid < cw / 3.0f ? SIDE_LEFT : mid > cw * 2.0f / 3.0f ? SIDE_RIGHT : SIDE_MID;
    if (s_pieces < PIECES)
        s_piece[s_pieces++] = (struct Piece){ e->lo, e->hi, e->top, e->bot, cl, cw, side };
    if (side != SIDE_MID)
        s_hud_moved = 1;
    return side;
}

static void place(VkrDrawState *st, const Nv2aSurface *s, const Extent *e, int kind, uint32_t prog, const Nv2aTexture *t)
{
    float cl = (float)s->clip_x, cw = (float)s->width, cx = cl + cw * 0.5f;
    int side = SIDE_NONE;
    if (kind == WIDE_KEEP)
        return;
    if (kind != WIDE_SCOPE && e->hi - e->lo >= cw * 0.95f)
        side = -1;                          /* a fade, a full-screen effect: the whole width */
    else if (kind == WIDE_MARKER)
        cx = (e->lo + e->hi) * 0.5f;
    else if (kind == WIDE_NONE) {
        side = hud_side(e, cl, cw);
        if (side == SIDE_LEFT) cx = cl;
        else if (side == SIDE_RIGHT) cx = cl + cw;
    }
    if (kind == WIDE_SCOPE && cw > 600.0f)
        st->squeeze_all = SQUEEZE;          /* by the vertices: it reaches past the screen's edges */
    else if (side >= 0) {
        st->squeeze = SQUEEZE;
        st->squeeze_cx = cx;
    }
    if (s_log) {
        static uint64_t seen[2048];
        static int n;
        uint64_t key = (uint64_t)prog << 32 ^ (t ? t->offset : 0) ^ (uint32_t)(side + 2) << 4 ^ (uint32_t)kind;
        int i;
        for (i = 0; i < n && seen[i] != key; i++) {}
        if (i == n && n < 2048) {
            seen[n++] = key;
            fprintf(stderr, "[WIDE] flip %u state %u play %d: program %08X tex %08X fmt %02X %ux%u clip %g+%g x %.1f..%.1f y %.1f..%.1f kind %d side %d%s\n",
                    s_flip, game_state(), s_playing, prog, t ? t->offset : 0, t ? t->color : 0, t ? t->width : 0, t ? t->height : 0,
                    (double)cl, (double)cw, (double)e->lo, (double)e->hi, (double)e->top, (double)e->bot, kind, side, s_hud_menu ? " (menu)" : "");
        }
    }
}

/* Into the 640x480 screen with no depth test, or one that always passes and
 * writes nothing (the motion sensor's picture). */
static int may_be_2d(const Nv2aSurface *s, const Nv2aRenderState *rs)
{
    return s->clip_y + s->height <= 480 && s->clip_x + s->width <= 640 && s->width >= 320 && s->height >= 240
           && s->pitch >= 640 * 4
           && (!rs->depth_test_enable || (rs->depth_func == 0x207 && !rs->depth_write));
}

void h2nx_wide_program(VkrDrawState *st, const Nv2aSurface *s, const Nv2aXVsBatch *b)
{
    const Nv2aRenderState *rs = b->xb.state;
    Extent e;
    int k, kind = WIDE_NONE, flat2d;
    const Nv2aTexture *t = NULL;
    if (!h2nx_wide() || !s_2d || !rs || s->width < 320 || s->height < 240)
        return;
    if (s_hud_moved && s_hud_flip == s_flip && rs->depth_test_enable && rs->depth_write) {
        hud_reset();
        return;
    }
    flat2d = may_be_2d(s, rs);
    if (!flat2d)
        return;
    for (k = 0; k < 4; k++)
        if (b->xb.tex_valid[k] && !b->xb.tex_cube[k]) {
            int tk = texture_kind(&b->xb.tex[k]);
            if (!t) t = &b->xb.tex[k];
            if (tk > kind) kind = tk;
        }
    if (!program_extent(b, &e) || !e.flat)
        return;
    /* A lens flare: added to the picture, through a program of four inputs
     * (the HUD's and the menus' have three; read off Metropolis' frames). The
     * table knows the flares' own textures, not a flare's small stand-in
     * while its texture is still being read from the card. */
    if (kind == WIDE_NONE && b->ninputs == 4 && rs->blend_enable && rs->blend_dst == 1)
        kind = WIDE_MARKER;
    place(st, s, &e, kind, b->program[0][1] ^ b->program[0][2] ^ b->ninstr << 24, t);
}

void h2nx_wide_vertices(VkrDrawState *st, const Nv2aSurface *s, const Nv2aRenderState *rs,
                        const Nv2aTexture *tex, const VkrVertex *v, uint32_t n)
{
    Extent e = { 1e30f, -1e30f, 1e30f, -1e30f, 1 };
    uint32_t i;
    if (!h2nx_wide() || !s_2d || !rs || !n || !may_be_2d(s, rs))
        return;
    for (i = 0; i < n; i++) {
        if (fabsf(v[i].pos[3] - v[0].pos[3]) > 1e-4f * fabsf(v[0].pos[3]))
            return;
        if (v[i].pos[0] < e.lo) e.lo = v[i].pos[0];
        if (v[i].pos[0] > e.hi) e.hi = v[i].pos[0];
        if (v[i].pos[1] < e.top) e.top = v[i].pos[1];
        if (v[i].pos[1] > e.bot) e.bot = v[i].pos[1];
    }
    place(st, s, &e, tex ? texture_kind(tex) : WIDE_NONE, 0, tex);
}

/* ---- the open sea --------------------------------------------------------
 * One grid of vertices before the camera, laid out for the 4:3 view (upstream,
 * d3d11_backend.c water_widen): made a third wider, or it ends before the
 * screen's sides. Known by its size and its program: one input, c[170] and
 * c[171] (the grid), c[50..52] (where it lies), c[21] and c[25]. */
const float (*h2nx_wide_water(const Nv2aXVsBatch *b))[4]
{
    static float k[192][4];
    uint32_t s, used[6] = { 0 };
    if (!h2nx_wide() || (b->nindices != 8064 && b->nindices != 8568) || b->ninputs != 1 || !b->consts)
        return NULL;
    for (s = 0; s < b->ninstr; s++)
        switch (b->program[s][1] >> 13 & 0xFFu) {
        case 170: used[0] = 1; break;
        case 171: used[1] = 1; break;
        case 50: used[2] = 1; break;
        case 52: used[3] = 1; break;
        case 21: used[4] = 1; break;
        case 25: used[5] = 1; break;
        default: break;
        }
    if (!(used[0] && used[1] && used[2] && used[3] && used[4] && used[5]))
        return NULL;
    memcpy(k, b->consts, sizeof k);
    k[170][1] /= SQUEEZE;
    return (const float (*)[4])k;
}

void h2nx_wide_flip(void)
{
    uint32_t tick = rd32(0x4F2C5Cu);        /* the game's tick counter (h2_interp.c GAME_TICK_COUNTER) */
    s_flip++;
    if (tick != s_tick) {
        s_tick = tick;
        s_tick_flip = s_flip;
    }
    if (h2nx_wide())    /* the game's own widescreen leaves its menus' 3D view at 4:3 */
        g_h2_wide_fov = game_state() == 3 ? 1.0f / SQUEEZE : 1.0f;
}
