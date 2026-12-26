/*
 * h2nx_install.c -- the disc image: checked, and unpacked to the card if the
 * player wants (as haloce-nx does for Halo). Playing from the image needs
 * none of it (h2nx_disc.c); unpacked, the image can be deleted.
 *
 * Interrupted (battery, HOME, a full card), it carries on at the next start:
 * game/.unpacking is there until every file is, each file is written as
 * NAME.part and renamed when complete, and a file already there at its size
 * is not written again. game/.unpacked says it is all there.
 *
 * A file is given its whole size before its first byte: the card's file
 * system then finds its room once, rather than a cluster at a time at each
 * write, and a card too full says so at once.
 *
 * Portable C, tested on the desktop (nx/tests/install_test.c).
 */
#define _FILE_OFFSET_BITS 64
#include "h2nx_install.h"
#include "h2nx_xiso.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define BLOCK       (8u << 20)
#define SPARE       (64ull << 20)       /* free space to leave for saves and caches */
#define XBE_MAX     (16u << 20)

/* default.xbe as the disc has it, and as update 1.5 leaves it
 * (installer/patches/tu15-manifest.json) */
static const char *const k_xbe_sha256[] = {
    "03215919bb7163259257d361f4c7bf802a7ab12aa85e2689436369b5c427935d",
    "21b207e7efdacaf6124a0822837f8be570766a42505057f7fd2d2ba8f409c4fd",
};
/* never taken from the disc: the build's are 1.5, the disc's 1.0 */
static const char *const k_from_build[] = { "default.xbe", "downloader.xbe" };

/* The folders a file is in. */
static void make_folders(char *path)
{
    char *s;
    for (s = strchr(path + 1, '/'); s; s = strchr(s + 1, '/')) {
        *s = 0;
        mkdir(path, 0755);      /* "sdmc:" and those there already fail, and that is fine */
        *s = '/';
    }
}

static int touch(const char *game, const char *name)
{
    char p[1024];
    int fd;
    snprintf(p, sizeof p, "%s/%s", game, name);
    fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    return fd >= 0 && close(fd) == 0;
}

static int right_disc(const Xiso *x, const XisoList *l, InstallJob *job)
{
    const XisoFile *f = xiso_find(l, "default.xbe");
    uint8_t sum[32], *data;
    char hex[65];
    size_t i;
    int ok = 0;
    if (!f || !f->size || f->size > XBE_MAX || !(data = malloc(f->size)))
        return 0;
    if (xiso_read(x, f->offset, data, f->size)) {
        job->sha256(sum, data, f->size);
        for (i = 0; i < 32; i++)
            snprintf(hex + 2 * i, 3, "%02x", sum[i]);
        for (i = 0; i < sizeof k_xbe_sha256 / sizeof k_xbe_sha256[0]; i++)
            ok |= !strcmp(hex, k_xbe_sha256[i]);
    }
    free(data);
    return ok;
}

static int from_build(const char *path)
{
    size_t i;
    for (i = 0; i < sizeof k_from_build / sizeof k_from_build[0]; i++)
        if (!strcasecmp(path, k_from_build[i]))
            return 1;
    return 0;
}

static int there(const char *path, uint32_t size)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && (uint64_t)st.st_size == size;
}

static InstallResult copy_file(const Xiso *x, const XisoFile *f, const char *path, uint8_t *block, uint64_t *done,
                               uint64_t total, InstallJob *job)
{
    char part[1100];
    uint64_t at = f->offset;
    uint32_t left = f->size;
    InstallResult r = INSTALL_OK;
    int fd;
    snprintf(part, sizeof part, "%s.part", path);
    fd = open(part, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || (f->size && ftruncate(fd, (off_t)f->size) != 0))
        r = INSTALL_WRITE_FAILED;
    while (r == INSTALL_OK && left) {
        size_t n = left < BLOCK ? left : BLOCK, put = 0;
        if (!xiso_read(x, at, block, n)) {
            r = INSTALL_BAD_IMAGE;
            break;
        }
        while (put < n) {
            ssize_t w = write(fd, block + put, n - put);
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0) {
                r = INSTALL_WRITE_FAILED;
                break;
            }
            put += (size_t)w;
        }
        at += n;
        left -= (uint32_t)n;
        *done += put;
        if (r == INSTALL_OK && !job->progress(job->ctx, f->path, *done, total))
            r = INSTALL_STOPPED;
    }
    if (fd >= 0 && close(fd) != 0 && r == INSTALL_OK)
        r = INSTALL_WRITE_FAILED;
    if (r == INSTALL_OK) {
        remove(path);                   /* the card's file system renames onto nothing that is there */
        if (rename(part, path) != 0)
            r = INSTALL_WRITE_FAILED;
    }
    if (r != INSTALL_OK) {
        remove(part);
        if (r != INSTALL_STOPPED)
            snprintf(job->detail, sizeof job->detail, "%.250s", f->path);
    }
    return r;
}

/* The image open and listed, and the right disc; closed again if not. */
static InstallResult open_disc(const char *image, Xiso *x, XisoList *l, InstallJob *job)
{
    job->detail[0] = 0;
    if (!xiso_open(x, image, job->detail, sizeof job->detail))
        return INSTALL_BAD_IMAGE;
    if (!xiso_list(x, l, job->detail, sizeof job->detail)) {
        xiso_close(x);
        return INSTALL_BAD_IMAGE;
    }
    if (!right_disc(x, l, job)) {
        xiso_list_free(l);
        xiso_close(x);
        return INSTALL_WRONG_DISC;
    }
    return INSTALL_OK;
}

InstallResult install_check(const char *image, InstallJob *job)
{
    Xiso x;
    XisoList l;
    InstallResult r = open_disc(image, &x, &l, job);
    if (r == INSTALL_OK) {
        xiso_list_free(&l);
        xiso_close(&x);
    }
    return r;
}

InstallResult install_run(const char *image, const char *game, InstallJob *job)
{
    Xiso x;
    XisoList l;
    InstallResult r;
    struct statvfs vfs;
    uint8_t *block = NULL;
    uint64_t total = 0, left = 0, done = 0;
    char path[1024];
    int i;

    if ((r = open_disc(image, &x, &l, job)) != INSTALL_OK)
        return r;
    mkdir(game, 0755);
    for (i = 0; i < l.count; i++) {
        if (from_build(l.file[i].path))
            continue;
        snprintf(path, sizeof path, "%s/%s", game, l.file[i].path);
        total += l.file[i].size;
        if (!there(path, l.file[i].size))
            left += l.file[i].size;
    }
    if (statvfs(game, &vfs) == 0) {
        job->need = left + SPARE;
        job->free = (uint64_t)vfs.f_bavail * (vfs.f_frsize ? vfs.f_frsize : vfs.f_bsize);
        if (left && job->free < job->need) {
            r = INSTALL_NO_SPACE;
            goto done;
        }
    }
    /* on a page of its own: the card's service then maps it, and copies nothing */
    if (!(block = aligned_alloc(4096, BLOCK)) || !touch(game, ".unpacking")) {
        r = INSTALL_WRITE_FAILED;
        snprintf(job->detail, sizeof job->detail, "%s/.unpacking", game);
        goto done;
    }
    for (i = 0; i < l.count && r == INSTALL_OK; i++) {
        const XisoFile *f = &l.file[i];
        if (from_build(f->path))
            continue;
        snprintf(path, sizeof path, "%s/%s", game, f->path);
        if (there(path, f->size)) {
            done += f->size;
            continue;
        }
        if (!job->progress(job->ctx, f->path, done, total)) {
            r = INSTALL_STOPPED;
            break;
        }
        make_folders(path);
        r = copy_file(&x, f, path, block, &done, total, job);
    }
    if (r == INSTALL_OK) {
        snprintf(path, sizeof path, "%s/.unpacking", game);
        if (!touch(game, ".unpacked") || remove(path) != 0) {
            snprintf(job->detail, sizeof job->detail, "%.250s", path);
            r = INSTALL_WRITE_FAILED;
        }
    }
done:
    free(block);
    xiso_list_free(&l);
    xiso_close(&x);
    return r;
}

/* Each part of an image in turn: does(path, size), its size in all. */
static uint64_t each_part(const char *image, int delete)
{
    char p[1024];
    size_t len = strlen(image);
    int split = len > 3 && !strcmp(image + len - 3, ".00"), n;
    uint64_t sum = 0;
    for (n = 0; n < (split ? XISO_PARTS_MAX : 1); n++) {
        struct stat st;
        if (split)
            snprintf(p, sizeof p, "%.*s.%02d", (int)(len - 3), image, n);
        else
            snprintf(p, sizeof p, "%s", image);
        if (stat(p, &st) != 0)
            break;
        if (!delete || remove(p) == 0)
            sum += (uint64_t)st.st_size;
    }
    return sum;
}

uint64_t install_delete_image(const char *image) { return each_part(image, 1); }
uint64_t install_image_size(const char *image) { return each_part(image, 0); }
