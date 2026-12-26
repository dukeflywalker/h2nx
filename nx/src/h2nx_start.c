/* h2nx_start.c -- what a start finds on the card, and what the player chose (h2nx_start.h). */
#define _FILE_OFFSET_BITS 64
#define _GNU_SOURCE         /* strcasestr */
#include "h2nx_start.h"
#include "h2nx_install.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define CONF "h2nx start.txt"

void start_conf_load(StartConf *c, const char *dir)
{
    char path[1100], line[1200];
    FILE *f;
    memset(c, 0, sizeof *c);
    snprintf(path, sizeof path, "%s/" CONF, dir);
    if (!(f = fopen(path, "r")))
        return;
    while (fgets(line, sizeof line, f)) {
        char *v = strchr(line, '=');
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '#' || !v)
            continue;
        *v++ = 0;
        if (!strcmp(line, "mode"))
            c->mode = !strcmp(v, "disc") ? MODE_DISC : !strcmp(v, "folder") ? MODE_FOLDER : MODE_NONE;
        else if (!strcmp(line, "image"))
            snprintf(c->image, sizeof c->image, "%s", v);
        else if (!strcmp(line, "image_size"))
            c->image_size = strtoull(v, NULL, 10);
        else if (!strcmp(line, "cpu_mhz")) {
            c->cpu_mhz = atoi(v);
            if (c->cpu_mhz != 1224 && c->cpu_mhz != 1785)
                c->cpu_mhz = 0;
        }
    }
    fclose(f);
}

int start_conf_save(const StartConf *c, const char *dir)
{
    static const char *const modes[] = { "none", "disc", "folder" };
    char path[1100];
    FILE *f;
    int bad;
    snprintf(path, sizeof path, "%s/" CONF, dir);
    if (!(f = fopen(path, "w")))
        return 0;
    fprintf(f, "# Written by h2nx on its first start. cpu_mhz: 0 (as usual), 1224 or 1785.\n"
               "mode=%s\nimage=%s\nimage_size=%llu\ncpu_mhz=%d\n",
            modes[c->mode], c->image, (unsigned long long)c->image_size, c->cpu_mhz);
    bad = ferror(f);
    return fclose(f) == 0 && !bad;
}

void start_data_dir(const char *nro_dir, char *dir, size_t dir_n)
{
    char root[256];
    const char *colon = strchr(nro_dir, ':'), *rest = colon ? colon + 1 : nro_dir;
    size_t n;
    snprintf(root, sizeof root, "%.*s", (int)(rest - nro_dir), nro_dir);
    n = strspn(rest, "/");
    rest += n;
    n = strlen(rest);
    while (n && rest[n - 1] == '/')
        n--;
    if (!n || (n == 6 && !strncasecmp(rest, "switch", 6)))
        snprintf(dir, dir_n, "%s/switch/h2nx", root);
    else
        snprintf(dir, dir_n, "%s", nro_dir);
}

static int is_file(const char *dir, const char *name)
{
    char p[1400];
    struct stat st;
    snprintf(p, sizeof p, "%s%s%s", dir, *name ? "/" : "", name);
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int ends(const char *s, const char *end)
{
    size_t a = strlen(s), b = strlen(end);
    return a >= b && !strcasecmp(s + a - b, end);
}

/* An image by its name: .iso or .xiso, or the first part of one. Not the
 * "._name" files macOS leaves on a card. */
static int image_name(const char *n)
{
    return n[0] != '.' && (ends(n, ".iso") || ends(n, ".xiso") || ends(n, ".iso.00") || ends(n, ".xiso.00"));
}

/* The most likely image of a folder: one named for Halo 2 before any other,
 * and one in parts before a whole one (a FAT32 card cuts a whole one short,
 * and the parts are then the player's second try). */
static int likely(const char *n)
{
    return (strcasestr(n, "halo") ? strchr(n, '2') ? 6 : 4 : 2) + ends(n, ".00");
}

static int find_image(const char *dir, char *out, size_t out_n)
{
    char best[300] = "";
    struct dirent *e;
    DIR *d = opendir(dir);
    if (!d)
        return 0;
    while ((e = readdir(d)) != NULL)
        if (image_name(e->d_name) && strlen(e->d_name) < sizeof best && is_file(dir, e->d_name)) {
            int a = likely(e->d_name), b = *best ? likely(best) : 0;
            if (a > b || (a == b && strcasecmp(e->d_name, best) < 0))
                snprintf(best, sizeof best, "%s", e->d_name);
        }
    closedir(d);
    if (!*best)
        return 0;
    snprintf(out, out_n, "%s%s%s", dir, ends(dir, "/") ? "" : "/", best);
    return 1;
}

StartState start_state(const StartConf *c, const char *game, const char *const *places, int n, char *image,
                       size_t image_n)
{
    int i, found = 0, half = is_file(game, ".unpacking");
    int whole = !half && (is_file(game, ".unpacked") || is_file(game, "maps/mainmenu.map"));
    /* the image chosen before, if it is still there as it was */
    if (*c->image && is_file(c->image, "") && install_image_size(c->image) == c->image_size) {
        snprintf(image, image_n, "%s", c->image);
        if (c->mode == MODE_DISC)
            return START_DISC;
        found = 1;
    }
    if (whole)
        return START_FOLDER;
    for (i = 0; !found && i < n; i++)
        found = find_image(places[i], image, image_n);
    return !found ? START_NOTHING : half && c->mode != MODE_DISC ? START_RESUME : START_NEW;
}
