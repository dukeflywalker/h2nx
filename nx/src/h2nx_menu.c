/* The in-game h2nx Settings page and its entry on the main menu's Settings
 * screen (docs/superpowers/specs/2026-12-18-in-game-settings-menu-design.md).
 *
 * The Settings list (decomp c_class_232671, 1.5 addresses) gets a third item
 * through a hand edit of its constructor (apply-gen-patches.py 38), and its
 * row-text (v20) and choose (handle_item) functions come here through
 * recomp_lookup_manual. Rows 0 and 1 go to the game's own functions. Each
 * function here is called as the game calls the one it replaces: the return
 * address at [esp], thiscall (ecx = the list), two stack arguments, `ret 8`.
 * The page is the game's own Controller Settings screen (id 0x27: a title and
 * rows of a name and a value) with its list marked as the page's: a hand
 * edit of the list's constructor (apply-gen-patches.py 39) asks
 * h2nx_ctrl_list_rows, and the list's row text, choose and event functions
 * come here and go to the game's own for any other list. Left and right (and
 * A) change the focused row's value; each change is saved at once, and the
 * display and pad code read it at once (h2nx_settings_switch; the text
 * language at the next start). B goes back to Settings, as from any screen.
 * The pause menu's Settings list (decomp c_mp_controller_settings_game_list, in the campaign and in
 * multiplayer) gets a seventh item the same way (hand edits 41 and 42), opening the same page.
 * H2NX_MENU=0: the game's own items. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "recomp_types.h"
#include "kernel/guest_ptr.h"
#include "h2nx_guest.h"
#include "h2nx_picture.h"
#include "h2nx_settings.h"

#define VA_FIND_CHILD   0x002357D5u   /* c_class_1a2c81::find_child(type, index, recursive), thiscall */
#define VA_FOCUSED      0x00255781u   /* c_class_1474e8::get_focused_datum, the list in eax */
#define VA_OPEN_CH5     0x0014CA5Bu   /* window_manager_open_channel_5_screen(user_flags, load_proc), stdcall */
#define VA_CTRL_LOAD    0x002C13F4u   /* the Controller Settings screen's load proc (retail 0x2b7714) */
#define CTRL_LIST_VT    0x00469750u   /* c_controller_settings_edit_list's table */
#define VA_POOL_NEW     0x0016E6A0u   /* a record from a pool (the pool in edx): its datum index in eax */
#define INGAME_ITEM     6             /* the h2nx Settings item of the pause menu's Settings list */
#define INGAME_LIST_VT  0x00467AD0u   /* that list's (c_mp_controller_settings_game_list) table */
#define INGAME_ROWS     6             /* the game's own items of it */
#define PAUSE_ITEM      4             /* the h2nx Settings item of the campaign pause menu's list: Quit's place */
#define PAUSE_QUIT      5             /* Quit, moved down one (the game's item 4) */
#define PAUSE_SETTINGS  3             /* that list's Controller Settings item (decomp e_pause_game_item) */
#define VA_INGAME_LOAD  0x00238886u   /* the in-game Settings screen's load proc (retail 0x231db5) */
#define SETTINGS_LIST_VT 0x00467508u  /* the Settings list's (c_class_232671) table */
#define SCREEN_TITLE    0x80          /* a screen's title text widget (c_class_1473c9::title) */
#define VA_PANE_TEXT    0x00236466u   /* function_22f9bf(index, s_text_block *), the screen in ebx, ret 8: a
                                       * screen's text made from its layout record, added to the screen */
#define VA_SCREEN_DEF   0x00236318u   /* function_22f871: a screen's definition (s_screen_definition), the screen
                                       * in eax; its panes: count +0x20, at +0x24, 0x4c bytes each */
#define VA_PANE_BITMAP  0x002C4BB8u   /* function_22fa30: a pane picture (type 8) made from its layout record
                                       * (s_bitmap_block, 0x38 bytes), the record on the stack, the screen in
                                       * esi, ret 4; added to the screen as a pane widget (m6c) */
#define VA_SET_BITMAP   0x002BA79Au   /* function_2b0a7b: a picture widget's bitmap record (+0x8c) and its
                                       * bounds from the record's size, the widget in esi, ret 4 */
#define VA_ANIMATING    0x00235B1Cu   /* function_22f0ff: the screen is animating (al), the screen in eax */
#define VA_START_ANIM   0x00235374u   /* c_class_1a2c81::start_animation, the widget in ecx, the type on the
                                       * stack: what the pane builder (0x002366A9) does to each picture */
#define SCREEN_ANIM     0x34          /* the screen's animation type */
#define PICTURE_VT      0x00467278u   /* a pane picture's table (c_class_2b01eb) */
#define PICTURE_DEF     0x70          /* its layout record */
#define TAG_TABLE       0x004F0414u   /* g_4e3b44: tag index & 0xffff -> 16-byte entry, its data at +8 */
#define CONTIG_BASE     0x80000000u   /* the contiguous window: a texture's Data is its address less this */
#define PANE_BITMAPS    0x24          /* s_screen_pane: picture count; the pictures at +0x28, 0x38 bytes each */
#define WIDGET_TYPE     0x04
#define WIDGET_INDEX    0x0A          /* c_class_1a2c81::value0a: a pane text's index */
#define WIDGET_PARENT   0x10          /* c_class_1a2c81::parent */
#define WIDGET_CHILD    0x14
#define WIDGET_NEXT     0x18
#define DESC_INDEX      0x2E58        /* our descriptions' index, found again by it among the screen's texts */
/* the page's description: under the list's six rows (y 153 to 0) and above the button bar (-187), clear
 * of the scroll arrow. The Settings screen's: where its own rows' description is (seen on the PC). Both in
 * the font, colour and layer of that description. */
static const int16_t PAGE_DESC[4] = { -24, -244, -172, 196 };       /* top, left, bottom, right; y up */
static const int16_t SETTINGS_DESC[4] = { -45, -234, -200, 0 };
static const int16_t INGAME_DESC[4] = { -112, -133, -210, 147 };    /* in a level: under the small panel */
static const float DESC_COLOR[3] = { 100 / 255.0f, 149 / 255.0f, 194 / 255.0f };
/* the h2nx Settings picture's box on the Settings screen, in menu units (y up): beside the list, where the
 * soldier and the skull are drawn, in the picture's own shape (1119x719) */
static const int16_t PICTURE_BOX[4] = { 5, 100, 300, 193 };          /* left, top, width, height */
/* the soldier's D3D texture header as the game has it (docs/SWITCH.md): its Common and Format words are our
 * texture's, with our format and size */
static const uint8_t SOLDIER_HEADER[20] = { 0x01, 0x00, 0x04, 0x00, 0, 0, 0, 0, 0, 0, 0, 0,
                                            0x29, 0x0E, 0x81, 0x09, 0, 0, 0, 0 };
static const char ENTRY_HELP[] = "Frame rate, picture, language, buttons and other options for playing on the "
                                 "Switch.";

extern const uint8_t h2nx_picture_start[], h2nx_picture_end[];   /* picture_pack.S */
uint32_t xbox_ContiguousAlloc(uint32_t size, uint32_t alignment);  /* the toolkit's contiguous arena */
void sub_002BBA7A(void);              /* the Settings list's row text (retail 0x2b1d6e) */
void sub_002BBAB5(void);              /* the Settings list's choose (retail 0x2b1da9) */
void sub_002D2415(void);              /* the controller list's row text (retail 0x2c8548) */
void sub_002D25E6(void);              /* the controller list's choose (retail 0x2c8719) */
void sub_0025535E(void);              /* every list's events (c_class_1474e8::v10, retail 0x24c024) */
void sub_002BE6E8(void);              /* the pause menu's Settings list's row text (retail 0x2b49e6) */
void sub_002389F0(void);              /* the campaign pause menu's list's row text (retail 0x231f6c) */
void sub_00238A67(void);              /* the campaign pause menu's list's choose (retail 0x231fe3) */

static int menu_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("H2NX_MENU");
        on = !(e && *e == '0');
    }
    return on;
}

uint32_t h2nx_settings_list_max(uint32_t game_max) { return menu_on() ? game_max + 1 : game_max; }
uint32_t h2nx_settings_list_extended(void) { return (uint32_t)menu_on(); }

static uint32_t s_text;               /* guest memory for the text handed to set_text (it copies) */

/* a text widget's text, set to utf8 */
static void widget_text(uint32_t text, const char *utf8)
{
    uint32_t args[1], buf;
    if (!text || (!s_text && !(s_text = h2nx_galloc(0x200))))
        return;
    /* as function_253b1a (0x00259E17) does: the text widget's own slot 15 (+0x3C) gives its text buffer, and the
     * buffer's slot 1 (+4) sets it (the 0x100-letter buffer's is 0x00235FEC, the 0x20-letter one's 0x00235F97) */
    buf = h2nx_gcall(MEM32(MEM32(text) + 0x3C), 0, text, 0, 0, NULL);
    if (!buf)
        return;
    args[0] = h2nx_gwstr(s_text, utf8, 0x100);
    h2nx_gcall(MEM32(MEM32(buf) + 4), 0, buf, 0, 1, args);
}

/* the text child <index> of a list row (widget), set to utf8 */
static void row_text(uint32_t widget, uint32_t index, const char *utf8)
{
    uint32_t args[3] = { 6, index, 0 };
    widget_text(h2nx_gcall(VA_FIND_CHILD, 0, widget, 0, 3, args), utf8);
}


/* v20(widget, index): the row's item is the widget's +0x70 (a 16-bit datum index) */
void h2nx_menu_settings_v20(void)
{
    uint32_t widget = MEM32(g_esp + 4);
    if (!widget || (int16_t)MEM16(widget + 0x70) != 2) {
        sub_002BBA7A();
        return;
    }
    row_text(widget, 0, "h2nx Settings");
    g_esp += 12;
}

static void open_page(uint32_t controller);

/* handle_item(controller **, long *item) */
void h2nx_menu_settings_choose(void)
{
    uint32_t item = MEM32(g_esp + 8);
    if (!item || (int16_t)MEM16(item) != 2) {
        sub_002BBAB5();
        return;
    }
    open_page(MEM32(g_esp + 4));
    g_esp += 12;
}

/* ── the page ─────────────────────────────────────────────────────────── */

static int s_page_pending;            /* the page is being opened: the next controller list made is it */
static uint32_t s_page_list;          /* the page's list, while it lives */

static int is_page(uint32_t list)
{
    return list && list == s_page_list && (MEM32(list) == CTRL_LIST_VT || MEM32(list) == INGAME_LIST_VT);
}

/* hand edit 39: every controller settings list made asks for its pool's size */
uint32_t h2nx_ctrl_list_rows(uint32_t game_rows, uint32_t list)
{
    if (s_page_pending) {
        s_page_pending = 0;
        s_page_list = list;
        fprintf(stderr, "[MENU] h2nx Settings page opened (%d rows)\n", h2nx_settings_count());
        return (uint32_t)h2nx_settings_count();
    }
    if (list == s_page_list)
        s_page_list = 0;              /* a list of the game's own where the page's was */
    return game_rows;
}

/* controller: the s_controller_reference ** handle_item got; its controller index at +4 */
static void open_page(uint32_t controller)
{
    uint32_t ctrl = controller && MEM32(controller) ? MEM32(MEM32(controller) + 4) : 0;
    uint32_t args[2] = { 1u << (ctrl & 3), VA_CTRL_LOAD };
    s_page_pending = 1;
    h2nx_gcall(VA_OPEN_CH5, 0, 0, 0, 2, args);
    if (s_page_pending) {
        s_page_pending = 0;
        fprintf(stderr, "[MENU] the h2nx Settings page did not open\n");
    }
}

/* hand edit 42: the opening of a screen from the pause menu's list is over */
void h2nx_page_open_done(void)
{
    if (s_page_pending) {
        s_page_pending = 0;
        fprintf(stderr, "[MENU] the h2nx Settings page did not open\n");
    }
}

static void change(int row, int dir)
{
    if (row < 0 || row >= h2nx_settings_count() || h2nx_settings_fixed(row))
        return;
    h2nx_settings_step(row, dir);
    fprintf(stderr, "[MENU] %s: %s\n", h2nx_settings_name(row), h2nx_settings_value_text(row));
    if (h2nx_settings_save(h2nx_settings_path()))
        fprintf(stderr, "[MENU] could not write %s\n", h2nx_settings_path());
}

/* the screen a widget is on: the top of its parents (get_screen, 0x0023590B) */
static uint32_t screen_of(uint32_t widget)
{
    uint32_t screen = MEM32(widget + WIDGET_PARENT);
    while (screen && MEM32(screen + WIDGET_PARENT))
        screen = MEM32(screen + WIDGET_PARENT);
    return screen;
}

/* a description text on a screen, made as the game makes a pane's texts from an s_text_block (0x2c
 * bytes: flags, value04 (animation index + 1), value06, value08, font, alpha, colour, bounds, string
 * handle, layer). It is a pane text (m6c), so the game deletes it with the pane's other widgets when the
 * pane changes or the screen closes; it is found again by its index, never kept. */
static uint32_t desc_text(uint32_t screen, const int16_t bounds[4])
{
    static uint32_t block;
    uint32_t args[2], ebx = g_ebx, text, bits;
    int i;
    for (text = MEM32(screen + WIDGET_CHILD); text; text = MEM32(text + WIDGET_NEXT))
        if (MEM32(text + WIDGET_TYPE) == 6 && MEM16(text + WIDGET_INDEX) == DESC_INDEX)
            return text;
    if (!block && !(block = h2nx_galloc(0x2C)))
        return 0;
    ST32(block + 0x00, 1);                        /* left-justified, the 0x100-letter text */
    ST16(block + 0x04, 1);                        /* the title's animation (index 0) */
    ST16(block + 0x06, 0);
    ST16(block + 0x08, 0);
    ST16(block + 0x0A, 1);                        /* font 1 */
    memcpy(&bits, &(float){ 1.0f }, 4);
    ST32(block + 0x0C, bits);                     /* alpha */
    for (i = 0; i < 3; i++) {
        memcpy(&bits, &DESC_COLOR[i], 4);
        ST32(block + 0x10 + 4 * i, bits);
    }
    for (i = 0; i < 4; i++)
        ST16(block + 0x1C + 2 * i, (uint16_t)bounds[i]);
    ST32(block + 0x24, 0xFFFFFFFFu);              /* no string: the text is set by the caller */
    ST16(block + 0x28, 5);                        /* layer */
    ST16(block + 0x2A, 0);
    args[0] = DESC_INDEX;
    args[1] = block;
    g_ebx = screen;                               /* h2nx_gcall keeps the other registers as they are */
    text = h2nx_gcall(VA_PANE_TEXT, 0, 0, 0, 2, args);
    g_ebx = ebx;
    if (!text)
        fprintf(stderr, "[MENU] the description could not be made\n");
    return text;
}

/* the page's focused row's description, under the list */
static void describe(uint32_t list)
{
    uint32_t screen = screen_of(list);
    int row = (int16_t)h2nx_gcall(VA_FOCUSED, list, 0, 0, 0, NULL);
    if (screen)
        widget_text(desc_text(screen, MEM32(list) == INGAME_LIST_VT ? INGAME_DESC : PAGE_DESC),
                    h2nx_settings_help(row < 0 ? 0 : row));
}

/* H2NX_SCREEN_LOG=1: the Settings screen's pane pictures (the soldier and the skull), their layout
 * records, the bitmap record each shows (s_type_7ba8e9, 0x74 bytes: width +4, height +6, format +0xc,
 * flags +0xe, texture +0x50, last frame +0x70) and that texture's D3D header (5 words). Once a run. */
static void log_pane_pictures(uint32_t screen)
{
    static int done;
    const char *e = getenv("H2NX_SCREEN_LOG");
    uint32_t def, pane, n, i, b, p;
    if (done || !e || *e != '1')
        return;
    def = h2nx_gcall(VA_SCREEN_DEF, screen, 0, 0, 0, NULL);
    if (!def)
        return;
    done = 1;
    for (p = 0; p < 2 && p < MEM32(def + 0x20); p++) {
        pane = MEM32(def + 0x24) + p * 0x4C;
        n = MEM32(pane + PANE_BITMAPS);
        for (i = 0; i < n; i++) {
            uint32_t blk = MEM32(pane + PANE_BITMAPS + 4) + i * 0x38, tag = MEM32(blk + 0x1C), grp = 0, rec = 0;
            if (tag != 0xFFFFFFFFu)
                grp = MEM32(MEM32(TAG_TABLE) + (tag & 0xFFFF) * 16 + 8);
            if (grp && MEM32(grp + 0x44))
                rec = MEM32(grp + 0x48) + (uint32_t)(int16_t)MEM16(blk + 0x0A) * 0x74;
            fprintf(stderr, "[MENU] pane %u bitmap %u: block %08X tag %08X at %d,%d h %d flags %08X anim %u seq %u",
                    (unsigned)p, (unsigned)i, (unsigned)blk, (unsigned)tag, (int16_t)MEM16(blk + 0x0C),
                    (int16_t)MEM16(blk + 0x0E), (int16_t)MEM16(blk + 0x2A), (unsigned)MEM32(blk),
                    (unsigned)MEM16(blk + 0x04), (unsigned)MEM16(blk + 0x0A));
            if (rec) {
                uint32_t tex = MEM32(rec + 0x50);
                fprintf(stderr, " | rec %08X %dx%d format %04X flags %04X tex %08X last %08X", (unsigned)rec,
                        (int16_t)MEM16(rec + 4), (int16_t)MEM16(rec + 6), (unsigned)MEM16(rec + 0x0C),
                        (unsigned)MEM16(rec + 0x0E), (unsigned)tex, (unsigned)MEM32(rec + 0x70));
                if (tex >= 0x10000u && tex < 0x84000000u - 0x14u)
                    for (b = 0; b < 5; b++)
                        fprintf(stderr, " %08X", (unsigned)MEM32(tex + 4 * b));
            }
            fprintf(stderr, "\n");
        }
    }
    for (b = 0; b < 0x38; b += 4)               /* pane 0's first record, whole */
        if (MEM32(def + 0x20) && MEM32(MEM32(def + 0x24) + PANE_BITMAPS))
            fprintf(stderr, "%s%08X%s", b ? "" : "[MENU] pane 0 bitmap 0 block:", (unsigned)MEM32(
                    MEM32(MEM32(def + 0x24) + PANE_BITMAPS + 4) + b), b + 4 < 0x38 ? " " : "\n");
}

/* the picture's bitmap record (s_type_7ba8e9) in guest memory, made the first time from the soldier's
 * (soldier, a guest address): its texture unpacked into the contiguous arena, which the game's graphics
 * read, behind a D3D header of ours. Made once and kept; 0, after one line, if it cannot be. */
static uint32_t picture_image(uint32_t soldier)
{
    static uint32_t rec;
    static int tried;
    uint8_t s[0x74], r[0x74], *px;
    uint32_t tex, head, i;
    if (tried)
        return rec;
    tried = 1;
    px = malloc(H2NX_PICTURE_BYTES);
    if (!px || h2nx_picture_unpack(h2nx_picture_start, (size_t)(h2nx_picture_end - h2nx_picture_start), px,
                                   H2NX_PICTURE_BYTES)) {
        free(px);
        fprintf(stderr, "[MENU] the settings picture could not be made: its texture is damaged\n");
        return 0;
    }
    tex = xbox_ContiguousAlloc(H2NX_PICTURE_BYTES, 0x1000);
    head = tex ? h2nx_galloc(20) : 0;
    rec = head ? h2nx_galloc(0x74) : 0;
    if (!rec) {
        free(px);
        fprintf(stderr, "[MENU] the settings picture could not be made: no memory\n");
        return 0;
    }
    memcpy(XBOX_HOST(tex), px, H2NX_PICTURE_BYTES);
    free(px);
    ST32(head + 0x00, 0x00040001u);                              /* a texture, one reference */
    ST32(head + 0x04, tex - CONTIG_BASE);                        /* Data */
    ST32(head + 0x08, 0);
    ST32(head + 0x0C, h2nx_d3d_argb_format(SOLDIER_HEADER, 9, 9));
    ST32(head + 0x10, 0);
    for (i = 0; i < 0x74; i++)
        s[i] = MEM8(soldier + i);
    h2nx_bitmap_record(r, s, PICTURE_BOX[2], PICTURE_BOX[3], head);
    for (i = 0; i < 0x74; i++)
        ST8(rec + i, r[i]);
    fprintf(stderr, "[MENU] the settings picture: made (texture %08X)\n", (unsigned)tex);
    return rec;
}

/* a pane picture on the Settings screen, made as the pane builder makes them (0x002366A9): from its layout
 * record, given image if there is one, started with the screen's animation, and its index set. A pane widget
 * (m6c): the next pane change deletes it. Found again by its record, never made twice. */
static void pane_picture(uint32_t screen, uint32_t block, int index, uint32_t image)
{
    uint32_t w, arg;
    for (w = MEM32(screen + WIDGET_CHILD); w; w = MEM32(w + WIDGET_NEXT))
        if (MEM32(w) == PICTURE_VT && MEM32(w + PICTURE_DEF) == block)
            return;
    arg = block;
    if (!(w = h2nx_gcall(VA_PANE_BITMAP, 0, 0, screen, 1, &arg)))
        return;
    if (image) {
        arg = image;
        h2nx_gcall(VA_SET_BITMAP, 0, 0, w, 1, &arg);
    }
    if ((uint8_t)h2nx_gcall(VA_ANIMATING, screen, 0, 0, 0, NULL)) {
        arg = MEM32(screen + SCREEN_ANIM);
        h2nx_gcall(VA_START_ANIM, 0, w, 0, 1, &arg);
    }
    ST16(w + WIDGET_INDEX, (uint16_t)index);
}

/* the h2nx Settings row's pane, which the game's data does not have: Player Profiles' two framing pieces
 * (the bracket left of the list, the corner piece), from their own records, and our picture where the
 * soldier is, from a copy of the soldier's record moved to our box */
static void our_pane(uint32_t screen)
{
    static uint32_t block;
    uint32_t def = h2nx_gcall(VA_SCREEN_DEF, screen, 0, 0, 0, NULL), pane, pics, tag, grp, image, i;
    if (!def || !MEM32(def + 0x20))
        return;
    pane = MEM32(def + 0x24);
    if (MEM32(pane + PANE_BITMAPS) < 3)
        return;
    pics = MEM32(pane + PANE_BITMAPS + 4);
    tag = MEM32(pics + 0x1C);                                    /* the soldier's group */
    grp = tag != 0xFFFFFFFFu ? MEM32(MEM32(TAG_TABLE) + (tag & 0xFFFF) * 16 + 8) : 0;
    image = grp && MEM32(grp + 0x44) ? picture_image(MEM32(grp + 0x48)) : 0;
    if (image && !block && (block = h2nx_galloc(0x38)) != 0) {
        for (i = 0; i < 0x38; i += 4)
            ST32(block + i, MEM32(pics + i));
        ST16(block + 0x0C, (uint16_t)PICTURE_BOX[0]);
        ST16(block + 0x0E, (uint16_t)PICTURE_BOX[1]);
    }
    if (image && block)
        pane_picture(screen, block, 0, image);
    pane_picture(screen, pics + 0x38, 1, 0);
    pane_picture(screen, pics + 2 * 0x38, 2, 0);
}

/* hand edit 40: a screen's pane has just been rebuilt (select_pane). The Settings screen's pane follows its
 * focused row and the h2nx Settings row has none, so its description is added here (the next pane change
 * deletes it with the pane's other widgets). */
void h2nx_pane_shown(uint32_t screen)
{
    uint32_t list;
    if (!screen || !menu_on())
        return;
    for (list = MEM32(screen + WIDGET_CHILD); list; list = MEM32(list + WIDGET_NEXT))
        if (MEM32(list) == SETTINGS_LIST_VT)
            break;
    if (list)
        log_pane_pictures(screen);
    if (list && (int16_t)h2nx_gcall(VA_FOCUSED, list, 0, 0, 0, NULL) == 2) {
        our_pane(screen);
        widget_text(desc_text(screen, SETTINGS_DESC), ENTRY_HELP);
    }
}

/* in a campaign game (the game's options, *(0x4F3218) + 8: 1 campaign, 2 multiplayer, 3 the menus) */
static int in_campaign(void)
{
    uint32_t opts = MEM32(0x4F3218u);
    return opts >= 0x10000u && opts < 0x84000000u - 0x20u && MEM32(opts + 8) == 1;
}

/* ── the campaign pause menu (decomp c_pause_game_list: Resume, Revert, Restart Level, Controller Settings,
 * Quit) ─────────────────────────────────────────────────────────────────────────────────────────────────
 * In a campaign the h2nx Settings item is the pause menu's own, just above Quit; in multiplayer
 * it stays the last item of Controller Settings (below). */

/* hand edit 43: the list's pool size, before it is made. Its constructor makes a record for each, the item
 * being the record's index: the fifth is h2nx Settings here, and the sixth the game's Quit (its item 4). */
uint32_t h2nx_pause_list_rows(uint32_t game_rows)
{
    return menu_on() ? game_rows + 1 : game_rows;
}

/* v20(widget, index) of the campaign pause menu's list: the h2nx Settings item's text, and Quit's (the game
 * reads the item from the widget's +0x70) */
void h2nx_menu_pause_v20(void)
{
    uint32_t widget = MEM32(g_esp + 4);
    int item = widget ? (int16_t)MEM16(widget + 0x70) : -1;
    if (!menu_on() || (item != PAUSE_ITEM && item != PAUSE_QUIT)) {
        sub_002389F0();
        return;
    }
    if (item == PAUSE_QUIT) {
        ST16(widget + 0x70, PAUSE_ITEM);
        sub_002389F0();
        ST16(widget + 0x70, PAUSE_QUIT);
        return;
    }
    row_text(widget, 0, "h2nx Settings");
    g_esp += 12;                      /* thiscall, ret 8 */
}

/* handle_item(controller, item) of the campaign pause menu's list: the h2nx Settings item opens the page the
 * way the game opens Controller Settings (the page is that screen, its list marked as the page's), so B comes
 * back to the pause menu. Anything else, the game's own items as ever. */
void h2nx_menu_pause_choose(void)
{
    uint32_t ptr = MEM32(g_esp + 8), item = ptr ? MEM32(ptr) : 0;
    if (!menu_on() || !ptr || ((item & 0xFFFF) != PAUSE_ITEM && (item & 0xFFFF) != PAUSE_QUIT)) {
        sub_00238A67();
        return;
    }
    if ((item & 0xFFFF) == PAUSE_ITEM)
        s_page_pending = 1;
    ST32(ptr, (item & ~0xFFFFu) | ((item & 0xFFFF) == PAUSE_ITEM ? PAUSE_SETTINGS : PAUSE_ITEM));
    sub_00238A67();
    ST32(ptr, item);
}

/* ── the pause menu's Controller Settings (decomp c_mp_controller_settings_game_list) ────────────────
 * In a level the main menu's page screen has no layout, so there the page is another in-game Controller
 * Settings screen with its list marked as the page's: one text a row, "name: value". */

/* hand edit 41: the list's pool size, before it is made: the page's rows when the page is being opened,
 * else the game's six and the h2nx Settings item */
uint32_t h2nx_ingame_list_rows(uint32_t game_rows, uint32_t list)
{
    if (s_page_pending) {
        s_page_pending = 0;
        s_page_list = list;
        fprintf(stderr, "[MENU] h2nx Settings page opened in a level (%d rows)\n", h2nx_settings_count());
        return (uint32_t)(h2nx_settings_count() > INGAME_ROWS ? h2nx_settings_count() : INGAME_ROWS);
    }
    if (list == s_page_list)
        s_page_list = 0;              /* a list of the game's own where the page's was */
    return in_campaign() ? game_rows : h2nx_settings_list_max(game_rows);
}

/* a record of the list's pool (+0x70; records at +0x44, 4 bytes each, the item at +2), as the constructor
 * makes its items */
static void ingame_item_add(uint32_t list, int item)
{
    uint32_t pool = MEM32(list + 0x70), edx = g_edx, idx;
    if (!pool)
        return;
    g_edx = pool;                     /* h2nx_gcall keeps the other registers as they are */
    idx = h2nx_gcall(VA_POOL_NEW, 0, 0, 0, 0, NULL);
    g_edx = edx;
    if ((int16_t)idx < 0) {
        fprintf(stderr, "[MENU] an item of the pause menu's list could not be added\n");
        return;
    }
    ST16(MEM32(pool + 0x44) + (idx & 0xFFFF) * 4 + 2, (uint16_t)item);
}

/* hand edit 41: after the game's six items, the page's other rows or the h2nx Settings item */
void h2nx_ingame_list_add(uint32_t list)
{
    int i;
    if (!menu_on() || !list)
        return;
    if (list == s_page_list) {
        for (i = INGAME_ROWS; i < h2nx_settings_count(); i++)
            ingame_item_add(list, i);
    } else if (!in_campaign())
        ingame_item_add(list, INGAME_ITEM);
}

/* hand edit 42: the list chose an item (load: the game's screen for it, or 0). On the page, A changes the
 * row and nothing opens; the h2nx Settings item opens the page in the list's window, as the game opens its
 * own items' screens. */
uint32_t h2nx_ingame_choose(uint32_t list, uint32_t item, uint32_t load)
{
    if (is_page(list)) {
        change((int16_t)item, 1);
        describe(list);
        return 0;
    }
    if (!menu_on() || (int16_t)item != INGAME_ITEM)
        return load;
    s_page_pending = 1;
    return VA_INGAME_LOAD;
}

/* v20(widget, index) of the pause menu's list: the page's rows, its title and description, or the h2nx
 * Settings item */
void h2nx_menu_ingame_v20(void)
{
    uint32_t list = g_ecx, widget = MEM32(g_esp + 4);
    char text[96];
    int row;
    if (!widget) {
        sub_002BE6E8();
        return;
    }
    row = (int16_t)MEM16(widget + 0x70);
    if (is_page(list)) {
        if (row >= 0 && row < h2nx_settings_count())
            snprintf(text, sizeof text, "%s: %s%s", h2nx_settings_name(row), h2nx_settings_value_text(row),
                     h2nx_settings_fixed(row) ? " (env.txt)" : "");
        else
            text[0] = 0;
        row_text(widget, 0, text);
        if (row == 0) {
            uint32_t screen = screen_of(list);
            if (screen)
                widget_text(screen + SCREEN_TITLE, "h2nx Settings");
            describe(list);
        }
    } else if (row == INGAME_ITEM && menu_on())
        row_text(widget, 0, "h2nx Settings");
    else {
        sub_002BE6E8();
        return;
    }
    g_esp += 12;
}

/* v20(widget, index) of the controller list: the page's rows, its title and the description */
void h2nx_menu_page_v20(void)
{
    uint32_t list = g_ecx, widget = MEM32(g_esp + 4);
    char value[64];
    int row;
    if (!is_page(list) || !widget) {
        sub_002D2415();
        return;
    }
    row = (int16_t)MEM16(widget + 0x70);
    snprintf(value, sizeof value, "%s%s", h2nx_settings_value_text(row),
             h2nx_settings_fixed(row) ? " (env.txt)" : "");
    row_text(widget, 0, h2nx_settings_name(row));
    row_text(widget, 1, value);
    if (row == 0) {
        uint32_t screen = screen_of(list);
        if (screen)
            widget_text(screen + SCREEN_TITLE, "h2nx Settings");
        describe(list);
    }
    g_esp += 12;
}

/* handle_item(controller **, long *item) of the controller list: A changes the value too */
void h2nx_menu_page_choose(void)
{
    uint32_t item = MEM32(g_esp + 8);
    if (!is_page(g_ecx)) {
        sub_002D25E6();
        return;
    }
    if (item)
        change((int16_t)MEM16(item), 1);
    describe(g_ecx);
    g_esp += 12;
}

/* v10(event) of every list: left (2) and right (4) on the page change the focused row; up (1) and down (3)
 * move as ever, and the description follows */
void h2nx_menu_page_event(void)
{
    uint32_t list = g_ecx, event = MEM32(g_esp + 4), type = 0;
    if (!is_page(list) || !event || ((type = MEM32(event)) != 2 && type != 4)) {
        sub_0025535E();               /* h2nx_gcall below keeps its eax */
        if (is_page(list) && (type == 1 || type == 3))
            describe(list);
        return;
    }
    change((int16_t)h2nx_gcall(VA_FOCUSED, list, 0, 0, 0, NULL), type == 4 ? 1 : -1);
    describe(list);
    g_eax = 1;                        /* handled */
    g_esp += 8;
}
