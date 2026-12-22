/* Tests for the in-game settings store (nx/src/h2nx_settings.c), run on the
 * PC by scripts/test-settings.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/h2nx_settings.h"

static int s_fail, s_pass;

#define CHECK(cond) do { if (cond) s_pass++; else { s_fail++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static int row_of(const char *key)
{
    int i;
    for (i = 0; i < h2nx_settings_count(); i++)
        if (!strcmp(h2nx_settings_key(i), key))
            return i;
    fprintf(stderr, "no row for %s\n", key);
    exit(2);
}

static const char *val(const char *key) { return h2nx_settings_value_text(row_of(key)); }

static const char *KEYS[] = { "H2NX_HANDHELD_60", "H2NX_HANDHELD_NARROW", "H2NX_DOCK_60", "H2NX_DOCK_RES",
                              "RECOMP_XC_LANGUAGE", "H2NX_SWITCH_BUTTONS", "H2NX_CRT", "H2NX_CRT_STYLE",
                              "H2NX_SPLIT", "H2NX_TUBE", NULL };

static void clean_env(void)
{
    unsigned i;
    for (i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++)
        unsetenv(KEYS[i]);
}

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    fputs(text, f);
    fclose(f);
}

static void test_defaults(void)
{
    clean_env();
    h2nx_settings_reset();
    CHECK(h2nx_settings_load("/nonexistent/h2nx settings.txt") != 0);
    CHECK(h2nx_settings_count() == 8);
    CHECK(!strcmp(val("H2NX_HANDHELD_60"), "30"));
    CHECK(!strcmp(val("H2NX_HANDHELD_NARROW"), "Sharp"));
    CHECK(!strcmp(val("H2NX_DOCK_60"), "60"));
    CHECK(!strcmp(val("H2NX_DOCK_RES"), "Auto"));
    CHECK(!strcmp(val("RECOMP_XC_LANGUAGE"), "Switch"));
    CHECK(!strcmp(val("H2NX_SWITCH_BUTTONS"), "Xbox positions"));
    CHECK(!strcmp(val("H2NX_CRT"), "Off"));
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Newpixie (off)"));
    CHECK(!strcmp(h2nx_settings_name(row_of("H2NX_CRT")), "CRT effect"));
    CHECK(!strcmp(h2nx_settings_name(row_of("H2NX_CRT_STYLE")), "CRT style"));
    CHECK(!strcmp(h2nx_settings_name(row_of("H2NX_HANDHELD_60")), "Handheld frame rate"));
    CHECK(!h2nx_settings_fixed(row_of("H2NX_HANDHELD_60")));
}

/* split screen has no row: a test switch in h2nx env.txt only, and a settings file that has the line from a test
 * build is read without it; every help text fits its buffer */
static void test_no_split_row(const char *path)
{
    int i;
    clean_env();
    for (i = 0; i < h2nx_settings_count(); i++) {
        CHECK(strcmp(h2nx_settings_key(i), "H2NX_SPLIT") != 0);
        CHECK(strstr(h2nx_settings_help(i), "Wide") == NULL);
    }
    CHECK(h2nx_settings_switch("H2NX_SPLIT") == NULL);
    write_file(path, "H2NX_SPLIT=1\nH2NX_DOCK_60=0\n");
    CHECK(h2nx_settings_load(path) == 0);
    h2nx_settings_apply_env();
    CHECK(getenv("H2NX_SPLIT") == NULL);
    CHECK(!strcmp(val("H2NX_DOCK_60"), "30"));
    clean_env();
    h2nx_settings_reset();
    for (i = 0; i < h2nx_settings_count(); i++)
        CHECK(strlen(h2nx_settings_help(i)) < 0xFF);
}

/* The page in a level has room for five lines of about 42 letters under its panel (seen on the console, run 154:
 * the sixth line of Handheld frame rate was missing). 40 here, for wide letters. */
static int help_lines(const char *h)
{
    int lines = 1, col = 0;
    while (*h) {
        int w = (int)strcspn(h, " ");
        if (col && col + 1 + w > 40) {
            lines++;
            col = w;
        } else
            col += (col ? 1 : 0) + w;
        h += w;
        while (*h == ' ')
            h++;
    }
    return lines;
}

static void fits(int row)
{
    int n = help_lines(h2nx_settings_help(row));
    if (n > 5)
        printf("  %s: %s: %d lines: %s\n", h2nx_settings_name(row), h2nx_settings_value_text(row), n,
               h2nx_settings_help(row));
    CHECK(n <= 5);
}

static void test_help_fits(void)
{
    int i, k, r;
    clean_env();
    h2nx_settings_reset();
    for (i = 0; i < h2nx_settings_count(); i++)      /* CRT effect off: CRT style's own line about that too */
        fits(i);
    h2nx_settings_step(row_of("H2NX_CRT"), 1);
    r = row_of("H2NX_CRT_STYLE");
    for (k = 0; k < 5; k++, h2nx_settings_step(r, 1))
        fits(r);
    for (i = 0; KEYS[i]; i++)                        /* every row set by h2nx env.txt */
        setenv(KEYS[i], !strcmp(KEYS[i], "H2NX_CRT_STYLE") ? "royale" : "1", 1);
    h2nx_settings_reset();
    h2nx_settings_load("/nonexistent/h2nx settings.txt");
    for (i = 0; i < h2nx_settings_count(); i++)
        fits(i);
    clean_env();
    h2nx_settings_reset();
}

static void test_step_wraps(void)
{
    int r;
    clean_env();
    h2nx_settings_reset();
    r = row_of("H2NX_HANDHELD_60");
    h2nx_settings_step(r, 1);
    CHECK(!strcmp(val("H2NX_HANDHELD_60"), "60"));
    h2nx_settings_step(r, 1);
    CHECK(!strcmp(val("H2NX_HANDHELD_60"), "30"));
    h2nx_settings_step(r, -1);
    CHECK(!strcmp(val("H2NX_HANDHELD_60"), "60"));
    r = row_of("H2NX_DOCK_RES");
    h2nx_settings_step(r, -1);
    CHECK(!strcmp(val("H2NX_DOCK_RES"), "720"));
}

static void test_round_trip(const char *path)
{
    clean_env();
    h2nx_settings_reset();
    h2nx_settings_step(row_of("H2NX_HANDHELD_60"), 1);
    h2nx_settings_step(row_of("H2NX_DOCK_RES"), 1);             /* 1080 */
    h2nx_settings_step(row_of("RECOMP_XC_LANGUAGE"), 1);        /* English */
    h2nx_settings_step(row_of("RECOMP_XC_LANGUAGE"), 1);        /* Japanese */
    h2nx_settings_step(row_of("H2NX_SWITCH_BUTTONS"), 1);
    h2nx_settings_step(row_of("H2NX_CRT"), 1);
    h2nx_settings_step(row_of("H2NX_CRT_STYLE"), 1);            /* Nobody */
    CHECK(h2nx_settings_save(path) == 0);
    h2nx_settings_reset();
    CHECK(!strcmp(val("H2NX_HANDHELD_60"), "30"));
    CHECK(h2nx_settings_load(path) == 0);
    CHECK(!strcmp(val("H2NX_HANDHELD_60"), "60"));
    CHECK(!strcmp(val("H2NX_HANDHELD_NARROW"), "Sharp"));
    CHECK(!strcmp(val("H2NX_DOCK_60"), "60"));
    CHECK(!strcmp(val("H2NX_DOCK_RES"), "1080"));
    CHECK(!strcmp(val("RECOMP_XC_LANGUAGE"), "Japanese"));
    CHECK(!strcmp(val("H2NX_SWITCH_BUTTONS"), "Switch positions"));
    CHECK(!strcmp(val("H2NX_CRT"), "On"));
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Nobody"));
}

static void test_damaged_file(const char *path)
{
    clean_env();
    write_file(path, "garbage line\n=5\n# H2NX_CRT=1\nH2NX_CRT_STYLE=nope\nH2NX_DOCK_RES=555\nNOT_OURS=1\n"
                     "H2NX_DOCK_60=0\nH2NX_HANDHELD_60=\nRECOMP_XC_LANGUAGE=99\n\xff\xfe\n");
    h2nx_settings_reset();
    CHECK(h2nx_settings_load(path) == 0);
    CHECK(!strcmp(val("H2NX_DOCK_RES"), "Auto"));
    CHECK(!strcmp(val("H2NX_DOCK_60"), "30"));
    CHECK(!strcmp(val("H2NX_HANDHELD_60"), "30"));
    CHECK(!strcmp(val("RECOMP_XC_LANGUAGE"), "Switch"));
    CHECK(!strcmp(val("H2NX_CRT"), "Off"));
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Newpixie (off)"));
}

static void test_env_file_wins(const char *path)
{
    int r;
    clean_env();
    write_file(path, "H2NX_DOCK_60=1\n");
    setenv("H2NX_DOCK_60", "0", 1);                 /* as h2nx env.txt would */
    h2nx_settings_reset();
    h2nx_settings_load(path);
    r = row_of("H2NX_DOCK_60");
    CHECK(h2nx_settings_fixed(r));
    CHECK(!strcmp(val("H2NX_DOCK_60"), "30"));
    h2nx_settings_step(r, 1);
    CHECK(!strcmp(val("H2NX_DOCK_60"), "30"));
    h2nx_settings_apply_env();
    CHECK(!strcmp(getenv("H2NX_DOCK_60"), "0"));
}

static void test_apply_env(void)
{
    clean_env();
    h2nx_settings_reset();
    h2nx_settings_load("/nonexistent/h2nx settings.txt");
    h2nx_settings_step(row_of("H2NX_DOCK_60"), 1);              /* 30 */
    h2nx_settings_step(row_of("RECOMP_XC_LANGUAGE"), 1);        /* English */
    h2nx_settings_apply_env();
    CHECK(getenv("H2NX_DOCK_60") && !strcmp(getenv("H2NX_DOCK_60"), "0"));
    CHECK(getenv("RECOMP_XC_LANGUAGE") && !strcmp(getenv("RECOMP_XC_LANGUAGE"), "1"));
    CHECK(getenv("H2NX_DOCK_RES") == NULL);                     /* Auto: left unset */
    CHECK(getenv("H2NX_HANDHELD_60") && !strcmp(getenv("H2NX_HANDHELD_60"), "0"));
}

/* every row explains itself in the page's description area (a 0x100-letter text) */
static void test_help(const char *path)
{
    int i, r;
    clean_env();
    h2nx_settings_reset();
    h2nx_settings_load("/nonexistent/h2nx settings.txt");
    for (i = 0; i < h2nx_settings_count(); i++) {
        const char *h = h2nx_settings_help(i);
        CHECK(h && strlen(h) > 40);
        CHECK(strlen(h) < 0x100);
        /* when a change is used: at once, except the language (the game loads its text at start) */
        if (i == row_of("RECOMP_XC_LANGUAGE"))
            CHECK(strstr(h, "next time") != NULL);
        else if (i == row_of("H2NX_CRT_STYLE"))                 /* the effect is off: nothing to apply */
            CHECK(strstr(h, "Turn CRT effect on") != NULL);
        else
            CHECK(strstr(h, "right away") != NULL);
        CHECK(strstr(h, "env.txt") == NULL);
    }
    CHECK(!strcmp(h2nx_settings_help(-1), ""));
    write_file(path, "");
    setenv("H2NX_DOCK_60", "0", 1);                     /* as h2nx env.txt would */
    h2nx_settings_reset();
    h2nx_settings_load(path);
    r = row_of("H2NX_DOCK_60");
    CHECK(strstr(h2nx_settings_help(r), "env.txt") != NULL);   /* why it can't be changed here */
    CHECK(strlen(h2nx_settings_help(r)) < 0x100);
    CHECK(strstr(h2nx_settings_help(r), "next time") == NULL);
    CHECK(strstr(h2nx_settings_help(r), "right away") == NULL);
    CHECK(!strcmp(val("H2NX_DOCK_60"), "30"));
    clean_env();
    /* every row, set by h2nx env.txt, still says why in full */
    {
        static const char *fix[][2] = { { "H2NX_HANDHELD_60", "1" }, { "H2NX_HANDHELD_NARROW", "1" },
                                        { "H2NX_DOCK_60", "0" }, { "H2NX_DOCK_RES", "900" },
                                        { "RECOMP_XC_LANGUAGE", "2" }, { "H2NX_SWITCH_BUTTONS", "1" },
                                        { "H2NX_CRT", "1" }, { "H2NX_CRT_STYLE", "geom" } };
        unsigned k;
        CHECK(sizeof fix / sizeof fix[0] == (unsigned)h2nx_settings_count());
        for (k = 0; k < sizeof fix / sizeof fix[0]; k++) {
            setenv(fix[k][0], fix[k][1], 1);
            h2nx_settings_reset();
            h2nx_settings_load(path);
            r = row_of(fix[k][0]);
            CHECK(h2nx_settings_fixed(r));
            CHECK(strlen(h2nx_settings_help(r)) < 0xFF);    /* not cut by the 0x100 buffer */
            CHECK(strstr(h2nx_settings_help(r), "Fixed by h2nx env.txt.") != NULL);
            clean_env();
        }
    }
}

/* h2nx env.txt with a token the page writes for "the build's own choice" ("switch", "auto"): the row is fixed
 * at that choice and the switch is left unset, as the page leaves it (the game reads no "switch" language) */
static void test_env_tokens(const char *path)
{
    clean_env();
    write_file(path, "");
    setenv("RECOMP_XC_LANGUAGE", "switch", 1);
    setenv("H2NX_DOCK_RES", "auto", 1);
    h2nx_settings_reset();
    h2nx_settings_load(path);
    CHECK(h2nx_settings_fixed(row_of("RECOMP_XC_LANGUAGE")));
    CHECK(!strcmp(val("RECOMP_XC_LANGUAGE"), "Switch"));
    CHECK(getenv("RECOMP_XC_LANGUAGE") == NULL);
    CHECK(h2nx_settings_fixed(row_of("H2NX_DOCK_RES")));
    CHECK(!strcmp(val("H2NX_DOCK_RES"), "Auto"));
    CHECK(getenv("H2NX_DOCK_RES") == NULL);
    clean_env();
}

/* what the game's own code reads while running: each switch's value now, and a count of changes */
static void test_live_values(const char *path)
{
    unsigned n;
    clean_env();
    h2nx_settings_reset();
    h2nx_settings_load("/nonexistent/h2nx settings.txt");
    CHECK(!strcmp(h2nx_settings_switch("H2NX_HANDHELD_60"), "0"));
    CHECK(h2nx_settings_switch("H2NX_DOCK_RES") == NULL);           /* Auto: the build's own choice */
    CHECK(h2nx_settings_switch("NOT_A_ROW") == NULL);
    n = h2nx_settings_changes();
    h2nx_settings_step(row_of("H2NX_DOCK_RES"), 1);
    CHECK(!strcmp(h2nx_settings_switch("H2NX_DOCK_RES"), "1080"));
    CHECK(h2nx_settings_changes() == n + 1);
    h2nx_settings_step(row_of("H2NX_CRT"), 1);
    CHECK(!strcmp(h2nx_settings_switch("H2NX_CRT"), "1"));
    CHECK(!strcmp(h2nx_settings_switch("H2NX_CRT_STYLE"), "newpixie"));
    CHECK(!strcmp(h2nx_settings_switch("H2NX_CRT_STYLE"), H2NX_CRT_STYLE_DEFAULT));
    CHECK(h2nx_settings_changes() == n + 2);
    CHECK(getenv("H2NX_CRT") == NULL);                              /* the environment is left alone */
    /* a row h2nx env.txt fixes: its own text, and stepping it is no change */
    write_file(path, "");
    setenv("H2NX_DOCK_RES", "768", 1);
    setenv("H2NX_HANDHELD_60", "1", 1);
    h2nx_settings_reset();
    h2nx_settings_load(path);
    CHECK(!strcmp(h2nx_settings_switch("H2NX_DOCK_RES"), "768"));
    CHECK(!strcmp(h2nx_settings_switch("H2NX_HANDHELD_60"), "1"));
    n = h2nx_settings_changes();
    h2nx_settings_step(row_of("H2NX_DOCK_RES"), 1);
    CHECK(h2nx_settings_changes() == n);
    CHECK(!strcmp(h2nx_settings_switch("H2NX_DOCK_RES"), "768"));
    clean_env();
}

static void test_start(const char *path)
{
    char want[300];
    clean_env();
    unsetenv("H2NX_SETTINGS_FILE");
    h2nx_settings_reset();
    h2nx_settings_start("/some/dir");
    CHECK(!strcmp(h2nx_settings_path(), "/some/dir/h2nx settings.txt"));
    clean_env();
    write_file(path, "H2NX_CRT=1\nH2NX_CRT_STYLE=royale\n");
    setenv("H2NX_SETTINGS_FILE", path, 1);
    h2nx_settings_reset();
    h2nx_settings_start("/some/dir");
    snprintf(want, sizeof want, "%s", path);
    CHECK(!strcmp(h2nx_settings_path(), want));
    CHECK(!strcmp(val("H2NX_CRT"), "On"));
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Royale"));
    CHECK(getenv("H2NX_CRT") && !strcmp(getenv("H2NX_CRT"), "1"));
    CHECK(getenv("H2NX_CRT_STYLE") && !strcmp(getenv("H2NX_CRT_STYLE"), "royale"));
    unsetenv("H2NX_SETTINGS_FILE");
}

/* CRT style is chosen only while CRT effect is on; the choice is kept while it is off */
static void test_crt_style_needs_effect(void)
{
    int fx, st;
    unsigned n;
    clean_env();
    h2nx_settings_reset();
    h2nx_settings_load("/nonexistent/h2nx settings.txt");
    fx = row_of("H2NX_CRT");
    st = row_of("H2NX_CRT_STYLE");
    n = h2nx_settings_changes();
    h2nx_settings_step(st, 1);
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Newpixie (off)"));
    CHECK(h2nx_settings_changes() == n);
    CHECK(strstr(h2nx_settings_help(st), "Turn CRT effect on") != NULL);
    h2nx_settings_step(fx, 1);
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Newpixie"));
    CHECK(strstr(h2nx_settings_help(st), "Turn CRT effect on") == NULL);
    CHECK(strstr(h2nx_settings_help(st), "right away") != NULL);
    h2nx_settings_step(st, 1);
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Nobody"));
    h2nx_settings_step(st, -1);
    h2nx_settings_step(st, -1);
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Geom"));
    h2nx_settings_step(st, -1);
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Royale"));                 /* wraps */
    CHECK(!strcmp(h2nx_settings_switch("H2NX_CRT_STYLE"), "royale"));
}

static void test_crt_style_kept(const char *path)
{
    int fx, st, k;
    clean_env();
    h2nx_settings_reset();
    h2nx_settings_load("/nonexistent/h2nx settings.txt");
    fx = row_of("H2NX_CRT");
    st = row_of("H2NX_CRT_STYLE");
    h2nx_settings_step(fx, 1);
    h2nx_settings_step(st, -1);                                      /* Geom */
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Geom"));
    h2nx_settings_step(fx, 1);                                       /* off */
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Geom (off)"));
    CHECK(!strcmp(h2nx_settings_switch("H2NX_CRT"), "0"));
    CHECK(!strcmp(h2nx_settings_switch("H2NX_CRT_STYLE"), "geom"));
    h2nx_settings_step(fx, 1);                                       /* on again */
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Geom"));
    CHECK(h2nx_settings_save(path) == 0);
    h2nx_settings_reset();
    CHECK(h2nx_settings_load(path) == 0);
    CHECK(!strcmp(val("H2NX_CRT"), "On"));
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Geom"));
    /* every style's description fits and says what it costs, measured on the console (run 151) */
    for (k = 0; k < 5; k++) {
        const char *h = h2nx_settings_help(st);
        CHECK(strlen(h) < 0x100);
        CHECK(strstr(h, "light") || strstr(h, "medium") || strstr(h, "heavy"));
        CHECK(strstr(h, " ms ") != NULL);
        /* run 151's docked medians: only Newpixie (59.9) and zfast (59.6) held 60 */
        if (strcmp(val("H2NX_CRT_STYLE"), "Newpixie") && strcmp(val("H2NX_CRT_STYLE"), "zfast"))
            CHECK(strstr(h, "60 docked") == NULL);
        h2nx_settings_step(st, 1);
    }
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Geom"));                   /* 5 styles: round again */
}

/* a file from a build with the old tube filter */
/* The game loads once, with no reset before: a missing file leaves every row at its default (the CRT style
 * at Newpixie, not the list's first), whatever the rows held. */
static void test_load_starts_from_defaults(const char *path)
{
    clean_env();
    remove(path);
    h2nx_settings_reset();
    h2nx_settings_step(row_of("H2NX_CRT"), 1);
    h2nx_settings_step(row_of("H2NX_CRT_STYLE"), -1);           /* Geom, the list's first */
    h2nx_settings_step(row_of("H2NX_CRT"), 1);                  /* Off again */
    h2nx_settings_load(path);
    CHECK(!strcmp(val("H2NX_CRT"), "Off"));
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Newpixie (off)"));
}

/* A file saved by a build with styles that were taken out (run 151: too slow on the console) gets the
 * default style, with the effect still on. */
static void test_removed_style(const char *path)
{
    static const char *const gone[] = { "rc-svideo", "rc-composite", "guest", "guest-fast", "lottes", "consumer" };
    char line[80];
    unsigned i;
    for (i = 0; i < sizeof gone / sizeof gone[0]; i++) {
        clean_env();
        snprintf(line, sizeof line, "H2NX_CRT=1\nH2NX_CRT_STYLE=%s\n", gone[i]);
        write_file(path, line);
        h2nx_settings_reset();
        CHECK(h2nx_settings_load(path) == 0);
        CHECK(!strcmp(val("H2NX_CRT"), "On"));
        CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Newpixie"));
        CHECK(!strcmp(h2nx_settings_switch("H2NX_CRT_STYLE"), "newpixie"));
    }
}

static void test_old_tube_line(const char *path)
{
    clean_env();
    write_file(path, "H2NX_TUBE=1\n");
    h2nx_settings_reset();
    CHECK(h2nx_settings_load(path) == 0);
    CHECK(!strcmp(val("H2NX_CRT"), "Off"));
    CHECK(!strcmp(val("H2NX_CRT_STYLE"), "Newpixie (off)"));
}

int main(void)
{
    char path[256];
    snprintf(path, sizeof path, "%s/h2nx-settings-test.txt", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    test_defaults();
    test_no_split_row(path);
    test_help_fits();
    test_step_wraps();
    test_round_trip(path);
    test_damaged_file(path);
    test_env_file_wins(path);
    test_apply_env();
    test_help(path);
    test_env_tokens(path);
    test_live_values(path);
    test_start(path);
    test_crt_style_needs_effect();
    test_crt_style_kept(path);
    test_removed_style(path);
    test_old_tube_line(path);
    test_load_starts_from_defaults(path);
    remove(path);
    printf("%d passed, %d failed\n", s_pass, s_fail);
    return s_fail ? 1 : 0;
}
