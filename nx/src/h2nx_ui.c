/* h2nx_ui.c -- the start menu's pages, drawn in software (h2nx_ui.h). */
#include "h2nx_ui.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "../../third_party/stb/stb_truetype.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

typedef struct { uint8_t r, g, b; } Rgb;
static const Rgb INK = { 236, 241, 244 }, SOFT = { 158, 176, 188 }, ACCENT = { 96, 214, 190 },
                 WARN = { 255, 138, 112 }, CARD = { 24, 40, 54 }, CARD_ON = { 33, 62, 76 }, TRACK = { 40, 58, 72 },
                 DARK = { 9, 20, 28 };

#define MARGIN 96
#define GLYPHS 512

static uint32_t *s_px, *s_back;     /* the picture, and its background, drawn once */
static stbtt_fontinfo s_font;
static int s_asc, s_desc;
static struct { int cp, size, w, h, x, y; float adv; uint8_t *a; } s_glyph[GLYPHS];
static struct { int x, y, w, h; } s_at[UI_ITEMS];
static int s_ats;

static uint32_t rgba(Rgb c) { return 0xFF000000u | (uint32_t)c.b << 16 | (uint32_t)c.g << 8 | c.r; }

static void blend(int x, int y, Rgb c, int a)
{
    uint32_t *p, d;
    if (x < 0 || y < 0 || x >= UI_W || y >= UI_H || a <= 0)
        return;
    p = &s_px[y * UI_W + x];
    d = *p;
    a += a >> 7;        /* 0..256 */
#define MIX(sh, v) (((d >> sh & 255) * (uint32_t)(256 - a) + (v) * (uint32_t)a) >> 8)
    *p = 0xFF000000u | MIX(16, c.b) << 16 | MIX(8, c.g) << 8 | MIX(0, c.r);
#undef MIX
}

/* A rectangle with round corners, its edge smoothed. */
static void box(int x, int y, int w, int h, float radius, Rgb c, int alpha)
{
    int i, j;
    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++) {
            float dx = fmaxf(radius - (i + .5f), (i + .5f) - (w - radius));
            float dy = fmaxf(radius - (j + .5f), (j + .5f) - (h - radius));
            float a = 1;
            if (dx > 0 && dy > 0)
                a = radius - sqrtf(dx * dx + dy * dy) + .5f;
            if (a > 0)
                blend(x + i, y + j, c, (int)(alpha * (a < 1 ? a : 1)));
        }
}

/* Deep blue-green, a glow at the top right, and faint slanted bands. */
static void background(void)
{
    int x, y;
    for (y = 0; y < UI_H; y++)
        for (x = 0; x < UI_W; x++) {
            float t = (float)y / UI_H, gx = (x - 1120) / 620.f, gy = (y + 40) / 430.f;
            float glow = expf(-(gx * gx + gy * gy)), band = fmodf(x + y * .55f, 210) / 210;
            float lift = band < .5f ? 3.5f * glow : 0;
            Rgb c = { (uint8_t)(10 + 4 * t + 16 * glow + lift), (uint8_t)(20 + 7 * t + 58 * glow + lift * 1.6f),
                      (uint8_t)(30 + 9 * t + 62 * glow + lift * 1.6f) };
            s_back[y * UI_W + x] = rgba(c);
        }
}

int ui_open(const void *font, size_t font_n)
{
    int off, gap;
    ui_close();
    if (!font || font_n < 12 || (off = stbtt_GetFontOffsetForIndex(font, 0)) < 0 ||
        !stbtt_InitFont(&s_font, font, off))
        return 0;
    s_px = malloc(UI_W * UI_H * 4);
    s_back = malloc(UI_W * UI_H * 4);
    if (!s_px || !s_back) {
        ui_close();
        return 0;
    }
    stbtt_GetFontVMetrics(&s_font, &s_asc, &s_desc, &gap);
    background();
    return 1;
}

void ui_close(void)
{
    int i;
    for (i = 0; i < GLYPHS; i++)
        free(s_glyph[i].a);
    memset(s_glyph, 0, sizeof s_glyph);
    free(s_px);
    free(s_back);
    s_px = s_back = NULL;
}

/* The next character of UTF-8 text; a byte that is none counts as '?'. */
static int next_cp(const char **s)
{
    const uint8_t *p = (const uint8_t *)*s;
    int n = p[0] < 0x80 ? 0 : (p[0] & 0xE0) == 0xC0 ? 1 : (p[0] & 0xF0) == 0xE0 ? 2 : (p[0] & 0xF8) == 0xF0 ? 3 : -1;
    int cp = n <= 0 ? p[0] : p[0] & (0x3F >> n), i;
    *s += 1;
    if (n < 0)
        return '?';
    for (i = 0; i < n; i++) {
        if ((p[1 + i] & 0xC0) != 0x80)
            return '?';
        cp = cp << 6 | (p[1 + i] & 0x3F);
        *s += 1;
    }
    return cp;
}

static int glyph(int cp, int size)
{
    unsigned h = ((unsigned)cp * 31u + (unsigned)size * 7u) % GLYPHS, i;
    float k;
    int adv, lsb, g = 0;
    for (i = 0; i < GLYPHS; i++) {
        g = (int)((h + i) % GLYPHS);
        if (s_glyph[g].cp == cp && s_glyph[g].size == size)
            return g;
        if (!s_glyph[g].size)
            break;
    }
    if (s_glyph[g].size) {      /* full: this place again */
        g = (int)h;
        free(s_glyph[g].a);
    }
    k = stbtt_ScaleForPixelHeight(&s_font, (float)size);
    stbtt_GetCodepointHMetrics(&s_font, cp, &adv, &lsb);
    s_glyph[g].cp = cp;
    s_glyph[g].size = size;
    s_glyph[g].adv = adv * k;
    s_glyph[g].a = stbtt_GetCodepointBitmap(&s_font, k, k, cp, &s_glyph[g].w, &s_glyph[g].h, &s_glyph[g].x,
                                            &s_glyph[g].y);
    return g;
}

static float width(const char *s, const char *end, int size)
{
    float w = 0;
    while (*s && s != end)
        w += s_glyph[glyph(next_cp(&s), size)].adv;
    return w;
}

/* y: the top of the line */
static float text(float x, int y, const char *s, const char *end, int size, Rgb c)
{
    int base = y + (int)(s_asc * stbtt_ScaleForPixelHeight(&s_font, (float)size) + .5f), i, j;
    while (*s && s != end) {
        int g = glyph(next_cp(&s), size), gx = (int)(x + .5f) + s_glyph[g].x, gy = base + s_glyph[g].y;
        for (j = 0; s_glyph[g].a && j < s_glyph[g].h; j++)
            for (i = 0; i < s_glyph[g].w; i++)
                blend(gx + i, gy + j, c, s_glyph[g].a[j * s_glyph[g].w + i]);
        x += s_glyph[g].adv;
    }
    return x;
}

static void text_right(int right, int y, const char *s, int size, Rgb c)
{
    text(right - width(s, NULL, size), y, s, NULL, size, c);
}

/* On one line, "..." at its end if it is too long. */
static void text_fit(int x, int y, int max, const char *s, int size, Rgb c)
{
    const char *e = s, *good = s;
    float w = 0, dots = width("...", NULL, size);
    if (width(s, NULL, size) <= max) {
        text(x, y, s, NULL, size, c);
        return;
    }
    while (*e) {
        w += s_glyph[glyph(next_cp(&e), size)].adv;
        if (w + dots > max)
            break;
        good = e;
    }
    text(text(x, y, s, good, size, c), y, "...", NULL, size, c);
}

/* Wrapped; returns the y under it. */
static int paragraph(int x, int y, int max, const char *s, int size, int step, Rgb c)
{
    while (*s) {
        const char *e = s, *brk = NULL;
        while (*e && *e != '\n') {
            const char *word = e + strcspn(e + (*e == ' '), " \n") + (*e == ' ');
            if (width(s, word, size) > max && brk)
                break;
            brk = e = word;
        }
        text((float)x, y, s, e, size, c);
        y += step;
        s = e;
        if (*s == '\n')
            s++;
        else
            while (*s == ' ')
                s++;
    }
    return y;
}

int ui_item_at(int x, int y)
{
    int i;
    for (i = 0; i < s_ats; i++)
        if (x >= s_at[i].x && x < s_at[i].x + s_at[i].w && y >= s_at[i].y && y < s_at[i].y + s_at[i].h)
            return i;
    return -1;
}

void ui_draw(const UiPage *p, void *out, size_t stride)
{
    int y = 78, i, w = UI_W - 2 * MARGIN;
    if (!s_px)
        return;
    memcpy(s_px, s_back, UI_W * UI_H * 4);
    text(MARGIN, 40, "h2nx", NULL, 30, ACCENT);
    y = 104;
    text_fit(MARGIN, y, w, p->title, 54, p->tone == 2 ? WARN : p->tone == 1 ? ACCENT : INK);
    y += 82;
    if (p->text)
        y = paragraph(MARGIN, y, w - 120, p->text, 27, 38, SOFT) + 14;

    if (p->progress >= 0) {
        int fill = (int)(w * (p->progress < 1 ? p->progress : 1));
        y += 26;
        if (p->bar_left)
            text(MARGIN, y, p->bar_left, NULL, 44, INK);
        if (p->bar_right)
            text_right(MARGIN + w, y + 14, p->bar_right, 27, SOFT);
        y += 66;
        box(MARGIN, y, w, 16, 8, TRACK, 255);
        if (fill >= 16)
            box(MARGIN, y, fill, 16, 8, ACCENT, 255);
        y += 32;
        if (p->bar_note)
            text_fit(MARGIN, y, w, p->bar_note, 23, SOFT);
        y += 40;
    }

    s_ats = p->items;
    for (i = 0; i < p->items; i++) {
        const UiItem *it = &p->item[i];
        int h = it->note ? 88 : 64, on = i == p->focus, right = MARGIN + w - 30;
        s_at[i].x = MARGIN;
        s_at[i].y = y;
        s_at[i].w = w;
        s_at[i].h = h;
        if (on) {
            box(MARGIN - 3, y - 3, w + 6, h + 6, 17, ACCENT, 255);
            box(MARGIN, y, w, h, 14, CARD_ON, 255);
        } else {
            box(MARGIN, y, w, h, 14, CARD, 215);
        }
        text(MARGIN + 30, y + (it->note ? 12 : 16), it->label, NULL, 31, INK);
        if (it->note)
            text_fit(MARGIN + 30, y + 49, w - 60 - (it->value ? (int)width(it->value, NULL, 27) + 100 : on ? 50 : 0),
                     it->note, 23, SOFT);
        if (it->value) {
            int vw = (int)width(it->value, NULL, 27);
            text((float)(right - vw - (on ? 26 : 0)), y + (h - 29) / 2, it->value, NULL, 27, on ? ACCENT : SOFT);
            if (on) {
                text((float)(right - vw - 60), y + (h - 29) / 2, "\xE2\x80\xB9", NULL, 30, ACCENT);
                text((float)(right - 14), y + (h - 29) / 2, "\xE2\x80\xBA", NULL, 30, ACCENT);
            }
        } else if (on) {                                /* the A button, drawn */
            box(right - 36, y + (h - 36) / 2, 36, 36, 18, ACCENT, 255);
            text(right - 18 - width("A", NULL, 27) / 2, y + (h - 29) / 2, "A", NULL, 27, DARK);
        }
        y += h + 14;
    }
    if (p->footer)
        text(MARGIN, UI_H - 56, p->footer, NULL, 23, SOFT);
    for (y = 0; y < UI_H; y++)
        memcpy((uint8_t *)out + (size_t)y * stride, s_px + y * UI_W, UI_W * 4);
}
