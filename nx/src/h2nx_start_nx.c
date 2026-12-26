/*
 * h2nx_start_nx.c -- the start menu on the Switch.
 *
 * The first time it finds a disc image it asks how to play it: straight from
 * the image, or unpacked to the card. After that a start goes to the game
 * with no menu. What is missing or wrong is said here in words, in French on
 * a French Switch.
 *
 * Runs before anything else takes the screen, on the main thread; no thread
 * of ours is up yet, so going back to the Homebrew Menu is safe.
 */
#if defined(__SWITCH__)
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "h2nx_disc.h"
#include "h2nx_disc_nx.h"
#include "h2nx_install.h"
#include "h2nx_start.h"
#include "h2nx_start_nx.h"
#include "h2nx_ui.h"
#include "h2nx_xbe.h"

void h2nx_cpu_start(int mhz);           /* h2nx_cpu_nx.c */
void h2nx_boot_boost(int on);

extern const uint8_t h2nx_xbe_pack[], h2nx_xbe_pack_end[];

static int s_open, s_french, s_font_ok;
static Framebuffer s_fb;
static PadState s_pad;
static u32 s_touches;

#define T(en, fr) (s_french ? (fr) : (en))
#define YES (HidNpadButton_A)
#define UP (HidNpadButton_AnyUp)
#define DOWN (HidNpadButton_AnyDown)
#define LEFT (HidNpadButton_AnyLeft)
#define RIGHT (HidNpadButton_AnyRight)

static void language(void)
{
    u64 code = 0;
    SetLanguage lang = SetLanguage_ENUS;
    if (R_FAILED(setInitialize()))
        return;
    if (R_SUCCEEDED(setGetSystemLanguage(&code)) && R_SUCCEEDED(setMakeLanguage(code, &lang)))
        s_french = lang == SetLanguage_FR || lang == SetLanguage_FRCA;
    setExit();
}

static void screen_open(void)
{
    PlFontData font;
    if (s_open)
        return;
    if (R_SUCCEEDED(plInitialize(PlServiceType_User))) {
        s_font_ok = R_SUCCEEDED(plGetSharedFontByType(&font, PlSharedFontType_Standard)) &&
                    ui_open(font.address, font.size);
        if (!s_font_ok)
            plExit();
    }
    hidInitializeTouchScreen();
    if (R_FAILED(framebufferCreate(&s_fb, nwindowGetDefault(), UI_W, UI_H, PIXEL_FORMAT_RGBA_8888, 2))) {
        fprintf(stderr, "[START] no framebuffer\n");
        return;
    }
    framebufferMakeLinear(&s_fb);
    s_open = 1;
}

static void screen_close(void)
{
    if (s_open)
        framebufferClose(&s_fb);
    if (s_font_ok) {
        ui_close();             /* before the font's memory goes */
        plExit();
    }
    s_open = s_font_ok = 0;
}

static void show(const UiPage *p)
{
    u32 stride;
    void *px;
    if (!s_open || !(px = framebufferBegin(&s_fb, &stride)))
        return;
    ui_draw(p, px, stride);
    framebufferEnd(&s_fb);
}

/* The console takes a moment to hand a new program its controllers. Wait for
 * them, a second and a half at most, so that s_pad knows what is held already:
 * the A that started h2nx must not choose the menu's first item. */
static void pad_ready(void)
{
    int looks, seen = 0;
    for (looks = 0; looks < 90 && seen < 30; looks++) {
        padUpdate(&s_pad);
        seen += padIsConnected(&s_pad);
        svcSleepThread(16666667);
    }
}

/* A finger just down on an item: the item, else -1. */
static int touched(void)
{
    HidTouchScreenState t = {0};
    int item = -1;
    hidGetTouchScreenStates(&t, 1);
    if (t.count > 0 && !s_touches)
        item = ui_item_at((int)t.touches[0].x, (int)t.touches[0].y);
    s_touches = (u32)t.count;
    return item;
}

/* The item chosen, or -1 for + (or a close from HOME). *turn: an item with
 * a value was turned that way (-1, 1): the page is to be made again. */
static int choose(UiPage *p, int *turn)
{
    *turn = 0;
    show(p);
    while (appletMainLoop()) {
        u64 down;
        int item = touched(), was = p->focus;
        padUpdate(&s_pad);
        down = padGetButtonsDown(&s_pad);
        if (down & HidNpadButton_Plus)
            return -1;
        if (item >= 0) {
            p->focus = item;
            down |= p->item[item].value ? RIGHT : YES;
        }
        if (down & DOWN)
            p->focus = (p->focus + 1) % p->items;
        if (down & UP)
            p->focus = (p->focus + p->items - 1) % p->items;
        if (p->item[p->focus].value && (down & (LEFT | RIGHT | YES))) {
            *turn = down & LEFT ? -1 : 1;
            return p->focus;
        }
        if (down & YES)
            return p->focus;
        if (p->focus != was)
            show(p);
        svcSleepThread(16000000ull);
    }
    return -1;
}

/* Something is wrong: said, then back to the Homebrew Menu. */
static int trouble(const char *title, const char *text)
{
    UiPage p = { .title = title, .text = text, .tone = 2, .progress = -1, .items = 1,
                 .item = { { T("Close", "Fermer"), NULL, NULL } } };
    int turn;
    fprintf(stderr, "[START] %s: %s\n", title, text);
    screen_open();
    choose(&p, &turn);
    screen_close();
    return 0;
}

static void sha256(void *out, const void *data, size_t n) { sha256CalculateHash(out, data, n); }
static double gb(uint64_t n) { return (double)n / 1e9; }
static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* ---- the installation's progress ------------------------------------------ */

static u64 s_began, s_drawn;
static uint64_t s_at_start;

static int progress(void *ctx, const char *file, uint64_t done, uint64_t total)
{
    u64 now = armGetSystemTick(), hz = armGetSystemTickFreq();
    double secs;
    char pct[16], amount[64], left[64] = "";
    UiPage p = { .items = 0 };
    (void)ctx;
    if (!s_began) {
        s_began = now;
        s_at_start = done;
    }
    if (!appletMainLoop())
        return 0;
    padUpdate(&s_pad);
    if (padGetButtonsDown(&s_pad) & HidNpadButton_Plus)
        return 0;
    if (s_drawn && now - s_drawn < hz / 4)      /* drawing takes time from the copy */
        return 1;
    s_drawn = now;
    secs = (double)(now - s_began) / (double)hz;
    snprintf(pct, sizeof pct, "%d %%", total ? (int)(done * 100 / total) : 100);
    if (secs > 4 && done > s_at_start)
        snprintf(left, sizeof left, T("about %d min left", "encore %d min environ"),
                 (int)((double)(total - done) * secs / (double)(done - s_at_start) / 60) + 1);
    snprintf(amount, sizeof amount, T("%.1f of %.1f GB   %s", "%.1f sur %.1f Go   %s"), gb(done), gb(total), left);
    p.title = T("Installing Halo 2", "Installation de Halo 2");
    p.text = T("Keep the Switch plugged in. This happens once.", "Laissez la Switch branchée. Une seule fois.");
    p.progress = total ? (float)((double)done / (double)total) : 1;
    p.bar_left = pct;
    p.bar_right = amount;
    p.bar_note = file;
    p.footer = T("+  Stop here: the next start carries on", "+  Arrêter ici : le prochain démarrage reprendra");
    show(&p);
    return 1;
}

static int failed(InstallResult r, const InstallJob *job)
{
    char t[700];
    switch (r) {
    case INSTALL_WRONG_DISC:
        return trouble(T("This isn't the right disc", "Ce n'est pas le bon disque"),
                       T("h2nx plays the original Xbox disc of Halo 2 for USA/Europe. This image is of another game, "
                         "another version, or was changed.",
                         "h2nx joue le disque Xbox original de Halo 2, version USA/Europe. Cette image vient d'un autre "
                         "jeu, d'une autre version, ou a été modifiée."));
    case INSTALL_NO_SPACE:
        snprintf(t, sizeof t, T("Installing needs %.1f GB free on the SD card; there are %.1f GB. You can also play "
                                "straight from the disc image, which needs no room.",
                                "Il faut %.1f Go libres sur la carte SD pour installer ; il y en a %.1f. Vous pouvez "
                                "aussi jouer directement depuis l'image, sans place supplémentaire."),
                 gb(job->need), gb(job->free));
        return trouble(T("Not enough room", "Pas assez de place"), t);
    case INSTALL_WRITE_FAILED:
        snprintf(t, sizeof t, T("The SD card refused a file: %s\nCheck the card and start h2nx again: it carries on.",
                                "La carte SD a refusé un fichier : %s\nVérifiez la carte puis relancez h2nx : il "
                                "reprendra."), job->detail);
        return trouble(T("The card can't be written", "La carte ne s'écrit pas"), t);
    default:
        snprintf(t, sizeof t, T("%s.\nCopy the image to the SD card again: every part of it, if it is in parts "
                                "(.00, .01...).",
                                "%s.\nRecopiez l'image sur la carte SD : toutes ses parties, si elle est découpée "
                                "(.00, .01...)."), job->detail);
        return trouble(T("The disc image can't be read", "L'image du disque est illisible"), t);
    }
}

/* ---- the two ways to play -------------------------------------------------- */

/* The 1.5 executables this .nro holds, where the game's others are. */
static int put_xbes(const char *game)
{
    char name[33], path[700];
    uint8_t *data;
    size_t n;
    int i, ok = 1;
    mkdir(game, 0755);
    for (i = 0; xbe_unpack(h2nx_xbe_pack, (size_t)(h2nx_xbe_pack_end - h2nx_xbe_pack), i, name, &data, &n); i++) {
        struct stat st;
        snprintf(path, sizeof path, "%s/%s", game, name);
        if (stat(path, &st) != 0 || (size_t)st.st_size != n) {
            FILE *f = fopen(path, "wb");
            ok &= f && fwrite(data, 1, n, f) == n;
            if (f)
                ok &= fclose(f) == 0;
        }
        free(data);
    }
    return ok && i > 0;
}

static int play_disc(const char *image)
{
    char err[256] = "", name[33];
    uint8_t *data;
    size_t n;
    int i;
    for (i = 0; xbe_unpack(h2nx_xbe_pack, (size_t)(h2nx_xbe_pack_end - h2nx_xbe_pack), i, name, &data, &n); i++)
        disc_overlay(name, data, n);            /* the program's for good */
    if (!i || !disc_mount(image, err, sizeof err) || !h2nx_disc_device()) {
        InstallJob job = {0};
        snprintf(job.detail, sizeof job.detail, "%s", *err ? err : "h2nx.nro is damaged");
        return failed(INSTALL_BAD_IMAGE, &job);
    }
    setenv("H2NX_GAME_DIR", "disc:", 1);
    fprintf(stderr, "[START] playing from %s\n", image);
    return 1;
}

static int install(const char *image, const char *game, const char *dir, StartConf *c)
{
    InstallJob job = { .progress = progress, .sha256 = sha256 };
    char del[96];
    UiPage p = { .tone = 1, .progress = -1, .items = 2 };
    InstallResult r;
    int turn;
    screen_open();
    fprintf(stderr, "[START] installing %s into %s\n", image, game);
    s_began = s_drawn = 0;
    appletSetMediaPlaybackState(true);          /* no dimming, no sleep */
    r = install_run(image, game, &job);
    fprintf(stderr, "[START] result %d %s, %.0f s\n", (int)r, job.detail,
            s_began ? (double)(armGetSystemTick() - s_began) / (double)armGetSystemTickFreq() : 0.0);
    appletSetMediaPlaybackState(false);
    c->mode = MODE_FOLDER;
    start_conf_save(c, dir);
    if (r == INSTALL_STOPPED) {
        screen_close();
        return 0;
    }
    if (r != INSTALL_OK) {
        if (r != INSTALL_WRITE_FAILED) {        /* the next start asks again, rather than fail the same way */
            c->mode = MODE_NONE;
            start_conf_save(c, dir);
        }
        return failed(r, &job);
    }
    snprintf(del, sizeof del, T("Frees %.1f GB on the SD card", "Libère %.1f Go sur la carte SD"),
             gb(install_image_size(image)));
    p.title = T("Halo 2 is installed", "Halo 2 est installé");
    p.text = T("The disc image on the card isn't needed any more.", "L'image du disque sur la carte ne sert plus.");
    p.item[0] = (UiItem){ T("Delete the image and play", "Supprimer l'image et jouer"), del, NULL };
    p.item[1] = (UiItem){ T("Keep the image and play", "Garder l'image et jouer"), NULL, NULL };
    p.focus = 1;
    if (choose(&p, &turn) == 0)
        fprintf(stderr, "[START] image deleted: %.2f GB\n", gb(install_delete_image(image)));
    return 1;
}

/* ---- the menu ------------------------------------------------------------- */

static const int k_mhz[] = { 0, 1224, 1785 };

/* 1: play. */
static int menu(const char *dir, const char *game, const char *image, StartConf *c)
{
    char where[400], cpu[64];
    int speed = c->cpu_mhz == 1785 ? 2 : c->cpu_mhz == 1224 ? 1 : 0, focus = 0, turn, n, got;
    screen_open();
    pad_ready();
    for (;;) {
        UiPage p = { .title = "Halo 2", .progress = -1, .focus = focus };
        n = 0;
        snprintf(where, sizeof where, T("Disc image: %s", "Image du disque : %s"), base_name(image));
        p.text = where;
        p.item[n++] = (UiItem){ T("Play from the disc image", "Jouer depuis l'image"),
                                T("Right away, nothing to copy. Keep the image on the card.",
                                  "Tout de suite, sans rien copier. L'image reste sur la carte."), NULL };
        p.item[n++] = (UiItem){ T("Install to the card", "Installer sur la carte"),
                                T("About 4.5 GB, once. The image can be deleted after.",
                                  "Environ 4,5 Go, une fois. L'image peut être supprimée ensuite."), NULL };
        snprintf(cpu, sizeof cpu, "%s", speed == 2 ? T("Highest, 1785 MHz", "Maximale, 1785 MHz")
                                       : speed == 1 ? T("Faster, 1224 MHz", "Rapide, 1224 MHz")
                                                    : T("Normal, 1020 MHz", "Normale, 1020 MHz"));
        p.item[n] = (UiItem){ T("Processor speed", "Vitesse du processeur"),
                              T("Can smooth big fights. More heat, less battery.",
                                "Peut fluidifier les combats. Plus de chaleur, moins de batterie."), cpu };
        p.items = n + 1;
        p.footer = T("+  Quit", "+  Quitter");
        got = choose(&p, &turn);
        focus = p.focus;
        if (got < 0) {
            screen_close();
            return 0;
        }
        if (turn) {
            speed = (speed + turn + 3) % 3;
            c->cpu_mhz = k_mhz[speed];
            start_conf_save(c, dir);
            continue;
        }
        break;
    }
    if (c->image_size != install_image_size(image) || strcmp(c->image, image)) {
        InstallJob job = { .sha256 = sha256 };
        UiPage p = { .title = T("Checking the disc image", "Vérification de l'image"), .progress = -1 };
        InstallResult r;
        show(&p);
        if ((r = install_check(image, &job)) != INSTALL_OK)
            return failed(r, &job);
        snprintf(c->image, sizeof c->image, "%s", image);
        c->image_size = install_image_size(image);
    }
    if (got == 0) {
        c->mode = MODE_DISC;
        start_conf_save(c, dir);
        return play_disc(image);
    }
    if (!install(image, game, dir, c))
        return 0;
    c->mode = MODE_FOLDER;
    start_conf_save(c, dir);
    return put_xbes(game) ? 1 : trouble(T("The card can't be written", "La carte ne s'écrit pas"), game);
}

int h2nx_start_menu(const char *dir, const char *nro_dir)
{
    const char *places[] = { dir, nro_dir, "sdmc:/switch", "sdmc:/", "sdmc:/roms", "sdmc:/roms/xbox" };
    char game[600], image[1024] = "";
    AppletType at = appletGetAppletType();
    const char *own = getenv("H2NX_GAME_DIR");
    StartConf c;
    StartState s;
    int play;

    language();
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&s_pad);
    padUpdate(&s_pad);
    if (at != AppletType_Application && at != AppletType_SystemApplication)
        return trouble(T("Open h2nx another way", "Ouvrez h2nx autrement"),
                       T("Opened from the Album, it has too little memory for the game.\n\nHold R while you open any "
                         "game, until the Homebrew Menu appears, and start h2nx from there.",
                         "Depuis l'Album, il a trop peu de mémoire pour le jeu.\n\nMaintenez R en lançant n'importe "
                         "quel jeu, jusqu'à voir le menu Homebrew, puis lancez h2nx depuis ce menu."));
    start_conf_load(&c, dir);
    h2nx_disc_io();
    snprintf(game, sizeof game, "%s/game", dir);
    s = own && *own ? START_FOLDER
                    : start_state(&c, game, places, (int)(sizeof places / sizeof places[0]), image, sizeof image);
    fprintf(stderr, "[START] state %d, image %s\n", (int)s, *image ? image : "none");
    if (own && *own)
        play = 1;                       /* the game's files elsewhere (h2nx env.txt): as they are */
    else if (s == START_NOTHING)
        play = trouble(T("Where is Halo 2?", "Où est Halo 2 ?"),
                       T("Copy your disc image (a .iso file) to the SD card, in the switch/h2nx folder, then start h2nx "
                         "again. Any name will do.\n\nA FAT32 card takes no file over 4 GB: the image must be in parts "
                         "there (.iso.00, .iso.01), or the card formatted as exFAT.",
                         "Copiez l'image de votre disque (un fichier .iso) sur la carte SD, dans le dossier "
                         "switch/h2nx, puis relancez h2nx. Son nom n'a pas d'importance.\n\nUne carte FAT32 refuse les "
                         "fichiers de plus de 4 Go : l'image doit y être découpée (.iso.00, .iso.01), ou la carte "
                         "formatée en exFAT."));
    else if (s == START_NEW)
        play = menu(dir, game, image, &c);
    else if (s == START_DISC)
        play = play_disc(image);
    else if (s == START_RESUME)
        play = install(image, game, dir, &c) && put_xbes(game);
    else
        play = put_xbes(game) ? 1 : trouble(T("The card can't be written", "La carte ne s'écrit pas"), game);
    screen_close();
    if (play) {
        h2nx_boot_boost(1);
        h2nx_cpu_start(c.cpu_mhz);
    }
    return play;
}
#endif
