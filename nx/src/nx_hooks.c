/*
 * nx_hooks.c -- the hooks upstream's hand edits call from the lifted code
 * (halo2-native-tu15/analysis/apply-gen-patches.py), in their "feature off"
 * form: the game's own behaviour.
 *
 * Each body is what the upstream function does when its feature is off,
 * checked against upstream's source (dalves408/halo2-recomp, GPL-3.0):
 *
 *   h2_coop_*       src/h2_coop.c    System Link co-op (lockstep), off: every hook
 *                                    returns its pass-through value and changes nothing.
 *   h2_interp_*,    src/h2_interp.c  smooth motion, field of view, centred crosshair,
 *   h2_view_*                        widescreen cutscenes: at the defaults (no smoothing,
 *                                    70 degrees, crosshair as the game places it, 4:3)
 *                                    none of them writes guest memory.
 *   mouse           src/h2_mouse.c   mouse aim (PC only).
 *   h2_diag_screen  src/h2_diag.c    a log line per screen (diagnostics).
 *   account         src/h2_account.c Insignia account recovery (PC only).
 *
 * Signatures follow upstream's definitions, which match the prototypes the
 * hand edits put in the generated files.
 */
#include <stddef.h>
#include "kernel/guest_ptr.h"   /* XBOX_HOST */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nx.h"

extern ptrdiff_t g_xbox_mem_offset;

/* ── widescreen (src/settings.c) ───────────────────────────────
 * Hand edit 7 multiplies the view's aspect by g_h2_wide_fov: 1 keeps 4:3.
 * The 16:10 hand edit replaces the game's multiply by the float at 0x46A514
 * with g_h2_ws_aspect_mul; h2nx_hooks_boot() copies the game's own value in. */
float g_h2_wide_fov = 1.0f;
float g_h2_ws_aspect_mul = 4.0f / 3.0f;

void h2nx_hooks_boot(void)
{
    float f;
    memcpy(&f, (const void *)((uintptr_t)XBOX_HOST(0x46A514u)), sizeof f);
    if (f > 0.1f && f < 10.0f)
        g_h2_ws_aspect_mul = f;
    fprintf(stderr, "[BOOT] widescreen multiplier %.6f (the game's own, 0x46A514)\n", (double)g_h2_ws_aspect_mul);
}

/* ── text ──────────────────────────────────────────────────────
 * The game has written a letter into its glyph cache, whose texels are at
 * `va` (hand edit 36, at the end of sub_0001F5A0): the renderer looks at that
 * texture again (nx_vk_backend.c, glyph_tex). Release: the letter's texels
 * are in memory before the count that says so. */
uint32_t g_h2_glyph_va, g_h2_glyphs;

void h2_glyph_written(uint32_t va)
{
    __atomic_store_n(&g_h2_glyph_va, va, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_h2_glyphs, 1, __ATOMIC_RELEASE);
}

/* Downloaded content (map packs) is not supported yet: nothing to re-sign
 * (upstream: src/h2_content.c). */
void h2nx_content_sign(void)
{
}

/* ── co-op (src/h2_coop.c), off ────────────────────────────── */
uint32_t h2_coop_world_type(uint32_t type, int becoming_host) { (void)becoming_host; return type; }
int h2_coop_allow_players(uint32_t total, uint32_t local) { (void)total; (void)local; return 0; }
int h2_coop_tick_gate(uint32_t game) { (void)game; return 0; }
int h2_coop_main_action(int k) { (void)k; return 0; }
int h2_coop_machine_ready(uint32_t address) { (void)address; return 0; }
int h2_coop_keep_line_length(void) { return 0; }
uint32_t h2_coop_tick_cap(uint32_t ticks) { return ticks; }
int h2_coop_stream_send(uint32_t header, uint32_t type, uint32_t size) { (void)header; (void)type; (void)size; return 0; }
uint32_t h2_coop_net_heap(uint32_t size) { return size; }
int h2_coop_hold_early(void) { return 0; }
int h2_coop_hold_ticks(uint32_t world, uint32_t ready_view) { (void)world; (void)ready_view; return 0; }
int h2_coop_net_memory(uint32_t options) { (void)options; return 0; }
int h2_coop_defer_start(uint32_t session, uint32_t obj, uint32_t arg) { (void)session; (void)obj; (void)arg; return 0; }
int h2_coop_hold_start(uint32_t session) { (void)session; return 0; }
int h2_coop_allow_machines(uint32_t machines) { (void)machines; return 0; }

void h2_coop_trace(const char *what, uint32_t a, uint32_t b, uint32_t ret) { (void)what; (void)a; (void)b; (void)ret; }
void h2_coop_sim_update(uint32_t update) { (void)update; }
void h2_coop_sync_build(uint32_t view, uint32_t update) { (void)view; (void)update; }
void h2_coop_sync_encode(uint32_t update) { (void)update; }
void h2_coop_sync_decode(uint32_t update) { (void)update; }
void h2_coop_voice_seed(int enter) { (void)enter; }
void h2_coop_scratch_clear(uint32_t address) { (void)address; }
void h2_coop_tick_begin(void) {}
void h2_coop_tick_end(void) {}
void h2_coop_hs_call(uint32_t fn, uint32_t thread, uint32_t sleep_after) { (void)fn; (void)thread; (void)sleep_after; }
void h2_coop_game_tick(uint32_t tick, uint32_t flag, uint32_t time, uint32_t seed)
{ (void)tick; (void)flag; (void)time; (void)seed; }
void h2_coop_view_state(uint32_t view, uint32_t state) { (void)view; (void)state; }
void h2_coop_note_decoder(uint32_t fn) { (void)fn; }
void h2_coop_decode_failed(void) {}
void h2_coop_watch(int id, const char *what, uint32_t a, uint32_t b, uint32_t c)
{ (void)id; (void)what; (void)a; (void)b; (void)c; }
void h2_coop_count(int idx, const char *name) { (void)idx; (void)name; }
void h2_coop_tick(const char *what) { (void)what; }
void h2_coop_send(uint32_t peer, uint32_t type, uint32_t size) { (void)peer; (void)type; (void)size; }
void h2_coop_send_peer(uint32_t type, uint32_t state, uint32_t channel) { (void)type; (void)state; (void)channel; }
void h2_coop_recv(uint32_t type) { (void)type; }
void h2_coop_backtrace(const char *what, uint32_t a, uint32_t sp) { (void)what; (void)a; (void)sp; }
void h2_coop_world_set(uint32_t type) { (void)type; }
void h2_coop_options(uint32_t va) { (void)va; }

/* The cap on cloth resets is in the generated code itself (hand edit "intro-skip cloth hang");
 * this is only its log line, as upstream. */
void h2_cloth_reset_capped(uint32_t index)
{
    static int count;
    if (count++ < 8)
        fprintf(stderr, "[CLOTH] cloth %08X still stretched after resets, stopped retrying\n", index);
}

/* ── smooth motion (src/h2_interp.c is built in): what it asks of the PC program ── */
void halo2_cutscene_view(float amount) { (void)amount; }
void halo2_gpu_set_blur_near(float units) { (void)units; }
int g_h2_in_live;
void h2_diag_frame(void) {}

/* ── diagnostics, mouse, account ───────────────────────────── */
/* H2NX_SCREEN_LOG=1 (tests, scripts/menu-check.sh): a line per menu screen made, its id */
void h2_diag_screen(uint32_t id, uint32_t arg2)
{
    static int on = -1;
    (void)arg2;
    if (on < 0)
        on = getenv("H2NX_SCREEN_LOG") && *getenv("H2NX_SCREEN_LOG") == '1';
    if (on)
        fprintf(stderr, "[SCREEN] %u\n", (unsigned)id);
}
void h2_mouse_live_menu(int live) { (void)live; }
void sub_0018A300_enter(void) {}
void (*h2_account_kernel_override(uint32_t xbox_va))(void) { (void)xbox_va; return NULL; }

/* h2nx: the D3D library's wait for push-buffer room (sub_00404A50, patch 16 of apply-gen-patches.py) looks at
 * the read pointer in a tight loop. Every 64th look in a row the thread sleeps 50 microseconds, so the threads
 * that move the pointer (the executor, the renderer) can have its core. H2NX_PB_WAIT=0: the loop as lifted. */
#include <stdlib.h>
#include <time.h>
void h2_pb_room_wait(void)
{
    static int on = -1;
    static unsigned looks;
    if (on < 0)
        on = !(getenv("H2NX_PB_WAIT") && getenv("H2NX_PB_WAIT")[0] == '0');
    if (on && (++looks & 63u) == 0) {
        struct timespec t = { 0, 50000 };
        nanosleep(&t, NULL);
    }
}
