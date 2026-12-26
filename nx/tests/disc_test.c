/* The disc image as a drive, the start's decisions and the executables' pack (nx/src/h2nx_disc.c, h2nx_start.c,
 * h2nx_xbe.c). Run by tests/setup/test_sd_image.py on made-up discs.
 *
 *   disc_test read IMAGE FOLDER [XBE_PACK]   every file of IMAGE against FOLDER's, read every way
 *   disc_test ls IMAGE PATH                  a folder's entries
 *   disc_test state DIR PLACE...             what a start finds
 *   disc_test datadir NRO_DIR
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/h2nx_disc.h"
#include "../src/h2nx_start.h"
#include "../src/h2nx_xbe.h"

#define FAIL(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)

static uint8_t *load(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    uint8_t *d;
    if (!f)
        FAIL("no %s", path);
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    rewind(f);
    d = malloc(*n + 1);
    if (fread(d, 1, *n, f) != *n)
        FAIL("short %s", path);
    fclose(f);
    return d;
}

static void same(const char *path, const uint8_t *want, size_t size)
{
    static uint8_t got[3 << 20];
    DiscFile f;
    DiscStat st;
    int pass, i;
    if (!disc_stat(path, &st) || st.is_dir || st.size != size)
        FAIL("%s: stat says %llu, not %zu", path, (unsigned long long)st.size, size);
    for (pass = 0; pass < 4; pass++) {      /* one after the other, in pieces of several sizes, then jumping about */
        static const size_t piece[] = { 700, 4096, 200000, 0 };
        size_t at = 0;
        if (!disc_open(&f, path))
            FAIL("%s: can't open", path);
        for (i = 0; piece[pass] ? 1 : i < 300; i++) {
            size_t n = piece[pass] ? piece[pass] : (size_t)rand() % (rand() % 3 ? 5000 : 900000), left;
            int64_t r;
            if (!piece[pass] && rand() % 3 && size) {
                at = (size_t)rand() % (size + 10);
                if (disc_seek(&f, (int64_t)at, SEEK_SET) != (int64_t)at)
                    FAIL("%s: seek", path);
            }
            left = at < size ? size - at : 0;
            r = disc_read(&f, got, n);
            if (r != (int64_t)(n < left ? n : left) || memcmp(got, want + (at < size ? at : 0), (size_t)r))
                FAIL("%s: %zu bytes at %zu: %lld, or not the same", path, n, at, (long long)r);
            at += (size_t)r;
            if (piece[pass] && !r)
                break;
        }
        if (disc_seek(&f, -1, SEEK_END) != (int64_t)size - 1 && size)
            FAIL("%s: seek from the end", path);
        disc_close(&f);
    }
}

static int each(const char *image_dir, const char *folder)
{
    DiscDir d;
    DiscStat st;
    char name[256], p[600], real[1200];
    int n = 0;
    if (!disc_opendir(&d, image_dir))
        FAIL("can't list %s", image_dir);
    while (disc_readdir(&d, name, sizeof name, &st)) {
        snprintf(p, sizeof p, "%s%s%s", image_dir, *image_dir ? "/" : "", name);
        snprintf(real, sizeof real, "%s/%s", folder, p);
        if (st.is_dir)
            n += each(p, folder);
        else {
            size_t size;
            uint8_t *want = load(real, &size);
            if (st.size != size)
                FAIL("%s: listed with %llu bytes", p, (unsigned long long)st.size);
            same(p, want, size);
            free(want);
            n++;
        }
    }
    return n;
}

int main(int argc, char **argv)
{
    char err[256];
    if (argc == 3 && !strcmp(argv[1], "datadir")) {
        char dir[512];
        start_data_dir(argv[2], dir, sizeof dir);
        puts(dir);
        return 0;
    }
    if (argc > 3 && !strcmp(argv[1], "state")) {
        StartConf c;
        char game[600], image[1024] = "-";
        StartState s;
        start_conf_load(&c, argv[2]);
        snprintf(game, sizeof game, "%s/game", argv[2]);
        s = start_state(&c, game, (const char *const *)argv + 3, argc - 3, image, sizeof image);
        printf("%d %d %d %s\n", (int)s, (int)c.mode, c.cpu_mhz, image);
        c.cpu_mhz = 1785;                   /* and what was read is written back the same */
        return !start_conf_save(&c, argv[2]);
    }
    if (argc < 4 || !disc_mount(argv[2], err, sizeof err)) {
        fprintf(stderr, "%s\n", argc < 4 ? "usage" : err);
        return 1;
    }
    if (!strcmp(argv[1], "ls")) {
        DiscDir d;
        DiscStat st;
        char name[256];
        if (!disc_opendir(&d, argv[3]))
            return 3;
        while (disc_readdir(&d, name, sizeof name, &st))
            printf("%s %s %llu\n", st.is_dir ? "d" : "f", name, (unsigned long long)st.size);
        return 0;
    }
    if (argc > 4) {
        char name[33];
        uint8_t *data, *pack;
        size_t n, pack_n;
        int i;
        pack = load(argv[4], &pack_n);
        for (i = 0; xbe_unpack(pack, pack_n, i, name, &data, &n); i++)
            disc_overlay(name, data, n);
        if (i != 2)
            FAIL("%d executables in the pack", i);
        for (n = 0; n < pack_n; n += pack_n / 50 + 1)       /* cut short: refused, never read past */
            for (i = 0; i < 3; i++) {
                uint8_t *cut = malloc(n + 1), *got;
                size_t got_n;
                memcpy(cut, pack, n);
                if (xbe_unpack(cut, n, i, name, &got, &got_n))
                    free(got);
                free(cut);
            }
        free(pack);
    }
    printf("%d files the same\n", each("", argv[3]));
    {
        DiscStat st;
        DiscFile f;
        if (!disc_stat("disc:/MAPS\\\\Shared.map", &st) || !disc_stat("disc:", &st) || !st.is_dir ||
            !disc_stat("disc:/maps/", &st) || !st.is_dir || !disc_stat("./maps/./shared.MAP", &st))
            FAIL("spellings of a path");
        if (disc_stat("maps/share", &st) || disc_stat("map", &st) || disc_open(&f, "maps") || disc_open(&f, "no") ||
            disc_stat("maps/../default.xbe", &st))
            FAIL("something that isn't there");
    }
    return 0;
}
