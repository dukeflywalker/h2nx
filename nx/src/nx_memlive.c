/*
 * nx_memlive.c - read and change the game's memory while it runs (desktop
 * test tool, not in Switch builds).
 *
 *   H2NX_MEM_LIVE=<file>   commands appended to <file>, one per line; the
 *                          answers are appended to <file>.out
 *
 *   dump <path> [contig]        the 64 MB of RAM (or of the contiguous
 *                               window at 0x80000000) to <path>
 *   r32 <addr> <n>              n words from addr, in hex
 *   w32 <addr> <hex>...         words
 *   wf <addr> <float>...        floats
 *   hold <addr> <float>...      write these floats every millisecond (up to
 *                               16 holds, at most 8 floats each) until
 *   unhold <addr> | unhold all
 *   find <text>                 where the text is in RAM (the first 64)
 *
 * Addresses are the game's own, in hex. The holds overwrite what the game
 * writes between them, which is what moving the player needs: its own
 * physics would otherwise pull it back. Used to fly through levels and
 * collect the pipelines they draw (tools/flythrough.py).
 */
#if !defined(__SWITCH__)

#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../../xboxrecomp-toolkit/src/kernel/guest_ptr.h"

#define RAM_BYTES (64u << 20)
#define CONTIG 0x80000000u               /* the contiguous window: memory of its own */
#define HOLDS 16

/* RAM (0..64 MB) or the contiguous window (0x80000000..+64 MB) */
static int ok(uint32_t a)
{
    return a < RAM_BYTES || (a >= CONTIG && a - CONTIG < RAM_BYTES);
}

static struct { uint32_t addr; int n; float v[8]; } s_hold[HOLDS];
static pthread_mutex_t s_hold_mu = PTHREAD_MUTEX_INITIALIZER;
static char s_path[1024], s_out[1040];

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    va_list ap;
    FILE *f = fopen(s_out, "ab");
    if (!f)
        return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
}

static void run(char *line)
{
    char *tok[12], *save = NULL, *p;
    int n = 0, i;
    for (p = strtok_r(line, " \t", &save); p && n < 12; p = strtok_r(NULL, " \t", &save))
        tok[n++] = p;
    if (!n)
        return;
    if (!strcmp(tok[0], "dump") && (n == 2 || n == 3)) {
        FILE *f = fopen(tok[1], "wb");
        int good = f && fwrite(XBOX_HOST(n == 3 ? CONTIG : 0), 1, RAM_BYTES, f) == RAM_BYTES;
        if (f)
            fclose(f);
        say("dump %s %s\n", tok[1], good ? "ok" : "FAILED");
    } else if (!strcmp(tok[0], "r32") && n == 3) {
        uint32_t a = (uint32_t)strtoul(tok[1], NULL, 16), k = (uint32_t)strtoul(tok[2], NULL, 0);
        say("r32 %08X:", a);
        for (i = 0; i < (int)k && i < 256 && ok(a + 4u * i); i++) {
            uint32_t w;
            memcpy(&w, XBOX_HOST(a + 4u * i), 4);
            say(" %08X", w);
        }
        say("\n");
    } else if ((!strcmp(tok[0], "w32") || !strcmp(tok[0], "wf")) && n >= 3) {
        uint32_t a = (uint32_t)strtoul(tok[1], NULL, 16);
        for (i = 2; i < n && ok(a + 4u * (i - 2)); i++) {
            uint32_t w;
            if (tok[0][0] == 'w' && tok[0][1] == 'f') {
                float f = strtof(tok[i], NULL);
                memcpy(&w, &f, 4);
            } else
                w = (uint32_t)strtoul(tok[i], NULL, 16);
            memcpy(XBOX_HOST(a + 4u * (i - 2)), &w, 4);
        }
        say("%s %08X done\n", tok[0], a);
    } else if (!strcmp(tok[0], "hold") && n >= 3) {
        uint32_t a = (uint32_t)strtoul(tok[1], NULL, 16);
        int slot = -1;
        pthread_mutex_lock(&s_hold_mu);
        for (i = 0; i < HOLDS; i++)
            if (s_hold[i].n && s_hold[i].addr == a) { slot = i; break; }
        for (i = 0; slot < 0 && i < HOLDS; i++)
            if (!s_hold[i].n) slot = i;
        if (slot >= 0 && ok(a)) {
            s_hold[slot].addr = a;
            s_hold[slot].n = n - 2 > 8 ? 8 : n - 2;
            for (i = 0; i < s_hold[slot].n; i++)
                s_hold[slot].v[i] = strtof(tok[2 + i], NULL);
        }
        pthread_mutex_unlock(&s_hold_mu);
        say("hold %08X %s\n", a, slot >= 0 && ok(a) ? "on" : "FAILED");
    } else if (!strcmp(tok[0], "unhold") && n == 2) {
        uint32_t a = (uint32_t)strtoul(tok[1], NULL, 16);
        pthread_mutex_lock(&s_hold_mu);
        for (i = 0; i < HOLDS; i++)
            if (!strcmp(tok[1], "all") || s_hold[i].addr == a)
                s_hold[i].n = 0;
        pthread_mutex_unlock(&s_hold_mu);
        say("unhold %s\n", tok[1]);
    } else if (!strcmp(tok[0], "find") && n >= 2) {
        const uint8_t *ram = XBOX_HOST(0);
        size_t len = strlen(tok[1]), k;
        int found = 0;
        say("find \"%s\":", tok[1]);
        for (k = 0; k + len <= RAM_BYTES && found < 64; k++)
            if (ram[k] == (uint8_t)tok[1][0] && !memcmp(ram + k, tok[1], len)) {
                say(" %08zX", k);
                found++;
            }
        say("\n");
    } else
        say("? %s\n", tok[0]);
}

static void *memlive_thread(void *arg)
{
    long consumed = 0;
    char line[1024];
    size_t nl = 0;
    unsigned tick = 0;
    (void)arg;
    for (;;) {
        struct timespec ts = {0, 1000000};
        int i, j;
        pthread_mutex_lock(&s_hold_mu);
        for (i = 0; i < HOLDS; i++)
            for (j = 0; j < s_hold[i].n; j++)
                memcpy(XBOX_HOST(s_hold[i].addr + 4u * j), &s_hold[i].v[j], 4);
        pthread_mutex_unlock(&s_hold_mu);
        if (++tick % 20 == 0) {
            FILE *f = fopen(s_path, "rb");
            int c;
            if (f && fseek(f, consumed, SEEK_SET) == 0) {
                while ((c = fgetc(f)) != EOF) {
                    consumed++;
                    if (c == '\n') {
                        line[nl] = 0;
                        run(line);
                        nl = 0;
                    } else if (nl < sizeof line - 1)
                        line[nl++] = (char)c;
                }
            }
            if (f)
                fclose(f);
        }
        nanosleep(&ts, NULL);
    }
    return NULL;
}

void nx_memlive_start(void)
{
    const char *p = getenv("H2NX_MEM_LIVE");
    pthread_t t;
    if (!p || !*p)
        return;
    snprintf(s_path, sizeof s_path, "%s", p);
    snprintf(s_out, sizeof s_out, "%s.out", p);
    if (pthread_create(&t, NULL, memlive_thread, NULL) == 0) {
        pthread_detach(t);
        fprintf(stderr, "[MEMLIVE] commands from %s, answers in %s\n", s_path, s_out);
    }
}

#else
void nx_memlive_start(void) {}
#endif
