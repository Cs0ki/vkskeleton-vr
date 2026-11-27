/* View-matrix helpers of the game module:
 *   gcc -w -Ivkskeleton/src -o /tmp/test_view tests/test_view.c -lm && /tmp/test_view */
#include "../game/vkvr_game.c"
#include "../game/vkvr_weapons.c"
#include "../game/vkvr_hud.c"
#include "../game/vkvr_hands.c"
#include "../game/vkvr_mirror.c"
#include <assert.h>
static char fake_ent[3000];
static void *fake_get_viewmodel(void) { return fake_ent; }
static void *fake_eng[ENG_TABLE];
static float eng_ang[3];
static void fake_get_angles(float *a) { memcpy(a, eng_ang, sizeof(eng_ang)); }
static void fake_set_angles(float *a) { memcpy(eng_ang, a, sizeof(eng_ang)); }
static void fake_player_info(int i, void *info) { *(const char **)info = i == 3 ? "Bob" : NULL; }
static char fake_pl[4][3000]; /* entities 1..3: 1 = me */
static void *fake_ent_by_index(int i) { return i >= 1 && i <= 3 ? fake_pl[i] : NULL; }
static void *fake_local(void) { return fake_pl[1]; }
static int fake_maxc(void) { return 3; }
static void fake_player(int i, float x, float y, float z, int msg)
{
    float o[3] = {x, y, z};
    void *model = (void *)1;
    memcpy(fake_pl[i], &i, 4);
    memcpy(fake_pl[i] + ENT_ORIGIN, o, 12);
    memcpy(fake_pl[i] + ENT_MODEL, &model, sizeof(model));
    memcpy(fake_pl[i] + ENT_MESSAGENUM, &msg, 4);
}
static unsigned char *fake_tm;
static void *fake_text_message_get(const char *n) { return fake_tm; }
static float fake_tr[16]; /* pmtrace_t: wall at x = 200 */
static void *fake_trace(float *st, float *end, int fl, int hull, int ign)
{
    float t = (200 - st[0]) / (end[0] - st[0]);
    int k;
    for (k = 0; k < 3; k++)
        fake_tr[5 + k] = st[k] + (end[k] - st[k]) * t;
    return fake_tr;
}
int main(void)
{
    /* angles 20 pitch, 135 yaw, 10 roll -> AngleVectors like vkx_view */
    float a[3] = {20, 135, 10}, fru[9], org[3] = {100, -50, 30}, v[16], vi[16], id[16];
    float sp = sinf(a[0] * M_PI / 180), cp = cosf(a[0] * M_PI / 180);
    float sy = sinf(a[1] * M_PI / 180), cy = cosf(a[1] * M_PI / 180);
    float sr = sinf(a[2] * M_PI / 180), cr = cosf(a[2] * M_PI / 180);
    float f[9] = {cp * cy, cp * sy, -sp, -sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy,
                  -sr * cp, cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp};
    int i;
    memcpy(fru, f, sizeof(f));
    view_matrix(org, fru, 0, v);
    view_matrix(org, fru, 1, vi);
    mul4(v, vi, id);
    for (i = 0; i < 16; i++)
        assert(fabsf(id[i] - (i % 5 == 0)) < 1e-4f);
    /* a point straight ahead lands on -Z in eye space */
    {
        float w[4] = {org[0] + 10 * f[0], org[1] + 10 * f[1], org[2] + 10 * f[2], 1}, e[3];
        for (i = 0; i < 3; i++)
            e[i] = v[i] * w[0] + v[4 + i] * w[1] + v[8 + i] * w[2] + v[12 + i];
        assert(fabsf(e[0]) < 1e-3f && fabsf(e[1]) < 1e-3f && fabsf(e[2] + 10) < 1e-3f);
    }
    /* room scale: head steps 0.5 m forward; the player walks after it while
     * the camera stays with the head */
    {
        static struct vkvr_shm sh;
        float pl[2] = {0, 0}, dt = 0.011f, want = 0.5f * UNITS_PER_M;
        unsigned char cmd[52];
        int it;
        sh.pose_valid = 1;
        sh.pose_q[3] = 1;
        sh.eye_q[0][3] = sh.eye_q[1][3] = 1;
        shm = &sh;
        for (it = 0; it < 200; it++) {
            float p[16] = {pl[0], pl[1], 64, 0, 0, 0, 1, 0, 0, 0, -1, 0, 0, 0, 1, dt};
            float fm, sm, y;
            sh.pose_p[2] = it ? -0.5f : 0.0f; /* first frame sets the origin */
            vkx_view(p);
            if (it > 1)
                assert(fabsf(p[0] - want) < 1.0f && fabsf(p[1]) < 1.0f); /* camera at the head */
            memset(cmd, 0, sizeof(cmd));
            vkx_create_move(dt, cmd, 1);
            memcpy(&fm, cmd + 16, 4);
            memcpy(&sm, cmd + 20, 4);
            y = vr_angles[1] * (float)M_PI / 180.0f;
            pl[0] += (fm * cosf(y) + sm * sinf(y)) * dt;
            pl[1] += (fm * sinf(y) - sm * cosf(y)) * dt;
        }
        assert(fabsf(pl[0] - want) < ROOM_DEADZONE + 0.5f && fabsf(pl[1]) < 0.5f);
        printf("room: player %.1f,%.1f (head %.1f)\n", pl[0], pl[1], want);
    }
    {
        /* viewmodel entity: the client sets pitch = -view pitch (view.cpp) */
        float *eo = (float *)(fake_ent + ENT_ORIGIN), *ea = (float *)(fake_ent + ENT_ANGLES);
        float w[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        fake_eng[ENG_GET_VIEWMODEL] = (void *)fake_get_viewmodel;
        engine = fake_eng;
        eo[0] = 10, eo[1] = 0, eo[2] = 5;
        ea[0] = -a[0], ea[1] = a[1], ea[2] = a[2];
        assert(place_viewmodel(w)); /* identity: unchanged */
        assert(fabsf(ea[0] + a[0]) < 1e-3f && fabsf(ea[1] - a[1]) < 1e-3f &&
               fabsf(ea[2] - a[2]) < 1e-3f && fabsf(eo[0] - 10) < 1e-4f);
        w[0] = 0, w[1] = 1, w[4] = -1, w[5] = 0; /* 90 deg about +z (up) */
        w[12] = 1;
        assert(place_viewmodel(w));
        assert(fabsf(ea[0] + a[0]) < 1e-3f && fabsf(fmodf(ea[1] - (a[1] + 90) + 720, 360)) < 1e-3f &&
               fabsf(ea[2] - a[2]) < 1e-3f);
        assert(fabsf(eo[0] - 1) < 1e-4f && fabsf(eo[1] - 10) < 1e-4f && fabsf(eo[2] - 5) < 1e-4f);
        assert(!memcmp(fake_ent + ENT_CUR_ANGLES, ea, 12) && !memcmp(fake_ent + ENT_PREV_ORIGIN, eo, 12));
    }
    { /* hand 10 right, 20 down of the eye, laser straight ahead: the eye's
       * shot must aim at the laser's hit point (200, -10, -20) */
        float eye[3] = {0, 0, 0}, from[3] = {0, -10, -20}, dir[3] = {1, 0, 0};
        fake_eng[ENG_PM_TRACELINE] = (void *)fake_trace;
        converge_aim(eye, from, dir);
        assert(fabsf(vr_angles[1] - rad2deg(atan2f(-10, 200))) < 1e-3f);
        assert(fabsf(vr_angles[0] - rad2deg(asinf(20 / sqrtf(200 * 200 + 100 + 400)))) < 1e-3f);
        assert(vr_angles[0] > 0); /* positive pitch = looking down */
    }
    { /* hand aims 90 deg right of the head. Frame order as the engine:
       * mouse -> usercmd (aim lent) -> shots -> view (angles given back) */
        static struct vkvr_shm sh;
        unsigned char cmd[52];
        int it;
        sh.pose_valid = 1;
        sh.pose_q[3] = 1;
        sh.eye_q[0][3] = sh.eye_q[1][3] = 1;
        sh.hand_valid[1] = 1;
        sh.hand_q[1][1] = -0.70710678f, sh.hand_q[1][3] = 0.70710678f;
        shm = &sh;
        yaw0_set = 0;
        fake_eng[ENG_GET_VIEWANGLES] = (void *)fake_get_angles;
        fake_eng[ENG_SET_VIEWANGLES] = (void *)fake_set_angles;
        fake_eng[ENG_PM_TRACELINE] = NULL;
        eng_ang[1] = 30;
        body_ok = 0; /* new session, as after connecting */
        for (it = 0; it < 8; it++) {
            /* the game's own yaw changes (wobble at 3, a jump at 5): the
             * view never follows */
            float own = it >= 5 ? 130 : it >= 3 ? 33 : 30, view = 30, p[16];
            if (it == 3)
                eng_ang[1] += 3;
            if (it == 5)
                eng_ang[1] += 97;
            memset(cmd, 0, sizeof(cmd));
            vkx_create_move(0.011f, cmd, 1);
            if (it) /* the aim (from the last view) is lent while shots fire */
                assert(fabsf(eng_ang[1] - (30 - 90)) < 1e-2f);
            memset(p, 0, sizeof(p));                  /* client view from the lent angles */
            p[2] = 64, p[3] = eng_ang[0], p[4] = eng_ang[1], p[6] = 1, p[10] = -1, p[14] = 1;
            p[15] = 0.011f;
            vkx_view(p);
            assert(fabsf(eng_ang[1] - own) < 1e-3f);    /* given back */
            assert(fabsf(p[4] - view) < 1e-2f);         /* head and stick turn the view, nothing else */
        }
        /* weapon recoil script: the server forces the angles we sent (the
         * aim, 90 deg off the head) plus a kick; the view must not follow */
        for (it = 0; it < 4; it++) {
            float p[16];
            eng_ang[1] = vr_angles[1] + 2;
            memset(cmd, 0, sizeof(cmd));
            vkx_create_move(0.011f, cmd, 1);
            memset(p, 0, sizeof(p));
            p[2] = 64, p[3] = eng_ang[0], p[4] = eng_ang[1], p[6] = 1, p[10] = -1, p[14] = 1;
            p[15] = 0.011f;
            vkx_view(p);
            assert(fabsf(p[4] - 30) < 1e-2f);
        }
    }
    { /* status bar: format as the server sends it -> label lines */
        static const char fmt[] = "1 %p1\n2 Health: %i2%%\n9 hidden %i2";
        fake_eng[ENG_GET_PLAYER_INFO] = (void *)fake_player_info;
        hud_status_value(1, 3);
        hud_status_value(2, 87);
        hud_status_text(1, fmt, sizeof(fmt));
        assert(parse_status() == 3);
        assert(!strcmp(status_line[1], "Bob Health: 87%"));
        assert(hud_label_on());
        hud_status_text(1, "", 1);
        parse_status();
        assert(!hud_label_on());
    }
    { /* label position: a point 100 units in front of the head's view lands
       * 100/39.37 m along the head's -Z in LOCAL space */
        static struct vkvr_shm sh;
        float p[16] = {0, 0, 64, 0, 0, 0, 1, 0, 0, 0, -1, 0, 0, 0, 1, 0};
        float q[4] = {0, 0, 0, 1}, pos[3] = {0.1f, 1.6f, -0.2f};
        status_val[1] = 0; /* no player: use the laser hit */
        snprintf(status_line[0], STATUS_MAX, "monster");
        status_player = 0;
        aim_hit[0] = 100, aim_hit[1] = 0, aim_hit[2] = 64 - 24;
        aim_hit_ok = 1;
        label_place(&sh, p, q, pos);
        assert(sh.label_on);
        assert(fabsf(sh.label_pos[0] - 0.1f) < 1e-3f && fabsf(sh.label_pos[1] - 1.6f) < 1e-3f &&
               fabsf(sh.label_pos[2] - (-0.2f - 100 / UNITS_PER_M)) < 1e-3f);
        status_line[0][0] = 0;
        label_place(&sh, p, q, pos);
        assert(!sh.label_on);
    }
    { /* players on the laser: nearest body first, not past the wall, not
       * ones missing from this update */
        float from[3] = {0, 0, 0}, dir[3] = {1, 0, 0};
        unsigned char si[24] = {2};
        float sc = 7, hp = 55.4f, ar = -128;
        fake_eng[ENG_GET_ENTITY_BY_INDEX] = (void *)fake_ent_by_index;
        fake_eng[ENG_GET_LOCAL_PLAYER] = (void *)fake_local;
        fake_eng[ENG_GET_MAX_CLIENTS] = (void *)fake_maxc;
        fake_player(1, 0, 0, 0, 5);
        fake_player(2, 300, 10, -30, 5);  /* in line, chest a bit low */
        fake_player(3, 200, 60, 0, 5);    /* off to the side */
        assert(laser_player(from, dir, 1000) == 2);
        assert(laser_player(from, dir, 250) == 0);  /* wall in front */
        fake_player(3, 100, 0, 0, 5);
        assert(laser_player(from, dir, 1000) == 3); /* nearer */
        fake_player(3, 100, 0, 0, 4);
        assert(laser_player(from, dir, 1000) == 2); /* stale */
        /* the server's aim info arrives as a HUD text message */
        {
            static unsigned char tm[48];
            static const char text[] = "Friend:  Barney\nHealth:  100\nArmor:   0\nFrags:    0\n";
            const char *tp = text;
            float x = 0.04f, hold = 1.75f;
            tm[8] = 7, tm[9] = 207, tm[10] = 95;
            memcpy(tm + 12, &x, 4);
            memcpy(tm + 28, &hold, 4);
            memcpy(tm + 40, &tp, sizeof(tp));
            fake_tm = tm;
            fake_eng[ENG_TEXT_MESSAGE_GET] = (void *)fake_text_message_get;
            msg_hudtext("HudText", 16, "__TEXTMESSAGE3");
            assert(info_on && !strcmp(status_line[0], "Friend:  Barney") &&
                   !strcmp(status_line[3], "Frags:    0") && !status_line[4][0]);
            assert(info_rgb[1] == 207);
            info_on = 0;
            memset(status_line, 0, sizeof(status_line));
            x = 0.5f; /* some other HUD message: ignored */
            memcpy(tm + 12, &x, 4);
            msg_hudtext("HudText", 16, "__TEXTMESSAGE3");
            assert(!info_on);
        }
    }
    { /* a monster (entity 3, box 32x32x72 from its feet) under the laser hit:
       * the label is about it, and follows it after the laser leaves */
        static struct vkvr_shm sh;
        float p[16] = {0, 0, 64, 0, 0, 0, 1, 0, 0, 0, -1, 0, 0, 0, 1, 0};
        float q[4] = {0, 0, 0, 1}, pos[3] = {0, 0, 0};
        float mn[3] = {-16, -16, 0}, mx[3] = {16, 16, 72}, x0;
        fake_player(1, 0, 0, 0, 5);
        fake_player(2, 0, 500, 0, 5);
        fake_player(3, 200, 0, 0, 5);
        memcpy(fake_pl[3] + ENT_MINS, mn, 12);
        memcpy(fake_pl[3] + ENT_MAXS, mx, 12);
        aim_target = 0;
        aim_hit[0] = 185, aim_hit[1] = 2, aim_hit[2] = 40, aim_hit_ok = 1;
        assert(entity_at(aim_hit) == 3);
        snprintf(status_line[0], STATUS_MAX, "Enemy:  Zombie");
        sh.label.seq = 2;
        label_place(&sh, p, q, pos);
        assert(sh.label_on);
        x0 = sh.label_pos[0];
        /* it walks 100 units to its right (view +x is the world's -y here:
         * the view's right vector is p[9..11] = (0,-1,0)) */
        aim_hit_ok = 0;
        fake_player(3, 200, -100, 0, 5);
        memcpy(fake_pl[3] + ENT_MINS, mn, 12);
        memcpy(fake_pl[3] + ENT_MAXS, mx, 12);
        label_place(&sh, p, q, pos);
        assert(fabsf(sh.label_pos[0] - (x0 + 100 / UNITS_PER_M)) < 1e-3f);
        status_line[0][0] = 0;
        label_place(&sh, p, q, pos);
    }
    { /* vrview panel projection: a 0.2 x 0.1 m quad 1 m ahead of the eye
       * (90 deg fov, 1000 px image, shown whole in a 1000 px window) */
        struct mirror_eye me = {{0, 0, 0, 1}, {0, 0, 0}, {-1, 1, -1, 1},
                                1000, 1000, 0, 0, 1000, 1000, 1000, 1000};
        struct vkvr_mirror_quad mq = {VKVR_SRC_LABEL, 0, 0, 200, 100,
                                      {0, 0, 0, 1}, {0, 0, -1}, 0.2f, 0.1f};
        int32_t d[4], sr[4];
        assert(mirror_project(&mq, &me, d, sr));
        assert(d[0] == 450 && d[1] == 475 && d[2] == 550 && d[3] == 525);
        assert(sr[0] == 0 && sr[2] == 200 && sr[3] == 100);
        mq.p[2] = 1; /* behind the eye */
        assert(!mirror_project(&mq, &me, d, sr));
        mq.p[2] = -1, mq.p[0] = 1; /* its centre on the right edge: left half shows */
        assert(mirror_project(&mq, &me, d, sr));
        assert(d[2] == 1000 && sr[2] == 100 && sr[0] == 0);
    }
    puts("view ok");
    return 0;
}
