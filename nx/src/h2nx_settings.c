/* The in-game h2nx Settings page's store (h2nx_settings.h). */
#include "h2nx_settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *label;  /* shown on the page */
    const char *token;  /* written to the file */
    const char *env;    /* the switch's value; NULL: left unset (the build's own choice) */
} Value;

typedef struct {
    const char *name, *key;
    const Value *v;
    int n;
    const char *help;   /* the description under the list */
    int live;           /* used as soon as it changes (read through h2nx_settings_switch); else at the next start */
    int needs;          /* a row that must be on (not its first value) for this one to change; -1: none */
    int def;            /* the default value */
    const char *const *vhelp;   /* each value's own description, in place of help; NULL: none */
} Row;

static const Value v_hh60[] = { { "30", "0", "0" }, { "60", "1", "1" } };
static const Value v_narrow[] = { { "Sharp", "0", "0" }, { "Original", "1", "1" } };
static const Value v_dock60[] = { { "60", "1", "1" }, { "30", "0", "0" } };
static const Value v_dockres[] = { { "Auto", "auto", NULL }, { "1080", "1080", "1080" },
                                   { "900", "900", "900" }, { "720", "720", "720" } };
static const Value v_lang[] = { { "Switch", "switch", NULL }, { "English", "1", "1" }, { "Japanese", "2", "2" },
                                { "German", "3", "3" }, { "French", "4", "4" }, { "Spanish", "5", "5" },
                                { "Italian", "6", "6" }, { "Korean", "7", "7" }, { "Chinese", "8", "8" } };
static const Value v_buttons[] = { { "Xbox positions", "0", "0" }, { "Switch positions", "1", "1" } };
static const Value v_crt[] = { { "Off", "0", "0" }, { "On", "1", "1" } };
/* The CRT styles: RetroArch presets run as their authors made them (third_party/crt/styles.txt, nx/vk/crt_chain.c).
 * Same order as styles.txt. The costs are the style's own GPU time a frame on the console, handheld at the stock
 * 307 MHz (run 151); docked they measured about the same. Styles that left the game too little of its frame for
 * 30 were taken out (Retro Crisis S-Video and Composite, Guest Advanced, Guest Fast, Lottes, Consumer). */
static const Value v_crt_style[] = {
    { "Geom", "geom", "geom" }, { "Newpixie", H2NX_CRT_STYLE_DEFAULT, H2NX_CRT_STYLE_DEFAULT },
    { "Nobody", "nobody", "nobody" }, { "zfast", "zfast", "zfast" }, { "Royale", "royale", "royale" } };
static const char *const h_crt_style[] = {
    "A curved monitor: thin, sharp scanlines, rounded glass and darker corners. "
    "Cost: medium, about 11 ms of each frame. Holds 30 handheld; docked at 60 it can dip.",
    "An over-the-top old TV: big glow, colour bleed, ghosting, a strong curve and dark corners. "
    "Cost: light, about 8 ms of each frame. Holds 30 handheld and 60 docked.",
    "A simple, clean tube look with soft scanlines. "
    "Cost: light, about 5 ms of each frame. Holds 30 handheld; docked at 60 it can dip.",
    "A basic CRT with scanlines, a mask and a slight curve. "
    "Cost: the lightest, about 2 ms of each frame. Holds 30 handheld and 60 docked.",
    "The most detailed tube simulation: a strong mask, bloom and curved glass. "
    "Cost: heavy, about 21 ms of each frame. Runs at 30 docked; can dip below 30 handheld." };
#define CRT_STYLE_DEFAULT_ROW 1     /* Newpixie */

#define ROW_CRT 6           /* the CRT effect's row, which CRT style needs */
#define ROW(name, key, v, help, live) { name, key, v, (int)(sizeof v / sizeof v[0]), help, live, -1, 0, NULL }
#define ROW_CRT_STYLE { "CRT style", "H2NX_CRT_STYLE", v_crt_style, (int)(sizeof v_crt_style / sizeof v_crt_style[0]), \
                        "", 1, ROW_CRT, CRT_STYLE_DEFAULT_ROW, h_crt_style }
static const Row s_rows[] = {
    ROW("Handheld frame rate", "H2NX_HANDHELD_60", v_hh60,
        "Frames per second, one-player campaign, handheld. 30 matches the Xbox. 60 is smoother but can "
        "dip in big fights. It runs the graphics chip faster, using more battery.", 1),
    ROW("Handheld resolution", "H2NX_HANDHELD_NARROW", v_narrow,
        "Sharp draws the handheld picture at the screen's full width, for more detail. Original draws the "
        "Xbox's narrower width and stretches it: softer but faster.", 1),
    ROW("Docked frame rate", "H2NX_DOCK_60", v_dock60,
        "Frames per second in a one-player campaign when docked to a TV. 60 is smoother. 30 is the "
        "original Xbox speed and leaves room for a sharper picture.", 1),
    ROW("Docked resolution", "H2NX_DOCK_RES", v_dockres,
        "How many lines the docked picture is drawn with. Auto goes as high as your TV allows and steps "
        "down in busy scenes to keep the frame rate. A number fixes it.", 1),
    ROW("Text language", "RECOMP_XC_LANGUAGE", v_lang,
        "The language of menus and subtitles. Switch follows the console's own language setting. "
        "Voices stay as they are on your disc.", 0),
    ROW("Buttons", "H2NX_SWITCH_BUTTONS", v_buttons,
        "Xbox positions: the bottom face button acts as A, like an Xbox pad. Switch positions: the "
        "button labelled A acts as A, and B as B.", 1),
    ROW("CRT effect", "H2NX_CRT", v_crt,
        "Makes the picture look like an old tube television. Choose the look with CRT style below.", 1),
    ROW_CRT_STYLE,
};
#define NROWS ((int)(sizeof s_rows / sizeof s_rows[0]))

static int s_val[NROWS];
static volatile unsigned s_changes;   /* the page's changes so far (h2nx_settings_changes) */
static int s_fixed[NROWS];
static char s_fixed_text[NROWS][32];  /* a fixed row's value from h2nx env.txt that no choice matches */

static int ok(int row) { return row >= 0 && row < NROWS; }
/* a row that needs another row on, while that one is off */
static int waiting(int row) { return s_rows[row].needs >= 0 && s_val[s_rows[row].needs] <= 0; }

int h2nx_settings_count(void) { return NROWS; }
const char *h2nx_settings_name(int row) { return ok(row) ? s_rows[row].name : ""; }
const char *h2nx_settings_key(int row) { return ok(row) ? s_rows[row].key : ""; }
int h2nx_settings_fixed(int row) { return ok(row) && s_fixed[row]; }

const char *h2nx_settings_help(int row)
{
    static char text[0x100];
    if (!ok(row))
        return "";
    snprintf(text, sizeof text, "%s %s",
             s_rows[row].vhelp && s_val[row] >= 0 ? s_rows[row].vhelp[s_val[row]] : s_rows[row].help,
             s_fixed[row] ? "Fixed by h2nx env.txt."
             : waiting(row) ? "Turn CRT effect on to choose a style."
             : s_rows[row].live ? "Changes apply right away." : "Used the next time you start h2nx.");
    return text;
}

const char *h2nx_settings_value_text(int row)
{
    if (!ok(row))
        return "";
    static char text[64];
    if (s_fixed[row] && s_val[row] < 0)
        return s_fixed_text[row];
    if (waiting(row)) {
        snprintf(text, sizeof text, "%s (off)", s_rows[row].v[s_val[row]].label);
        return text;
    }
    return s_rows[row].v[s_val[row]].label;
}

void h2nx_settings_step(int row, int dir)
{
    int n;
    if (!ok(row) || s_fixed[row] || !dir || waiting(row))
        return;
    n = s_rows[row].n;
    s_val[row] = ((s_val[row] + (dir > 0 ? 1 : -1)) % n + n) % n;
    if (n > 1)
        s_changes++;
}

unsigned h2nx_settings_changes(void) { return s_changes; }

const char *h2nx_settings_switch(const char *key)
{
    int r;
    for (r = 0; r < NROWS; r++)
        if (!strcmp(s_rows[r].key, key)) {
            if (s_val[r] < 0)                 /* fixed by h2nx env.txt to a value no choice has */
                return s_fixed_text[r];
            return s_rows[r].v[s_val[r]].env;
        }
    return NULL;
}

void h2nx_settings_reset(void)
{
    int r;
    for (r = 0; r < NROWS; r++)
        s_val[r] = s_rows[r].def;
    memset(s_fixed, 0, sizeof s_fixed);
}

static int find(int row, const char *s, int by_env)
{
    int i;
    for (i = 0; i < s_rows[row].n; i++) {
        const char *t = by_env ? s_rows[row].v[i].env : s_rows[row].v[i].token;
        if (t && !strcmp(t, s))
            return i;
    }
    return -1;
}

static void trim(char *s)
{
    char *e = s + strlen(s);
    while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
        *--e = 0;
}

int h2nx_settings_load(const char *menu_path)
{
    char line[256], tmp[512];
    FILE *f;
    int r;
    h2nx_settings_reset();          /* every row at its default (not the list's first) before the files */
    /* What h2nx env.txt (or the environment) already set wins and is shown as fixed. */
    for (r = 0; r < NROWS; r++) {
        const char *e = getenv(s_rows[r].key);
        if (!e)
            continue;
        s_fixed[r] = 1;
        s_val[r] = find(r, e, 1);
        if (s_val[r] < 0) {
            /* a token the page's file uses ("switch", "auto") copied into h2nx env.txt: that choice, and
             * for "the build's own choice" the switch left unset as the page leaves it (the language
             * lookup reads no "switch") */
            int i = find(r, e, 0);
            if (i >= 0) {
                s_val[r] = i;
                if (!s_rows[r].v[i].env)
                    unsetenv(s_rows[r].key);
                else
                    setenv(s_rows[r].key, s_rows[r].v[i].env, 1);
            } else
                snprintf(s_fixed_text[r], sizeof s_fixed_text[r], "%s", e);
        }
    }
    if (!menu_path || !(f = fopen(menu_path, "r"))) {
        snprintf(tmp, sizeof tmp, "%s.tmp", menu_path ? menu_path : "");
        if (!menu_path || !(f = fopen(tmp, "r")))     /* a save cut short between its two steps */
            return -1;
    }
    while (fgets(line, sizeof line, f)) {
        char *k = line, *v;
        int i;
        while (*k == ' ' || *k == '\t')
            k++;
        if (*k == '#' || !(v = strchr(k, '=')))
            continue;
        *v++ = 0;
        trim(k);
        trim(v);
        for (r = 0; r < NROWS; r++)
            if (!strcmp(k, s_rows[r].key) && !s_fixed[r] && (i = find(r, v, 0)) >= 0)
                s_val[r] = i;
    }
    fclose(f);
    return 0;
}

int h2nx_settings_save(const char *menu_path)
{
    char tmp[512];
    FILE *f;
    int r, bad;
    if (!menu_path)
        return -1;
    snprintf(tmp, sizeof tmp, "%s.tmp", menu_path);
    if (!(f = fopen(tmp, "w")))
        return -1;
    fprintf(f, "# Written by the in-game h2nx Settings page. Lines in \"h2nx env.txt\" win over these.\n");
    for (r = 0; r < NROWS; r++)
        if (!s_fixed[r])
            fprintf(f, "%s=%s\n", s_rows[r].key, s_rows[r].v[s_val[r]].token);
    bad = ferror(f);
    if (fclose(f) || bad) {
        remove(tmp);
        return -1;
    }
    remove(menu_path);          /* the Switch's file system will not rename over a file */
    return rename(tmp, menu_path) ? -1 : 0;
}

void h2nx_settings_apply_env(void)
{
    int r;
    for (r = 0; r < NROWS; r++) {
        const char *e;
        if (s_fixed[r])
            continue;
        e = s_rows[r].v[s_val[r]].env;
        if (e)
            setenv(s_rows[r].key, e, 1);
        else
            unsetenv(s_rows[r].key);
    }
}

static char s_path[512];

const char *h2nx_settings_path(void) { return s_path; }

void h2nx_settings_start(const char *dir)
{
    const char *f = getenv("H2NX_SETTINGS_FILE");
    int r;
    if (f && *f)
        snprintf(s_path, sizeof s_path, "%s", f);
    else
        snprintf(s_path, sizeof s_path, "%s/h2nx settings.txt", dir && *dir ? dir : ".");
    r = h2nx_settings_load(s_path);
    h2nx_settings_apply_env();
    fprintf(stderr, "[MENU] settings: %s %s\n", s_path, r ? "(none yet)" : "read");
}
