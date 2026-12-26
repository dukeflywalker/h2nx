/*
 * h2nx_disc.c -- the game's files read straight from the disc image, as a drive.
 *
 * The Xbox read them from its DVD the same way: each file is one run of bytes
 * on the disc, so a read here is one read of the image. Nothing is copied to
 * the card first, and the start does not wait for an installation.
 *
 * Read ahead: a request to the SD card costs about the same whatever its
 * size, up to some hundred KB. When a file is read in small pieces one after
 * the other (movies, sounds), the next 512 KB are taken at once. Reads that
 * jump about, and large ones, go through as they are.
 */
#include "h2nx_disc.h"
#include "h2nx_xiso.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define AHEAD       (512u << 10)
#define AHEAD_SMALL (128u << 10)        /* a read smaller than this counts as small */
#define OVERLAYS    4

static Xiso s_x;
static XisoList s_l;
static int s_mounted;
static struct { char name[64]; const uint8_t *data; size_t n; } s_over[OVERLAYS];
static int s_overs;

/* "disc:/Maps\\Shared.map" -> "Maps/Shared.map" */
static int clean(const char *path, char *out, size_t n)
{
    const char *colon = strchr(path, ':');
    size_t i = 0;
    if (colon)
        path = colon + 1;
    for (;;) {
        while (*path == '/' || *path == '\\')
            path++;
        if (path[0] == '.' && (path[1] == '/' || path[1] == '\\' || !path[1])) {
            path++;
            continue;
        }
        if (!*path)
            break;
        if (i) {
            if (i + 1 >= n)
                return 0;
            out[i++] = '/';
        }
        while (*path && *path != '/' && *path != '\\') {
            if (i + 1 >= n)
                return 0;
            out[i++] = *path++;
        }
    }
    out[i] = 0;
    return 1;
}

int disc_mount(const char *image, char *err, size_t err_n)
{
    disc_unmount();
    if (!xiso_open(&s_x, image, err, err_n))
        return 0;
    if (!xiso_list(&s_x, &s_l, err, err_n)) {
        xiso_close(&s_x);
        return 0;
    }
    s_mounted = 1;
    return 1;
}

void disc_unmount(void)
{
    if (!s_mounted)
        return;
    xiso_list_free(&s_l);
    xiso_close(&s_x);
    s_mounted = 0;
}

int disc_overlay(const char *name, const void *data, size_t n)
{
    int i;
    for (i = 0; i < s_overs && strcasecmp(s_over[i].name, name); i++)
        ;
    if (i == OVERLAYS || strlen(name) >= sizeof s_over[i].name)
        return 0;
    snprintf(s_over[i].name, sizeof s_over[i].name, "%s", name);
    s_over[i].data = data;
    s_over[i].n = n;
    if (i == s_overs)
        s_overs++;
    return 1;
}

static int find_over(const char *p)
{
    int i;
    for (i = 0; i < s_overs; i++)
        if (!strcasecmp(s_over[i].name, p))
            return i;
    return -1;
}

static int is_dir(const char *p)
{
    size_t n = strlen(p);
    int i;
    if (!n)
        return 1;
    for (i = 0; i < s_l.count; i++)
        if (!strncasecmp(s_l.file[i].path, p, n) && s_l.file[i].path[n] == '/')
            return 1;
    return 0;
}

int disc_stat(const char *path, DiscStat *st)
{
    char p[XISO_NAME_MAX];
    const XisoFile *f;
    int o;
    st->is_dir = 0;
    st->size = 0;
    if (!clean(path, p, sizeof p))
        return 0;
    if ((o = find_over(p)) >= 0) {
        st->size = s_over[o].n;
        return 1;
    }
    if ((f = xiso_find(&s_l, p)) != NULL) {
        st->size = f->size;
        return 1;
    }
    return st->is_dir = is_dir(p);
}

int disc_open(DiscFile *f, const char *path)
{
    char p[XISO_NAME_MAX];
    const XisoFile *x;
    int o;
    memset(f, 0, sizeof *f);
    f->last_end = UINT64_MAX;
    if (!clean(path, p, sizeof p))
        return 0;
    if ((o = find_over(p)) >= 0) {
        f->mem = s_over[o].data;
        f->size = s_over[o].n;
        return 1;
    }
    if (!(x = xiso_find(&s_l, p)))
        return 0;
    f->offset = x->offset;
    f->size = x->size;
    return 1;
}

void disc_close(DiscFile *f)
{
    free(f->ahead);
    f->ahead = NULL;
}

int64_t disc_read(DiscFile *f, void *out, size_t n)
{
    uint8_t *to = out;
    size_t done = 0;
    if (f->pos >= f->size)
        return 0;
    if (n > f->size - f->pos)
        n = (size_t)(f->size - f->pos);
    if (f->mem) {
        memcpy(out, f->mem + f->pos, n);
        f->pos += n;
        return (int64_t)n;
    }
    while (done < n) {
        uint64_t at = f->pos;
        size_t left = n - done;
        if (f->ahead_n && at >= f->ahead_at && at < f->ahead_at + f->ahead_n) {
            size_t have = (size_t)(f->ahead_at + f->ahead_n - at);
            if (have > left)
                have = left;
            memcpy(to + done, f->ahead + (at - f->ahead_at), have);
            done += have;
            f->pos += have;
            continue;
        }
        /* small, and going on from the read before: the next stretch at once */
        if (left < AHEAD_SMALL && at == (done ? at : f->last_end) &&
            (f->ahead || (f->ahead = malloc(AHEAD)) != NULL)) {
            uint32_t take = f->size - at < AHEAD ? (uint32_t)(f->size - at) : AHEAD;
            f->ahead_n = 0;
            if (xiso_read(&s_x, f->offset + at, f->ahead, take)) {
                f->ahead_at = at;
                f->ahead_n = take;
                continue;
            }
            return done ? (int64_t)done : -1;
        }
        if (!xiso_read(&s_x, f->offset + at, to + done, left))
            return done ? (int64_t)done : -1;
        done += left;
        f->pos += left;
    }
    f->last_end = f->pos;
    return (int64_t)done;
}

int64_t disc_seek(DiscFile *f, int64_t to, int whence)
{
    int64_t from = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t)f->pos : (int64_t)f->size;
    if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END)
        return -1;
    if (to < -from)
        return -1;
    f->pos = (uint64_t)(from + to);
    return (int64_t)f->pos;
}

int disc_opendir(DiscDir *d, const char *path)
{
    char p[XISO_NAME_MAX];
    d->cursor = 0;
    if (!clean(path, p, sizeof p) || strlen(p) + 2 > sizeof d->prefix || !is_dir(p) || find_over(p) >= 0)
        return 0;
    snprintf(d->prefix, sizeof d->prefix, "%.250s%s", p, *p ? "/" : "");
    return 1;
}

/* The entry of the folder that file i is, or is in: its name's length, or 0. */
static size_t entry_of(int i, const char *prefix, size_t plen, const char **name, int *dir)
{
    const char *s = s_l.file[i].path, *slash;
    if (strncasecmp(s, prefix, plen))
        return 0;
    s += plen;
    slash = strchr(s, '/');
    *name = s;
    *dir = slash != NULL;
    return slash ? (size_t)(slash - s) : strlen(s);
}

int disc_readdir(DiscDir *d, char *name, size_t name_n, DiscStat *st)
{
    size_t plen = strlen(d->prefix);
    while (d->cursor < s_l.count) {
        const char *s, *t;
        int i = d->cursor++, dir, j, jdir;
        size_t n = entry_of(i, d->prefix, plen, &s, &dir);
        if (!n || n >= name_n)
            continue;
        for (j = 0; dir && j < i; j++) {            /* a folder: once, at its first file */
            size_t m = entry_of(j, d->prefix, plen, &t, &jdir);
            if (jdir && m == n && !strncasecmp(s, t, n))
                break;
        }
        if (dir && j < i)
            continue;
        memcpy(name, s, n);
        name[n] = 0;
        st->is_dir = dir;
        st->size = dir ? 0 : s_l.file[i].size;
        if (!dir && !plen && (j = find_over(name)) >= 0)
            st->size = s_over[j].n;
        return 1;
    }
    return 0;
}
