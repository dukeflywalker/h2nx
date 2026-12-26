/* The start menu's pages as pictures: ui_shot FONT.ttf OUT_FOLDER (nx/src/h2nx_ui.c). A look at them, and a check
 * that they draw within the picture (built with the address sanitizer). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/h2nx_ui.h"

static uint32_t px[UI_W * UI_H];

static void shot(const char *dir, const char *name, const UiPage *p)
{
    char path[600];
    FILE *f;
    int i;
    ui_draw(p, px, UI_W * 4);
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    if (!(f = fopen(path, "wb")))
        exit(1);
    fprintf(f, "P6 %d %d 255\n", UI_W, UI_H);
    for (i = 0; i < UI_W * UI_H; i++)
        fwrite(&px[i], 1, 3, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    FILE *f = argc == 3 ? fopen(argv[1], "rb") : NULL;
    static uint8_t font[24 << 20];
    size_t n = f ? fread(font, 1, sizeof font, f) : 0;
    UiPage p = { .title = "Halo 2", .progress = -1, .items = 3 };
    if (!ui_open(font, n))
        return 2;
    p.text = "Image du disque : Halo 2 (USA, Europe).iso";
    p.item[0] = (UiItem){ "Jouer depuis l'image", "Tout de suite, sans rien copier. L'image reste sur la carte.", NULL };
    p.item[1] = (UiItem){ "Installer sur la carte", "Environ 4,5 Go, une fois. L'image peut être supprimée ensuite.",
                          NULL };
    p.item[2] = (UiItem){ "Vitesse du processeur", "Peut fluidifier les combats. Plus de chaleur, moins de "
                          "batterie.", "Normale, 1020 MHz" };
    p.footer = "+  Quitter";
    shot(argv[2], "menu", &p);
    p.focus = 2;
    p.item[2].value = "Maximale, 1785 MHz";
    shot(argv[2], "menu-cpu", &p);
    if (ui_item_at(640, 700) != -1 || ui_item_at(640, 300) != 0)
        return 3;
    p = (UiPage){ .title = "Installation de Halo 2", .text = "Laissez la Switch branchée. Une seule fois.",
                  .progress = .37f, .bar_left = "37 %", .bar_right = "1.7 sur 4.5 Go   encore 3 min environ",
                  .bar_note = "maps/03a_oldmombasa.map",
                  .footer = "+  Arrêter ici : le prochain démarrage reprendra" };
    shot(argv[2], "install", &p);
    p = (UiPage){ .title = "Où est Halo 2 ?", .tone = 2, .progress = -1, .items = 1, .text =
        "Copiez l'image de votre disque (un fichier .iso) sur la carte SD, dans le dossier switch/h2nx, puis relancez "
        "h2nx. Son nom n'a pas d'importance.\n\nUne carte FAT32 refuse les fichiers de plus de 4 Go : l'image doit y être "
        "découpée (.iso.00, .iso.01), ou la carte formatée en exFAT.", .item = { { "Fermer", NULL, NULL } } };
    shot(argv[2], "trouble", &p);
    /* what must not break it: long names, bad UTF-8, full and empty bars */
    p = (UiPage){ .title = "A very long title that can't be on one line of this page, whatever is done", .text =
        "\xFF\xC3 a_word_with_no_space_in_it_that_is_longer_than_a_whole_line_of_the_page_and_then_some_more_of_it_ok",
        .progress = 1.5f, .bar_left = "", .bar_note = "n", .items = 4, .item = { { "x", "y", "z" }, { "", "", "" },
        { "x", "y", "z" }, { "x", "y", "z" } } };
    shot(argv[2], "odd", &p);
    p.progress = 0;
    shot(argv[2], "odd0", &p);
    ui_close();
    return 0;
}
