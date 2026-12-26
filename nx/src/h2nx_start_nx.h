/* h2nx_start_nx.h -- the start menu on the Switch (h2nx_start_nx.c). */
#ifndef H2NX_START_NX_H
#define H2NX_START_NX_H
/* Finds the game (or asks), sets H2NX_GAME_DIR, 1: play; 0: back to the
 * Homebrew Menu. dir: the data folder. nro_dir: where the .nro is. */
int h2nx_start_menu(const char *dir, const char *nro_dir);
#endif
