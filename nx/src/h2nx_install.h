/* h2nx_install.h -- the disc image: checked, and unpacked to the card if the player wants. */
#ifndef H2NX_INSTALL_H
#define H2NX_INSTALL_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    INSTALL_OK,
    INSTALL_WRONG_DISC,     /* not Halo 2 for USA/Europe */
    INSTALL_BAD_IMAGE,      /* not an image, damaged or incomplete: detail says */
    INSTALL_NO_SPACE,       /* need: bytes the card must have free */
    INSTALL_WRITE_FAILED,   /* detail: the file */
    INSTALL_STOPPED         /* progress() said so: the next start carries on */
} InstallResult;

typedef struct {
    /* the file being written, and the bytes done of all; 0 stops the copy */
    int (*progress)(void *ctx, const char *file, uint64_t done, uint64_t total);
    void (*sha256)(void *out32, const void *data, size_t n);
    void *ctx;
    uint64_t need, free;    /* out: INSTALL_NO_SPACE */
    char detail[256];       /* out */
} InstallJob;

/* Is it Halo 2 for USA/Europe, and all there? Reads its folders and default.xbe. */
InstallResult install_check(const char *image, InstallJob *job);
/* Its files to game/, but for the executables the build has (h2nx_xbe.h). */
InstallResult install_run(const char *image, const char *game, InstallJob *job);
/* Deletes the image, every part of it; returns the bytes that frees. */
uint64_t install_delete_image(const char *image);
uint64_t install_image_size(const char *image);

#endif
