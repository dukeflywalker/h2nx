/*
 * h2nx_xiso.c -- reading an Xbox disc image (XDVDFS), whole or in parts.
 *
 * The format as halo2-native-tu15/installer/tu15_install.py reads it, which
 * does the same on the computer: 2048-byte sectors counted from the game
 * partition, a volume descriptor at sector 32, folders as binary trees of
 * entries. An image can be split (name.00, name.01, ...): a FAT32 card takes
 * no file of 4 GB or more, and Halo 2's disc is larger.
 */
#define _FILE_OFFSET_BITS 64
#include "h2nx_xiso.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define SECTOR      2048u
#define TABLE_MAX   (4u << 20)      /* a folder's table; Halo 2's largest is a few KB */
#define DEPTH_MAX   16
#define FILES_MAX   65536

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

const XisoIo *g_xiso_io;

int xiso_read(const Xiso *x, uint64_t offset, void *out, size_t n)
{
    uint8_t *to = out;
    int i = 0;
    if (offset > x->at[x->parts] || n > x->at[x->parts] - offset)
        return 0;
    while (n) {
        uint64_t in_part;
        size_t want;
        while (i < x->parts && offset >= x->at[i + 1])
            i++;
        if (i == x->parts)
            return 0;
        in_part = offset - x->at[i];
        want = x->at[i + 1] - offset < n ? (size_t)(x->at[i + 1] - offset) : n;
        if (g_xiso_io) {
            if (!g_xiso_io->read(i, in_part, to, want))
                return 0;
            to += want;
            offset += want;
            n -= want;
            continue;
        }
        if (lseek(x->fd[i], (off_t)in_part, SEEK_SET) != (off_t)in_part)
            return 0;
        while (want) {
            ssize_t got = read(x->fd[i], to, want);
            if (got < 0 && errno == EINTR)
                continue;
            if (got <= 0)
                return 0;
            to += got;
            offset += (uint64_t)got;
            n -= (size_t)got;
            want -= (size_t)got;
        }
    }
    return 1;
}

static int add_part(Xiso *x, const char *path)
{
    struct stat st;
    int fd;
    uint64_t size;
    if (g_xiso_io) {
        if (!g_xiso_io->open(x->parts, path, &size) || !size)
            return 0;
        x->at[x->parts + 1] = x->at[x->parts] + size;
        x->parts++;
        return 1;
    }
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        return 0;
    }
    x->fd[x->parts] = fd;
    x->at[x->parts + 1] = x->at[x->parts] + (uint64_t)st.st_size;
    x->parts++;
    return 1;
}

int xiso_open(Xiso *x, const char *path, char *err, size_t err_n)
{
    /* plain, XGD2 (Halo 2 as redump has it), XGD1, XGD3 */
    static const uint64_t bases[] = { 0, 0xFD90000, 0x18300000, 0x2080000 };
    uint8_t vol[0x1C];
    char next[1024];
    size_t len = strlen(path), i;

    memset(x, 0, sizeof *x);
    if (len >= sizeof next || !add_part(x, path)) {
        snprintf(err, err_n, "can't open %s", path);
        return 0;
    }
    if (len > 3 && !strcmp(path + len - 3, ".00")) {
        int n;
        for (n = 1; n < XISO_PARTS_MAX; n++) {
            snprintf(next, sizeof next, "%.*s.%02d", (int)(len - 3), path, n);
            if (!add_part(x, next))
                break;
        }
    }
    for (i = 0; i < sizeof bases / sizeof bases[0]; i++) {
        if (xiso_read(x, bases[i] + 32 * SECTOR, vol, sizeof vol) &&
            !memcmp(vol, "MICROSOFT*XBOX*MEDIA", 20)) {
            x->base = bases[i];
            x->root_sector = rd32(vol + 20);
            x->root_size = rd32(vol + 24);
            return 1;
        }
    }
    xiso_close(x);
    snprintf(err, err_n, "not an Xbox disc image");
    return 0;
}

void xiso_close(Xiso *x)
{
    int i;
    for (i = 0; i < x->parts; i++)
        if (g_xiso_io)
            g_xiso_io->close(i);
        else
            close(x->fd[i]);
    x->parts = 0;
}

/* A name on the disc that is one name in a folder on the card, and no more. */
static int name_ok(const char *s, size_t n)
{
    size_t i;
    if (!n || (n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.'))
        return 0;
    for (i = 0; i < n; i++)
        if ((unsigned char)s[i] < 32 || strchr("/\\:*?\"<>|", s[i]))
            return 0;
    return 1;
}

static int add_file(XisoList *l, const char *path, uint64_t offset, uint32_t size)
{
    XisoFile *f;
    if (l->count == l->room) {
        int room = l->room ? l->room * 2 : 256;
        if (room > FILES_MAX || !(f = realloc(l->file, (size_t)room * sizeof *f)))
            return 0;
        l->file = f;
        l->room = room;
    }
    f = &l->file[l->count++];
    snprintf(f->path, sizeof f->path, "%s", path);
    f->offset = offset;
    f->size = size;
    l->total += size;
    return 1;
}

static int walk(const Xiso *x, XisoList *l, uint32_t sector, uint32_t size, const char *prefix, int depth,
                char *err, size_t err_n)
{
    uint8_t *table, *seen;
    uint32_t *stack, top = 0, cells = size / 4 + 1;
    uint64_t end = x->at[x->parts];
    int ok = 0;

    if (!size)
        return 1;
    if (depth > DEPTH_MAX || size > TABLE_MAX) {
        snprintf(err, err_n, "the disc image is damaged (a folder that can't be)");
        return 0;
    }
    table = malloc(size);
    seen = calloc(cells, 1);
    stack = malloc((size_t)cells * 2 * sizeof *stack);      /* each cell read once puts at most two there */
    if (!table || !seen || !stack) {
        snprintf(err, err_n, "out of memory");
        goto done;
    }
    if (!xiso_read(x, x->base + (uint64_t)sector * SECTOR, table, size)) {
        snprintf(err, err_n, "the disc image is incomplete");
        goto done;
    }
    stack[top++] = 0;
    while (top) {
        uint32_t cell = stack[--top], at = cell * 4;
        uint16_t left, right;
        uint32_t start, length;
        uint8_t attr, nlen;
        char path[XISO_NAME_MAX];
        if (cell >= cells || at + 14 > size || seen[cell])
            continue;
        seen[cell] = 1;
        left = rd16(table + at);
        right = rd16(table + at + 2);
        start = rd32(table + at + 4);
        length = rd32(table + at + 8);
        attr = table[at + 12];
        nlen = table[at + 13];
        if (left == 0xFFFF && right == 0xFFFF && start == 0xFFFFFFFFu)
            continue;                                       /* an empty folder's padding */
        if (at + 14 + nlen > size || !name_ok((const char *)table + at + 14, nlen) ||
            strlen(prefix) + nlen + 2 > sizeof path) {
            snprintf(err, err_n, "the disc image is damaged (a name that can't be)");
            goto done;
        }
        snprintf(path, sizeof path, "%s%.*s", prefix, (int)nlen, (const char *)table + at + 14);
        if (attr & 0x10) {
            strcat(path, "/");
            if (!walk(x, l, start, length, path, depth + 1, err, err_n))
                goto done;
        } else {
            uint64_t offset = x->base + (uint64_t)start * SECTOR;
            if (length && (offset > end || length > end - offset)) {
                snprintf(err, err_n, "the disc image is incomplete (%s)", path);
                goto done;
            }
            if (!add_file(l, path, offset, length)) {
                snprintf(err, err_n, "out of memory");
                goto done;
            }
        }
        if (left && left != 0xFFFF)
            stack[top++] = left;
        if (right && right != 0xFFFF)
            stack[top++] = right;
    }
    ok = 1;
done:
    free(table);
    free(seen);
    free(stack);
    return ok;
}

/* in the order they lie on the disc: one long read, no seeking about */
static int by_offset(const void *a, const void *b)
{
    const XisoFile *f = a, *g = b;
    return f->offset < g->offset ? -1 : f->offset > g->offset;
}

int xiso_list(const Xiso *x, XisoList *out, char *err, size_t err_n)
{
    memset(out, 0, sizeof *out);
    if (!walk(x, out, x->root_sector, x->root_size, "", 0, err, err_n)) {
        xiso_list_free(out);
        return 0;
    }
    if (out->count)
        qsort(out->file, (size_t)out->count, sizeof *out->file, by_offset);
    return 1;
}

void xiso_list_free(XisoList *l)
{
    free(l->file);
    memset(l, 0, sizeof *l);
}

const XisoFile *xiso_find(const XisoList *l, const char *path)
{
    int i;
    for (i = 0; i < l->count; i++)
        if (!strcasecmp(l->file[i].path, path))
            return &l->file[i];
    return NULL;
}
