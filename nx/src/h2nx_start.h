/* h2nx_start.h -- what a start finds on the card, and what the player chose. */
#ifndef H2NX_START_H
#define H2NX_START_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    START_FOLDER,           /* the game's files are in dir/game */
    START_DISC,             /* play from the image, as chosen before */
    START_RESUME,           /* an installation was cut short: carry on */
    START_NEW,              /* an image that was not seen before */
    START_NOTHING           /* neither files nor an image */
} StartState;

typedef enum { MODE_NONE, MODE_DISC, MODE_FOLDER } StartMode;

/* "h2nx start.txt" beside the saves */
typedef struct {
    StartMode mode;
    char image[1024];
    uint64_t image_size;    /* the image was checked at this size */
    int cpu_mhz;            /* 0: the system's own speed */
} StartConf;

void start_conf_load(StartConf *c, const char *dir);
int start_conf_save(const StartConf *c, const char *dir);

/* The data folder for a program at nro_dir: itself, but a .nro put straight
 * in /switch or at the card's root gets /switch/h2nx, not saves and logs
 * spread among other homebrew. */
void start_data_dir(const char *nro_dir, char *dir, size_t dir_n);

/* places: where an image may be, n of them, the first is looked in first.
 * image: the image found (START_DISC, START_RESUME, START_NEW). */
StartState start_state(const StartConf *c, const char *game, const char *const *places, int n, char *image,
                       size_t image_n);

#endif
