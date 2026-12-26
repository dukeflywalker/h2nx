/* h2nx_ui.h -- the start menu's pages, drawn into a 1280x720 RGBA picture.
 *
 * No Switch in here: h2nx_start_nx.c shows the picture and reads the
 * buttons, nx/tests/ui_shot.c writes it to a file. Text is UTF-8. */
#ifndef H2NX_UI_H
#define H2NX_UI_H

#include <stddef.h>
#include <stdint.h>

#define UI_W 1280
#define UI_H 720
#define UI_ITEMS 4

typedef struct {
    const char *label, *note;   /* note: under it, or NULL */
    const char *value;          /* a choice at the right, or NULL */
} UiItem;

typedef struct {
    const char *title;
    const char *text;           /* wrapped; \n begins a new line */
    int tone;                   /* 0 plain, 1 good, 2 trouble */
    UiItem item[UI_ITEMS];
    int items, focus;
    float progress;             /* 0 to 1; below 0: no bar */
    const char *bar_left, *bar_right, *bar_note;
    const char *footer;
} UiPage;

int ui_open(const void *font, size_t font_n);   /* a TrueType or OpenType file, which must stay; 1: usable */
void ui_close(void);
/* the page into out: UI_H rows, stride bytes apart */
void ui_draw(const UiPage *p, void *out, size_t stride);
/* The item at a touch, or -1. As ui_draw last drew them. */
int ui_item_at(int x, int y);

#endif
