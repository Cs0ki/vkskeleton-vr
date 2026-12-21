/* Hand hiding on real viewmodels:
 *   gcc -w -o /tmp/test_hands tests/test_hands.c && (cd "$SVEN_DIR" && /tmp/test_hands) */
#include "../game/vkvr_hands.c"
#include "../game/vkvr_weapons.c"
#include "../game/vkvr_haptics.c"
#include "../game/vkvr_hud.c"
#include <assert.h>

/* meshes still drawn / hidden, by texture */
static void count(const char *hdr, int *drawn, int *hand_drawn)
{
    int b, m, k;
    *drawn = *hand_drawn = 0;
    for (b = 0; b < rd(hdr, HDR_NUMBODYPARTS); b++) {
        long bp = rd(hdr, HDR_BODYPARTINDEX) + (long)b * BODYPART_SIZE;
        for (m = 0; m < rd(hdr, bp + 64); m++) {
            long mo = rd(hdr, bp + 72) + (long)m * MODEL_SIZE;
            for (k = 0; k < rd(hdr, mo + 72); k++) {
                long me = rd(hdr, mo + 76) + (long)k * MESH_SIZE;
                int16_t t, cmd;
                memcpy(&t, hdr + rd(hdr, HDR_SKININDEX) + rd(hdr, me + 8) * 2, 2);
                memcpy(&cmd, hdr + rd(hdr, me + 4), 2);
                if (!cmd)
                    continue;
                (*drawn)++;
                *hand_drawn += hands_texture(hdr + rd(hdr, HDR_TEXTUREINDEX) + t * TEX_SIZE);
            }
        }
    }
}

static char *zombie;
static void *fake_extradata(void *model) { return zombie; }

int main(void)
{
    static const char *const models[] = {"models/v_9mmhandgun.mdl", "models/v_shotgun.mdl",
                                         "models/ins2/wpn/kabar/v_kabar.mdl"};
    unsigned i;
    assert(hands_texture("view_glove.bmp") && hands_texture("Soldier_Hand.bmp") &&
           hands_texture("v_arm_texture.bmp") && hands_texture("remaps_128_255_255.bmp"));
    assert(!hands_texture("handle.bmp") && !hands_texture("barrel.bmp"));
    for (i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
        long len;
        char *hdr = read_game_file(models[i], &len);
        int before, hb, after, ha, n;
        assert(hdr);
        count(hdr, &before, &hb);
        n = hands_strip(hdr, len, NULL, 0);
        count(hdr, &after, &ha);
        printf("%s: %d meshes, %d hand -> hidden %d, %d left\n", models[i], before, hb, n, after);
        assert(hb > 0 && n == hb && ha == 0 && after == before - hb && after > 0);
        free(hdr);
    }
    { /* a monster's box from its model (studiohdr bbmin/bbmax) */
        static void *api[8];
        long len;
        float mn[3], mx[3];
        zombie = read_game_file("models/zombie.mdl", &len);
        assert(zombie);
        api[STUDIO_MOD_EXTRADATA] = (void *)fake_extradata;
        studio_api = api;
        assert(studio_bounds((void *)1, mn, mx));
        printf("zombie box %.0f %.0f %.0f .. %.0f %.0f %.0f\n", mn[0], mn[1], mn[2], mx[0], mx[1], mx[2]);
        assert(mx[2] > 40 && mx[2] < 120 && mn[2] > -10);
        free(zombie);
    }
    puts("hands ok");
    return 0;
}
