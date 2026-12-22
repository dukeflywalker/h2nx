/* The in-game h2nx Settings page's store: its rows, the menu-owned file
 * ("h2nx settings.txt" beside the .nro, KEY=VALUE) and the switches each row
 * sets. Lines in "h2nx env.txt" win: a row whose switch is already set when
 * the file is loaded is fixed. */
#ifndef H2NX_SETTINGS_H
#define H2NX_SETTINGS_H

int h2nx_settings_count(void);
const char *h2nx_settings_name(int row);        /* "Handheld frame rate" */
const char *h2nx_settings_key(int row);         /* "H2NX_HANDHELD_60" */
const char *h2nx_settings_value_text(int row);  /* "60" */
int h2nx_settings_fixed(int row);               /* 1: set by h2nx env.txt */
const char *h2nx_settings_help(int row);        /* the row's description, shown under the list */
/* While the game runs: the value a row's switch has now ("1", "1080"; NULL: unset, the build's own choice,
 * or no such row), from h2nx env.txt for a fixed row and from the page otherwise. Read by the display and
 * pad code on their own threads instead of the environment, which is only set at start. */
const char *h2nx_settings_switch(const char *key);
unsigned h2nx_settings_changes(void);           /* counts the page's changes: read again when it moves */
void h2nx_settings_step(int row, int dir);      /* -1 / +1, wrapping; nothing when fixed */
void h2nx_settings_reset(void);                 /* every row its default, none fixed */
int h2nx_settings_load(const char *menu_path);  /* 0: read (rows not in it keep their defaults) */
int h2nx_settings_save(const char *menu_path);  /* 0: written */
void h2nx_settings_apply_env(void);             /* setenv each row that is not fixed */
/* At start, after h2nx env.txt: the file is H2NX_SETTINGS_FILE, else "<dir>/h2nx settings.txt";
 * loads it and sets the switches. */
void h2nx_settings_start(const char *dir);
const char *h2nx_settings_path(void);

/* The CRT style row's default, also used by the display code when CRT effect is on and no style is set. */
#define H2NX_CRT_STYLE_DEFAULT "newpixie"

#endif
