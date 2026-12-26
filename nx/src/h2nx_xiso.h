/* h2nx_xiso.h -- reading an Xbox disc image (XDVDFS), whole or in parts. */
#ifndef H2NX_XISO_H
#define H2NX_XISO_H

#include <stddef.h>
#include <stdint.h>

#define XISO_PARTS_MAX 32
#define XISO_NAME_MAX  512

typedef struct {
    int fd[XISO_PARTS_MAX];
    uint64_t at[XISO_PARTS_MAX + 1];    /* where each part begins; the last: the image's size */
    int parts;
    uint64_t base;                      /* the game partition's first byte */
    uint32_t root_sector, root_size;
} Xiso;

typedef struct {
    char path[XISO_NAME_MAX];           /* maps/shared.map */
    uint64_t offset;                    /* in the image */
    uint32_t size;
} XisoFile;

typedef struct {
    XisoFile *file;
    int count, room;
    uint64_t total;                     /* bytes in all of them */
} XisoList;

/* PATH is an image, or the first part of one (name.00, then name.01, ...).
 * 1, or 0 with the reason in err. */
int xiso_open(Xiso *x, const char *path, char *err, size_t err_n);
void xiso_close(Xiso *x);
/* n bytes at offset of the image: 1 if all of them were read */
int xiso_read(const Xiso *x, uint64_t offset, void *out, size_t n);
/* How the parts are read. NULL (at start): this file's own, with lseek and
 * read, for one thread at a time. h2nx_disc_nx.c gives the Switch's, which
 * reads at an offset, from any thread. */
typedef struct {
    int (*open)(int part, const char *path, uint64_t *size);        /* 1: open */
    int (*read)(int part, uint64_t offset, void *out, size_t n);    /* 1: all n read */
    void (*close)(int part);
} XisoIo;
extern const XisoIo *g_xiso_io;
/* Every file of the disc. Nothing in the image is trusted: a name that would
 * leave the folder, a loop or a file past the image's end is an error. */
int xiso_list(const Xiso *x, XisoList *out, char *err, size_t err_n);
void xiso_list_free(XisoList *l);
const XisoFile *xiso_find(const XisoList *l, const char *path);     /* any case */

#endif
