/* Wrist HUD panels against the game's files; run from the Sven Co-op folder:
 *   gcc -w -o /tmp/test_hud tests/test_hud.c && (cd "$SVEN_DIR" && /tmp/test_hud [out_dir])
 * Writes vitals.ppm / chat.ppm / label.ppm (premultiplied, over black) to out_dir. */
#include "../game/vkvr_weapons.c"
#include "../game/vkvr_haptics.c"
#include "../game/vkvr_hud.c"
#include <assert.h>

static int lit(const struct vkvr_panel *p)
{
    int n = 0;
    for (unsigned i = 0; i < p->w * p->h; i++)
        n += p->rgba[i * 4] > 40 || p->rgba[i * 4 + 1] > 40 || p->rgba[i * 4 + 2] > 40;
    return n;
}

static void ppm(const char *dir, const char *name, const struct vkvr_panel *p)
{
    char path[512];
    FILE *f;
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    if (!(f = fopen(path, "wb")))
        return;
    fprintf(f, "P6 %u %u 255\n", p->w, p->h);
    for (unsigned i = 0; i < p->w * p->h; i++)
        fwrite(p->rgba + i * 4, 1, 3, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    static struct vkvr_shm s;
    hud_set_health(87);
    hud_set_armor(45);
    hud_add_chat("\x02Gordon: \x01hello from the wrist", 34);
    hud_add_chat("\x02" "Barney: \x01" "a much longer line that has to wrap because it does not fit in one row of the panel at all", 120);
    hud_status_value(2, 87);
    hud_status_text(1, "1 Zombie\n2 Health: %i2", 24); /* a monster: no %p */
    hud_update(&s);
    assert(sprites_state == 1 && font_state == 1);
    assert(s.label.h && lit(&s.label) > 200);
    assert(s.vitals.seq == 2 && s.vitals.w == VITALS_W && lit(&s.vitals) > 500);
    assert(s.chat.seq == 2 && lit(&s.chat) > 500);
    printf("vitals lit %d, chat lit %d\n", lit(&s.vitals), lit(&s.chat));
    if (argc > 1) {
        ppm(argv[1], "vitals.ppm", &s.vitals);
        ppm(argv[1], "chat.ppm", &s.chat);
        ppm(argv[1], "label.ppm", &s.label);
    }
    hud_info_text("Friend:  Barney\nHealth:  100\nArmor:   0\nFrags:    0\n", 7, 207, 95);
    hud_update(&s);                   /* the server's aim info: green, 4 rows */
    assert(lit(&s.label) > 500 && s.label.h > 4 * 12 * SCALE);
    if (argc > 1)
        ppm(argv[1], "player.ppm", &s.label);
    hud_status_text(1, "", 1);        /* no status bar either */
    info_until = 0;                   /* held 1.81 s: gone after */
    hud_update(&s);
    assert(!hud_label_on());
    hud_update(&s);                 /* nothing changed: not republished */
    assert(s.vitals.seq == 2);
    hud_set_health(20);             /* red now */
    hud_update(&s);
    assert(s.vitals.seq == 4);
    puts("hud ok");
    return 0;
}
