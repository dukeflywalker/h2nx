/*
 * h2nx_disc_nx.c -- "disc:", the disc image as a drive of the Switch's C library.
 *
 * newlib hands open(), stat(), opendir() and the rest of a path that begins
 * with "disc:" to the functions here, so the toolkit's file layer
 * (kernel_file.c, kernel_path.c) reads the game from the image without
 * knowing it: H2NX_GAME_DIR=disc: is all it takes.
 */
#if defined(__SWITCH__)
#include <sys/iosupport.h>
#include <sys/param.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <switch.h>

#include "h2nx_disc.h"
#include "h2nx_disc_nx.h"
#include "h2nx_xiso.h"

/* ---- the image's parts: read at an offset, by any thread, no lock -------- */

static struct { FsFile f; bool open; } s_part[XISO_PARTS_MAX];

static int part_open(int part, const char *path, uint64_t *size)
{
    char fs_path[FS_MAX_PATH];
    FsFileSystem *fs = NULL;
    s64 n = 0;
    if (fsdevTranslatePath(path, &fs, fs_path) != 0 || !fs)
        return 0;
    if (R_FAILED(fsFsOpenFile(fs, fs_path, FsOpenMode_Read, &s_part[part].f)))
        return 0;
    if (R_FAILED(fsFileGetSize(&s_part[part].f, &n)) || n <= 0) {
        fsFileClose(&s_part[part].f);
        return 0;
    }
    s_part[part].open = true;
    *size = (uint64_t)n;
    return 1;
}

static int part_read(int part, uint64_t offset, void *out, size_t n)
{
    u8 *to = out;
    while (n) {
        u64 got = 0;
        if (R_FAILED(fsFileRead(&s_part[part].f, (s64)offset, to, n, FsReadOption_None, &got)) || !got)
            return 0;
        to += got;
        offset += got;
        n -= got;
    }
    return 1;
}

static void part_close(int part)
{
    if (s_part[part].open)
        fsFileClose(&s_part[part].f);
    s_part[part].open = false;
}

static const XisoIo s_io = { part_open, part_read, part_close };

/* ---- the device ----------------------------------------------------------- */

static void fill(struct stat *out, const DiscStat *st)
{
    memset(out, 0, sizeof *out);
    out->st_mode = st->is_dir ? S_IFDIR | S_IRWXU | S_IRWXG | S_IRWXO
                              : S_IFREG | S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH;
    out->st_nlink = 1;
    out->st_size = (off_t)st->size;
    out->st_blksize = 2048;
    out->st_blocks = (blkcnt_t)((st->size + 511) / 512);
    out->st_atime = out->st_mtime = out->st_ctime = 1099958400;     /* 9 November 2004 */
}

static int d_open(struct _reent *r, void *file, const char *path, int flags, int mode)
{
    DiscStat st;
    (void)mode;
    if ((flags & O_ACCMODE) != O_RDONLY || (flags & O_TRUNC)) {
        r->_errno = EROFS;
        return -1;
    }
    if (disc_open(file, path))
        return 0;
    r->_errno = disc_stat(path, &st) ? EISDIR : ENOENT;
    return -1;
}

static int d_close(struct _reent *r, void *fd)
{
    (void)r;
    disc_close(fd);
    return 0;
}

static ssize_t d_read(struct _reent *r, void *fd, char *ptr, size_t len)
{
    int64_t n = disc_read(fd, ptr, len);
    if (n < 0)
        r->_errno = EIO;
    return (ssize_t)n;
}

static off_t d_seek(struct _reent *r, void *fd, off_t pos, int dir)
{
    int64_t n = disc_seek(fd, pos, dir);
    if (n < 0)
        r->_errno = EINVAL;
    return (off_t)n;
}

static int d_fstat(struct _reent *r, void *fd, struct stat *st)
{
    DiscStat d = { 0, ((const DiscFile *)fd)->size };
    (void)r;
    fill(st, &d);
    return 0;
}

static int d_stat(struct _reent *r, const char *path, struct stat *st)
{
    DiscStat d;
    if (!disc_stat(path, &d)) {
        r->_errno = ENOENT;
        return -1;
    }
    fill(st, &d);
    return 0;
}

static DIR_ITER *d_diropen(struct _reent *r, DIR_ITER *it, const char *path)
{
    if (disc_opendir(it->dirStruct, path))
        return it;
    r->_errno = ENOENT;
    return NULL;
}

static int d_dirreset(struct _reent *r, DIR_ITER *it)
{
    (void)r;
    ((DiscDir *)it->dirStruct)->cursor = 0;
    return 0;
}

static int d_dirnext(struct _reent *r, DIR_ITER *it, char *name, struct stat *st)
{
    DiscStat d;
    if (!disc_readdir(it->dirStruct, name, NAME_MAX, &d)) {
        r->_errno = ENOENT;         /* the end, as libnx's own devices say it */
        return -1;
    }
    if (st)
        fill(st, &d);
    return 0;
}

static int d_dirclose(struct _reent *r, DIR_ITER *it)
{
    (void)r; (void)it;
    return 0;
}

/* Free space: the SD card's, as when the game's files were in a folder there. */
static int d_statvfs(struct _reent *r, const char *path, struct statvfs *out)
{
    (void)path;
    if (statvfs("sdmc:/", out) == 0)
        return 0;
    r->_errno = EIO;
    return -1;
}

static const devoptab_t s_dev = {
    .name = "disc",
    .structSize = sizeof(DiscFile),
    .open_r = d_open,
    .close_r = d_close,
    .read_r = d_read,
    .seek_r = d_seek,
    .fstat_r = d_fstat,
    .stat_r = d_stat,
    .lstat_r = d_stat,
    .dirStateSize = sizeof(DiscDir),
    .diropen_r = d_diropen,
    .dirreset_r = d_dirreset,
    .dirnext_r = d_dirnext,
    .dirclose_r = d_dirclose,
    .statvfs_r = d_statvfs,
};

void h2nx_disc_io(void) { g_xiso_io = &s_io; }

int h2nx_disc_device(void)
{
    return FindDevice("disc:") >= 0 || AddDevice(&s_dev) >= 0;
}
#endif
