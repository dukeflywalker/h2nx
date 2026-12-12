/*
 * nx_render_thread.c -- the Vulkan back end on a thread of its own.
 *
 * The executor (EXEC) reads the pushbuffer, keeps the NV2A's state and turns
 * each batch into a call of the back end (nv2a_backend.h, nv2a_backend_ext.h);
 * the back end (nx_vk_backend.c) then works out the pipeline, the textures and
 * the uniforms and records the Vulkan draw. The two are about equal halves of
 * a thread that filled a core by itself in heavy fights (console run 60: 95%,
 * the game thread at 80%). Here the second half runs on a thread RENDER:
 * EXEC packs each call with everything it points to that EXEC will overwrite
 * -- the state, the program and the constants where they changed, the indices,
 * vertices that are not in guest memory -- into a ring, and goes on.
 *
 * What the title can see of the GPU's progress goes through the ring too, so
 * that it comes after the draws before it: the fence's semaphore word, D3D's
 * kick latch (PGRAPH 0x400B10), its wake-up method, visibility reports. The
 * title may reuse a vertex buffer or a texture once its fence says the GPU is
 * past it, and RENDER reads those from guest memory. DMA_GET stays EXEC's: it
 * is the fetch pointer, ahead of the drawing on the console as well.
 *
 * RECOMP_RENDER_THREAD: 1 on (the Switch's default), 0 off (the desktop's).
 * On the desktop, where the window shows guest memory, EXEC waits for RENDER
 * at each flip.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>

#include "kernel/guest_ptr.h"           /* XBOX_HOST */
#include <kernel/nv2a_backend.h>
#include <kernel/nv2a_backend_ext.h>
#include <kernel/nv2a_combiner.h>
#include <kernel/nv2a_vsh_interp.h>
#include "platform/win32_compat.h"      /* CreateThread */
#include "nx.h"
#include "nx_render_thread.h"

void nv2a_pb_set_ordered_store(void (*store)(volatile uint32_t *p, uint32_t v));  /* nv2a_pb_exec.c */
int nv2a_vsh_take_dirty_constants(uint32_t *lo, uint32_t *hi);                    /* nv2a_vsh_interp.c */
uint32_t nv2a_vsh_program_revision(void);

#define RING_BYTES (16u << 20)
#define ALIGN16(n) (((uint32_t)(n) + 15u) & ~15u)

enum { OP_SKIP, OP_DRAW, OP_XDRAW, OP_BDRAW, OP_CLEAR, OP_READBACK, OP_FLIP, OP_ZPASS, OP_ZREPORT, OP_STORE,
       OP_NOTIFY };
typedef struct { uint32_t size, op, a, b; } Cmd;                /* 16 bytes, then the rest of the command */

static const Nv2aBackend *s_be;
static const Nv2aBackendExt *s_bex;
static void (*s_zpass_write)(uint32_t va, uint64_t stamp, uint32_t count);
static int (*s_notify)(uint32_t value);
static int s_on = -1;

static uint8_t *s_ring;
static uint64_t s_head, s_tail;         /* bytes put in, taken out; published */
static uint64_t s_w;                    /* EXEC's: put in, not yet published */
static int s_sleeping;                  /* RENDER waits on s_cond */
static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cond = PTHREAD_COND_INITIALIZER;
static uint32_t s_flips_in, s_flips_out;

/* ---- the state a command brings (read by the back end on RENDER) --------- */

/* The NV097 registers nx_vk_backend.c asks for by number. */
static const uint16_t k_reg[] = { 0x0208, 0x0308, 0x039C, 0x03A0, 0x0338, 0x0384, 0x0388, 0x0290, 0x1D78,
                                  0x0394, 0x0398, 0x1B0C, 0x1B4C, 0x1B8C, 0x1BCC };
enum { NREG = sizeof k_reg / sizeof k_reg[0] };
typedef struct { uint32_t reg[NREG]; uint32_t prog_rev; uint32_t rect[4]; uint32_t rect_ok; } Ctx;
static const Ctx *s_ctx;                /* NULL: the caller is EXEC, with the executor's own state */

uint32_t be_reg(uint32_t method)
{
    uint32_t i;
    if (!s_ctx)
        return nv2a_backend_reg(method);
    for (i = 0; i < NREG; i++)
        if (k_reg[i] == method)
            return s_ctx->reg[i];
    {
        static int said;
        if (!said++)
            fprintf(stderr, "[RENDER] register %04X is not among those a draw brings (nx_render_thread.c k_reg)\n", method);
    }
    return 0;
}

int be_clear_rect(uint32_t r[4])
{
    if (!s_ctx)
        return nv2a_backend_clear_rect(r);
    memcpy(r, s_ctx->rect, sizeof s_ctx->rect);
    return (int)s_ctx->rect_ok;
}

uint32_t be_prog_rev(void) { return s_ctx ? s_ctx->prog_rev : nv2a_vsh_program_revision(); }

static void ctx_fill(Ctx *c)
{
    uint32_t i;
    for (i = 0; i < NREG; i++)
        c->reg[i] = nv2a_backend_reg(k_reg[i]);
    c->prog_rev = nv2a_vsh_program_revision();
    c->rect_ok = (uint32_t)nv2a_backend_clear_rect(c->rect);
}

/* ---- EXEC's side --------------------------------------------------------- */

static void nap_us(long us)
{
    struct timespec ts = { 0, us * 1000 };
    nanosleep(&ts, NULL);
}

/* Room for a command of `size` bytes in one piece (size <= RING_BYTES / 2). */
static void *put(uint32_t size, uint32_t op)
{
    uint32_t at = (uint32_t)(s_w % RING_BYTES), need = size, spins = 0;
    Cmd *c;
    if (RING_BYTES - at < size)
        need += RING_BYTES - at;
    while (RING_BYTES - (s_w - __atomic_load_n(&s_tail, __ATOMIC_ACQUIRE)) < need) {
        if (spins++ < 64) sched_yield(); else nap_us(50);
    }
    if (need != size) {                 /* to the ring's start */
        c = (Cmd *)(s_ring + at);
        c->size = RING_BYTES - at;
        c->op = OP_SKIP;
        s_w += c->size;
        at = 0;
    }
    c = (Cmd *)(s_ring + at);
    c->size = size;
    c->op = op;
    c->a = c->b = 0;
    return c;
}

static void publish(uint32_t size)
{
    s_w += size;
    __atomic_store_n(&s_head, s_w, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s_sleeping, __ATOMIC_SEQ_CST)) {
        pthread_mutex_lock(&s_mu);
        pthread_cond_signal(&s_cond);
        pthread_mutex_unlock(&s_mu);
    }
}

/* Until RENDER has done everything put in. */
static void drain(void)
{
    uint32_t spins = 0;
    while (__atomic_load_n(&s_tail, __ATOMIC_ACQUIRE) != s_w) {
        if (spins++ < 256) sched_yield(); else nap_us(50);
    }
}

typedef struct {
    Cmd h;
    Ctx ctx;
    Nv2aSurface s;
    Nv2aRenderState rs;
    Nv2aCombiner rc;
    uint32_t has_rc, prog_bytes, const_lo, const_n;
    uint32_t at_prog, at_const, at_idx, at_in, at_stream[NV2A_XVS_MAX_STREAMS];   /* bytes from h; 0: none */
    Nv2aXVsBatch b;
} DrawCmd;

static int rt_draw_vsh(const Nv2aSurface *s, const Nv2aXVsBatch *b)
{
    static uint32_t sent_rev;
    static int sent;
    uint32_t size, lo = 0, hi = 0, k, at, rev = nv2a_vsh_program_revision(), prog = 0;
    DrawCmd *c;
    if (!h2nx_be_takes(b))
        return 0;
    if (!sent || rev != sent_rev)
        prog = b->ninstr * 16;
    nv2a_vsh_take_dirty_constants(&lo, &hi);
    if (hi < lo)
        hi = lo;
    size = ALIGN16(sizeof *c) + ALIGN16(prog) + (hi - lo) * 16 + ALIGN16(b->nindices * 4);
    for (k = 0; k < b->nstreams; k++)
        if (!b->streams[k].guest)
            size += ALIGN16(b->streams[k].bytes);
    if (!b->nstreams)
        size += b->nverts * b->ninputs * 16;
    if (size > RING_BYTES / 2) {
        static int said;
        if (!said++)
            fprintf(stderr, "[RENDER] a draw of %u bytes left out\n", size);
        return 1;                       /* 65536 indices and their vertices come to far less */
    }
    c = (DrawCmd *)put(size, OP_DRAW);
    ctx_fill(&c->ctx);
    c->s = *s;
    c->rs = *b->xb.state;
    c->has_rc = b->xb.rc != NULL;
    if (b->xb.rc)
        c->rc = *b->xb.rc;
    c->b = *b;
    at = ALIGN16(sizeof *c);
    c->prog_bytes = prog;
    c->at_prog = at;
    if (prog) {
        memcpy((uint8_t *)c + at, b->program, prog);
        at += ALIGN16(prog);
        sent_rev = rev;
        sent = 1;
    }
    c->const_lo = lo;
    c->const_n = hi - lo;
    c->at_const = at;
    memcpy((uint8_t *)c + at, b->consts + lo, (size_t)(hi - lo) * 16);
    at += (hi - lo) * 16;
    c->at_idx = at;
    memcpy((uint8_t *)c + at, b->indices, (size_t)b->nindices * 4);
    at += ALIGN16(b->nindices * 4);
    for (k = 0; k < b->nstreams; k++) {
        c->at_stream[k] = 0;
        if (b->streams[k].guest)
            continue;
        c->at_stream[k] = at;
        memcpy((uint8_t *)c + at, b->streams[k].data, b->streams[k].bytes);
        at += ALIGN16(b->streams[k].bytes);
    }
    c->at_in = 0;
    if (!b->nstreams) {
        c->at_in = at;
        memcpy((uint8_t *)c + at, b->inputs, (size_t)b->nverts * b->ninputs * 16);
    }
    publish(size);
    return 1;
}

typedef struct {
    Cmd h;
    Ctx ctx;
    Nv2aSurface s;
    Nv2aRenderState rs;
    Nv2aCombiner rc;
    uint32_t has_rc;
    Nv2aXBatch b;
} XDrawCmd;

static void rt_xdraw(const Nv2aSurface *s, const Nv2aXBatch *b)
{
    uint32_t bytes = b->count * (uint32_t)sizeof *b->vertices, size = ALIGN16(sizeof(XDrawCmd)) + ALIGN16(bytes);
    XDrawCmd *c;
    if (size > RING_BYTES / 2)
        return;
    c = (XDrawCmd *)put(size, OP_XDRAW);
    ctx_fill(&c->ctx);
    c->s = *s;
    c->rs = *b->state;
    c->has_rc = b->rc != NULL;
    if (b->rc)
        c->rc = *b->rc;
    c->b = *b;
    memcpy((uint8_t *)c + ALIGN16(sizeof *c), b->vertices, bytes);
    publish(size);
}

typedef struct {
    Cmd h;
    Ctx ctx;
    Nv2aSurface s;
    Nv2aRenderState rs;
    Nv2aTexture t;
    uint32_t has_t;
    Nv2aBatch b;
} BDrawCmd;

static void rt_draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    uint32_t bytes = b->count * (uint32_t)sizeof *b->vertices, size = ALIGN16(sizeof(BDrawCmd)) + ALIGN16(bytes);
    BDrawCmd *c;
    if (size > RING_BYTES / 2)
        return;
    c = (BDrawCmd *)put(size, OP_BDRAW);
    ctx_fill(&c->ctx);
    c->s = *s;
    c->rs = *b->state;
    c->has_t = b->texture != NULL;
    if (b->texture)
        c->t = *b->texture;
    c->b = *b;
    memcpy((uint8_t *)c + ALIGN16(sizeof *c), b->vertices, bytes);
    publish(size);
}

typedef struct {
    Cmd h;
    Ctx ctx;
    Nv2aSurface s;
    Nv2aRenderState rs;
    uint32_t has_rs, flags, argb, zstencil;
} ClearCmd;

static void rt_clear(const Nv2aSurface *s, const Nv2aRenderState *rs, uint32_t flags, uint32_t argb, uint32_t zstencil)
{
    uint32_t size = ALIGN16(sizeof(ClearCmd));
    ClearCmd *c = (ClearCmd *)put(size, OP_CLEAR);
    ctx_fill(&c->ctx);
    c->s = *s;
    c->has_rs = rs != NULL;
    if (rs)
        c->rs = *rs;
    c->flags = flags; c->argb = argb; c->zstencil = zstencil;
    publish(size);
}

static void put_small(uint32_t op, uint32_t a, uint32_t b)
{
    Cmd *c = (Cmd *)put(sizeof *c, op);
    c->a = a; c->b = b;
    publish(sizeof *c);
}

static int rt_readback(uint32_t color_va)
{
    put_small(OP_READBACK, color_va, 0);
#if !defined(__SWITCH__)
    drain();                            /* the window shows it from guest memory next */
#endif
    return 1;
}

/* One finished frame may wait in the ring, no more: the title's own fences
 * hold it back before that, as a rule. */
static void rt_flip(void)
{
    uint32_t spins = 0;
    put_small(OP_FLIP, 0, 0);
    s_flips_in++;
#if defined(__SWITCH__)
    {
        extern void h2nx_lat_queued(void);      /* nx_vk_backend.c, H2NX_LAT */
        h2nx_lat_queued();
    }
#endif
    while (s_flips_in - __atomic_load_n(&s_flips_out, __ATOMIC_ACQUIRE) > 1) {
        if (spins++ < 64) sched_yield(); else nap_us(100);
    }
}

static void rt_zpass(int op) { put_small(OP_ZPASS, (uint32_t)op, 0); }
static uint32_t rt_zpass_count(void) { return 0x10000; }

static int rt_zpass_report(uint32_t va, uint64_t stamp)
{
    struct { Cmd h; uint64_t stamp, pad; } *c = put(32, OP_ZREPORT);
    c->h.a = va;
    c->stamp = stamp;
    publish(32);
    return 1;
}

static int rt_raw_ok(void) { return s_bex->vsh_raw_ok(); }

/* A word of guest memory or of a register, in order with the draws. */
void h2nx_rt_store(volatile uint32_t *p, uint32_t value)
{
    struct { Cmd h; uint64_t p, pad; } *c = put(32, OP_STORE);
    c->h.a = value;
    c->p = (uint64_t)(uintptr_t)p;
    publish(32);
}

void h2nx_rt_notify(uint32_t value) { put_small(OP_NOTIFY, value, 0); }

int h2nx_rt_on(void) { return s_on > 0; }

/* ---- RENDER's side ------------------------------------------------------- */

static uint32_t s_prog[136][4];         /* the program and the constants as of the command being done */
static float s_consts[192][4];

static void run_one(Cmd *h)
{
    switch (h->op) {
    case OP_DRAW: {
        DrawCmd *c = (DrawCmd *)h;
        uint8_t *p = (uint8_t *)c;
        uint32_t k;
        if (c->prog_bytes)
            memcpy(s_prog, p + c->at_prog, c->prog_bytes);
        memcpy(s_consts + c->const_lo, p + c->at_const, (size_t)c->const_n * 16);
        c->b.xb.state = &c->rs;
        c->b.xb.rc = c->has_rc ? &c->rc : NULL;
        c->b.program = (const uint32_t (*)[4])s_prog;
        c->b.consts = (const float (*)[4])s_consts;
        c->b.indices = (const uint32_t *)(p + c->at_idx);
        c->b.inputs = c->at_in ? (const float *)(p + c->at_in) : NULL;
        for (k = 0; k < c->b.nstreams; k++)
            if (c->at_stream[k])
                c->b.streams[k].data = p + c->at_stream[k];
        s_ctx = &c->ctx;
        s_bex->draw_vsh(&c->s, &c->b);
        break;
    }
    case OP_XDRAW: {
        XDrawCmd *c = (XDrawCmd *)h;
        c->b.vertices = (const Nv2aXVertex *)((uint8_t *)c + ALIGN16(sizeof *c));
        c->b.state = &c->rs;
        c->b.rc = c->has_rc ? &c->rc : NULL;
        s_ctx = &c->ctx;
        s_bex->draw(&c->s, &c->b);
        break;
    }
    case OP_BDRAW: {
        BDrawCmd *c = (BDrawCmd *)h;
        c->b.vertices = (const Nv2aVertex *)((uint8_t *)c + ALIGN16(sizeof *c));
        c->b.state = &c->rs;
        c->b.texture = c->has_t ? &c->t : NULL;
        s_ctx = &c->ctx;
        s_be->draw(&c->s, &c->b);
        break;
    }
    case OP_CLEAR: {
        ClearCmd *c = (ClearCmd *)h;
        s_ctx = &c->ctx;
        s_be->clear(&c->s, c->has_rs ? &c->rs : NULL, c->flags, c->argb, c->zstencil);
        break;
    }
    case OP_READBACK:
        s_bex->readback(h->a);
        break;
    case OP_FLIP:
        s_be->flip();
        __atomic_fetch_add(&s_flips_out, 1u, __ATOMIC_RELEASE);
        break;
    case OP_ZPASS:
        s_bex->zpass((int)h->a);
        break;
    case OP_ZREPORT: {
        uint64_t stamp = *(uint64_t *)(void *)(h + 1);
        if (!s_bex->zpass_report(h->a, stamp))
            s_zpass_write(h->a, stamp, s_bex->zpass_count());
        break;
    }
    case OP_STORE:
        __atomic_store_n((uint32_t *)(uintptr_t)*(uint64_t *)(void *)(h + 1), h->a, __ATOMIC_SEQ_CST);
        break;
    case OP_NOTIFY:
        s_notify(h->a);
        break;
    default:                            /* OP_SKIP */
        break;
    }
}

static DWORD WINAPI render_thread(LPVOID unused)
{
    uint64_t t = 0;
    uint32_t n = 0;
    (void)unused;
#if defined(__SWITCH__)
    {
        extern void xbox_switch_thread_core(int ideal);      /* win32_compat.c */
        extern void xbox_nx_thread_name(const char *name);
        xbox_switch_thread_core(1);
        xbox_nx_thread_name("RENDER");
    }
#endif
    for (;;) {
        uint32_t spins;
        for (spins = 0; spins < 32 && __atomic_load_n(&s_head, __ATOMIC_ACQUIRE) == t; spins++)
            sched_yield();
        if (__atomic_load_n(&s_head, __ATOMIC_ACQUIRE) == t) {
            s_bex->poll();              /* visibility reports that are done */
            pthread_mutex_lock(&s_mu);
            __atomic_store_n(&s_sleeping, 1, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&s_head, __ATOMIC_SEQ_CST) == t) {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 1000000;
                if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
                pthread_cond_timedwait(&s_cond, &s_mu, &ts);
            }
            __atomic_store_n(&s_sleeping, 0, __ATOMIC_SEQ_CST);
            pthread_mutex_unlock(&s_mu);
            continue;
        }
        while (__atomic_load_n(&s_head, __ATOMIC_ACQUIRE) != t) {
            Cmd *h = (Cmd *)(s_ring + t % RING_BYTES);
            run_one(h);
            t += h->size;
            __atomic_store_n(&s_tail, t, __ATOMIC_RELEASE);
            if ((++n & 63u) == 0)
                s_bex->poll();
        }
    }
    return 0;
}

static void rt_poll(void) { }

static const Nv2aBackend k_rt = { rt_clear, rt_draw, rt_flip };
static const Nv2aBackendExt k_rt_ext = {
    .draw = rt_xdraw,
    .draw_vsh = rt_draw_vsh,
    .readback = rt_readback,
    .zpass = rt_zpass,
    .zpass_count = rt_zpass_count,
    .zpass_report = rt_zpass_report,
    .vsh_raw_ok = rt_raw_ok,
    .poll = rt_poll,
};

/* Registers the back end: itself, or RENDER's side of it. */
void h2nx_rt_install(const Nv2aBackend *be, const Nv2aBackendExt *bex,
                     void (*zpass_write)(uint32_t, uint64_t, uint32_t), int (*notify)(uint32_t))
{
    const char *e = getenv("RECOMP_RENDER_THREAD");
#if defined(__SWITCH__)
    s_on = !(e && *e == '0');
#else
    s_on = e && *e == '1';
#endif
    s_be = be;
    s_bex = bex;
    s_zpass_write = zpass_write;
    s_notify = notify;
    if (s_on) {
        uint32_t lo, hi;
        HANDLE th = NULL;
        s_ring = (uint8_t *)aligned_alloc(64, RING_BYTES);
        (void)nv2a_vsh_take_dirty_constants(&lo, &hi);  /* (they start all dirty: taken again at the first draw) */
        nv2a_vsh_set_constant(0, nv2a_vsh_constant(0));
        nv2a_vsh_set_constant(191, nv2a_vsh_constant(191));
        if (s_ring)
            th = CreateThread(NULL, 1u << 20, render_thread, NULL, 0, NULL);
        if (!th)
            s_on = 0;
        else
            CloseHandle(th);
    }
    nv2a_backend_register(s_on ? &k_rt : be);
    nv2a_backend_ext_register(s_on ? &k_rt_ext : bex);
    if (s_on)
        nv2a_pb_set_ordered_store(h2nx_rt_store);
    fprintf(stderr, "[RENDER] the Vulkan back end runs on %s (RECOMP_RENDER_THREAD)\n",
            s_on ? "a thread of its own" : "the executor's thread");
}
