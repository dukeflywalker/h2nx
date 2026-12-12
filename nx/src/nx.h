/* nx.h -- h2nx's platform layer (nx/src). */
#ifndef H2NX_NX_H
#define H2NX_NX_H

#include <stdint.h>

const char *h2nx_game_dir(void);   /* the disc's files, 1.5 executables (default "game") */
const char *h2nx_data_dir(void);   /* saves and settings (default "SaveData") */

/* nx_hooks.c */
void h2nx_content_sign(void);
void h2nx_hooks_boot(void);         /* after the memory layout is up: values read from the game */

/* nx_vk_backend.c: the Vulkan renderer (1 if installed) */
int h2nx_vk_install(void);

/* nx_snap.c: H2NX_SNAP_DIR test snapshots */
void h2nx_snap_start(void);
void h2nx_stall_watch_start(void);   /* nx_snap.c: H2NX_STALL_SECS */
uint32_t h2nx_flip_count(void);

/* nx_prof.c: H2NX_PROF sampling profiler (Linux) */
void h2nx_prof_start(void);

/* nx_switch.c: the console's host layer (working folder, log, settings file,
 * crash report). First thing in main(). */
void h2nx_switch_init(int argc, char **argv);

#endif
