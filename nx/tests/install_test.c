/* The first start's installation (nx/src/h2nx_install.c, h2nx_xiso.c), on images tests/setup/test_sd_image.py
 * makes. No game needed: the hash of the test disc's default.xbe is answered as the real one's.
 *
 *   install_test IMAGE GAME [stop N | wrong | delete]     N: stop after N progress calls
 *
 * Prints "result detail"; exit 0 if it ran. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/h2nx_install.h"

static int s_left = -1;
static uint64_t s_last;

static int progress(void *ctx, const char *file, uint64_t done, uint64_t total)
{
    (void)ctx; (void)file;
    if (done < s_last || done > total) {
        fprintf(stderr, "progress went from %llu to %llu of %llu\n", (unsigned long long)s_last,
                (unsigned long long)done, (unsigned long long)total);
        exit(2);
    }
    s_last = done;
    return s_left < 0 || s_left-- > 0;
}

static void retail(void *out, const void *data, size_t n)
{
    static const char *hex = "03215919bb7163259257d361f4c7bf802a7ab12aa85e2689436369b5c427935d";
    int i;
    (void)data; (void)n;
    for (i = 0; i < 32; i++) {
        unsigned v;
        sscanf(hex + 2 * i, "%2x", &v);
        ((uint8_t *)out)[i] = (uint8_t)v;
    }
}
static void other(void *out, const void *data, size_t n) { (void)data; (void)n; memset(out, 7, 32); }

int main(int argc, char **argv)
{
    InstallJob job = { .progress = progress, .sha256 = retail };
    if (argc < 3)
        return 2;
    if (argc > 4 && !strcmp(argv[3], "stop"))
        s_left = atoi(argv[4]);
    if (argc > 3 && !strcmp(argv[3], "wrong"))
        job.sha256 = other;
    if (argc > 3 && !strcmp(argv[3], "delete")) {
        unsigned long long a = install_image_size(argv[1]), b = install_delete_image(argv[1]);
        printf("%llu %llu\n", a, b);
        return 0;
    }
    if (install_check(argv[1], &job) != INSTALL_OK && argc < 4 && install_run(argv[1], argv[2], &job) == INSTALL_OK)
        return 3;                           /* the check and the installation must agree */
    printf("%d %s\n", (int)install_run(argv[1], argv[2], &job), job.detail);
    return 0;
}
