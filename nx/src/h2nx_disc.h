/* h2nx_disc.h -- the game's files read straight from the disc image, as a drive.
 *
 * One image is mounted for the life of the program; after that everything here
 * only reads, from any thread. h2nx_disc_nx.c makes it "disc:" on the Switch,
 * so the toolkit's open(), stat() and opendir() find the game there as they
 * would in a folder. */
#ifndef H2NX_DISC_H
#define H2NX_DISC_H

#include <stddef.h>
#include <stdint.h>

/* 1, or 0 with the reason in err */
int disc_mount(const char *image, char *err, size_t err_n);
void disc_unmount(void);
/* A file held in memory in place of the disc's of that name (the 1.5
 * executables). data must stay. Before or after disc_mount. */
int disc_overlay(const char *name, const void *data, size_t n);

/* Paths: "maps/shared.map", any case, / or \, with or without "disc:" and a
 * leading slash. "" is the disc's root. */
typedef struct { int is_dir; uint64_t size; } DiscStat;
int disc_stat(const char *path, DiscStat *st);          /* 1 if it is there */

typedef struct {
    const uint8_t *mem;         /* an overlay's bytes, or NULL */
    uint64_t offset, size, pos;
    uint64_t last_end;          /* where the read before this one ended */
    uint8_t *ahead;             /* read ahead, once reads follow one another */
    uint64_t ahead_at;
    uint32_t ahead_n;
} DiscFile;
int disc_open(DiscFile *f, const char *path);           /* 1: open */
void disc_close(DiscFile *f);
int64_t disc_read(DiscFile *f, void *out, size_t n);    /* bytes; 0 at the end; -1: the image can't be read */
int64_t disc_seek(DiscFile *f, int64_t to, int whence); /* the new position, or -1 */

/* The folder's next entry after *cursor (0 at first): 1, or 0 at its end. */
typedef struct { char prefix[256]; int cursor; } DiscDir;
int disc_opendir(DiscDir *d, const char *path);
int disc_readdir(DiscDir *d, char *name, size_t name_n, DiscStat *st);

#endif
