/* View-matrix helpers of the game module:
 *   gcc -w -Ivkskeleton/src -o /tmp/test_view tests/test_view.c -lm && /tmp/test_view */
#include "../game/vkvr_game.c"
#include "../game/vkvr_weapons.c"
#include "../game/vkvr_hud.c"
#include "../game/vkvr_hands.c"
#include "../game/vkvr_mirror.c"
#include "../game/vkvr_haptics.c"
#include "../game/vkvr_grips.c"
#include "../game/vkvr_offhand.c"
#include "../game/vkvr_gestures.c"
#include "../game/vkvr_cursor.c"
#include "../game/vkvr_scope.c"
#include "../game/vkvr_vmoverride.c"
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
static void *ev_args_seen;
static void fake_event(void *args) { ev_args_seen = args; }
static char server_cmd[64];
static int fake_server_cmd(const char *c) { snprintf(server_cmd, sizeof(server_cmd), "%s", c); return 0; }
static char client_cmd[64];
static int fake_client_cmd(const char *c) { snprintf(client_cmd, sizeof(client_cmd), "%s", c); return 0; }
/* one view with the given buttons and hand positions (LOCAL, metres) */
static void view_with(struct vkvr_shm *sh, uint32_t buttons, const float *l, const float *r)
{
    float p[64] = {0, 0, 64, 0, 0, 0, 1, 0, 0, 0, -1, 0, 0, 0, 1, 0.011f};
    sh->buttons = buttons;
    memcpy(sh->hand_p[0], l, 12);
    memcpy(sh->hand_p[1], r, 12);
    vkx_view(p);
}
/* one view with the head at height y (m) and the game's view height vh,
 * eye at z; ref_params onground / waterlevel.  Returns the camera z. */
static float view_at(struct vkvr_shm *sh, uint32_t buttons, const float *l, const float *r,
                     float y, float vh, int ground, int water, float z)
{
    float p[64] = {0, 0, z, 0, 0, 0, 1, 0, 0, 0, -1, 0, 0, 0, 1, 0.011f};
    p[30] = vh;
    memcpy(p + 20, &ground, 4);
    memcpy(p + 21, &water, 4);
    sh->pose_p[1] = y;
    sh->buttons = buttons;
    memcpy(sh->hand_p[0], l, 12);
    memcpy(sh->hand_p[1], r, 12);
    vkx_view(p);
    return p[2];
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
            float p[64] = {pl[0], pl[1], 64, 0, 0, 0, 1, 0, 0, 0, -1, 0, 0, 0, 1, dt};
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
            float p[64];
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
        float p[64] = {0, 0, 64, 0, 0, 0, 1, 0, 0, 0, -1, 0, 0, 0, 1, 0};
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
        float p[64] = {0, 0, 64, 0, 0, 0, 1, 0, 0, 0, -1, 0, 0, 0, 1, 0};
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
    { /* two-handed aim: the gun points from the right hand through the
       * left, the right hand's up stays up */
        float r[3] = {0.16f, -0.25f, -0.35f}, l[3] = {0.10f, -0.17f, -0.62f};
        float q[4] = {0, 0, 0, 1}, m[3][3], f[3], len = 0;
        int k;
        for (k = 0; k < 3; k++)
            f[k] = l[k] - r[k], len += f[k] * f[k];
        len = sqrtf(len);
        assert(two_hand_aim(r, l, q));
        quat_matrix(q, m);
        for (k = 0; k < 3; k++)
            assert(fabsf(-m[k][2] - f[k] / len) < 1e-4f);
        assert(m[1][1] > 0.9f && fabsf(m[1][0]) < 1e-4f); /* no roll added */
        {   /* left hand behind the gun, or right on it: no change */
            float l2[3] = {0.10f, -0.20f, -0.10f}, l3[3] = {0.17f, -0.25f, -0.38f};
            float q2[4] = {0, 0, 0, 1};
            assert(!two_hand_aim(r, l2, q2) && q2[3] == 1);
            assert(!two_hand_aim(r, l3, q2) && q2[3] == 1);
        }
        {   /* mat_quat inverts quat_matrix */
            float q3[4] = {0.1f, -0.7f, 0.2f, 0.67f}, q4[4], n = 0, x[3], y[3], z[3];
            for (k = 0; k < 4; k++)
                n += q3[k] * q3[k];
            for (k = 0; k < 4; k++)
                q3[k] /= sqrtf(n);
            quat_matrix(q3, m);
            for (k = 0; k < 3; k++)
                x[k] = m[k][0], y[k] = m[k][1], z[k] = m[k][2];
            mat_quat(x, y, z, q4);
            for (k = 0; k < 4; k++)
                assert(fabsf(fabsf(q3[k]) - fabsf(q4[k])) < 1e-4f);
        }
    }
    { /* entity angles from axes: the studio convention of place_viewmodel */
        float ax[3][3], an[3];
        angle_axes(20, 135, 10, ax);
        axes_angles(ax, an);
        assert(fabsf(an[0] + 20) < 1e-3f && fabsf(an[1] - 135) < 1e-3f && fabsf(an[2] - 10) < 1e-3f);
    }
    { /* weapon grips file lines */
        char model[64];
        float v[5];
        assert(grips_parse_line("models/v_9mmar.mdl 4 -6 -10 2 -1.5\n", model, v));
        assert(!strcmp(model, "models/v_9mmar.mdl") && v[0] == 4 && v[2] == -10 && v[4] == -1.5f);
        assert(grips_parse_line("  models/v_rpg.mdl 1 2 3", model, v) && v[3] == 0 && v[4] == 0);
        assert(!grips_parse_line("# models/v_rpg.mdl 1 2 3", model, v));
        assert(!grips_parse_line("models/v_rpg.mdl 1 2", model, v));
        assert(!grips_parse_line("models/v_rpg.mdl 1 2 3 4", model, v));
        {
            float def[3] = {4, -6, -10}, off[3], ang[2];
            assert(!grips_get("models/v_nothing.mdl", def, off, ang));
            assert(off[0] == 4 && off[2] == -10 && ang[0] == 0);
        }
    }
    { /* buzz: the local player's weapon events, each slot its own feel */
        static struct vkvr_shm sh;
        int args[16] = {0, 1}, i;
        void (*w)(void *);
        fake_player(1, 0, 0, 0, 5); /* entity 1 = me */
        fake_eng[ENG_GET_LOCAL_PLAYER] = (void *)fake_local;
        haptics_attach(&sh);
        w = (void (*)(void *))haptics_wrap_event("events/shotgun1.sc", (void *)fake_event);
        assert((void *)w != (void *)fake_event);
        assert(haptics_wrap_event("events/shotgun1.sc", (void *)fake_event) == (void *)w);
        w(args);
        assert(ev_args_seen == args && sh.haptic[1].seq == 1 && sh.haptic[1].amplitude == 0.9f);
        assert(sh.haptic[0].seq == 0);
        args[1] = 2; /* someone else's shot */
        w(args);
        assert(sh.haptic[1].seq == 1);
        args[1] = 1;
        haptics_two_handed(1);
        w(args);
        assert(sh.haptic[0].seq == 1 && sh.haptic[1].seq == 2);
        haptics_two_handed(0);
        /* every slot reaches its own entry */
        for (i = 0; i < MAX_EVENTS; i++) {
            ev[i].real = fake_event;
            ev[i].amplitude = i / 100.0f;
            ev_fn[i](args);
            assert(sh.haptic[1].amplitude == i / 100.0f);
        }
        {
            unsigned char dmg[2] = {5, 10};
            uint32_t s0 = sh.haptic[0].seq;
            haptics_damage(dmg, 2);
            assert(sh.haptic[0].seq == s0 + 1 && fabsf(sh.haptic[0].amplitude - 0.675f) < 1e-4f);
        }
        haptics_attach(NULL);
    }
    { /* left grip: near the gun it is the second hand, else the flashlight;
       * right grip over the shoulder: crowbar, then back to the gun */
        static struct vkvr_shm sh;
        float r[3] = {0.16f, -0.25f, -0.35f}, near[3] = {0.10f, -0.17f, -0.62f};
        float far[3] = {-0.3f, -0.3f, -0.3f};
        unsigned char cmd[52];
        sh.pose_valid = 1;
        sh.pose_q[3] = 1;
        sh.eye_q[0][3] = sh.eye_q[1][3] = 1;
        sh.hand_valid[0] = sh.hand_valid[1] = 1;
        sh.hand_q[0][3] = sh.hand_q[1][3] = 1;
        shm = &sh;
        fake_eng[ENG_PM_TRACELINE] = NULL;
        fake_eng[ENG_SERVER_CMD] = (void *)fake_server_cmd;
        fake_eng[ENG_CLIENT_CMD] = (void *)fake_client_cmd;
        view_with(&sh, 0, near, r);
        view_with(&sh, VKVR_BTN_FLASHLIGHT, near, r);
        assert(two_hand && !flash_req && sh.haptic[0].seq);
        memset(cmd, 0, sizeof(cmd));
        vkx_create_move(0.011f, cmd, 1);
        assert(cmd[UC_IMPULSE] == 0);
        assert(vr_angles[0] < -5); /* aims up along the hands, not ahead */
        view_with(&sh, 0, near, r);
        assert(!two_hand);
        view_with(&sh, VKVR_BTN_FLASHLIGHT, far, r); /* away from the head: nothing */
        assert(!two_hand && !flash_req);
        {
            float lamp[3] = {0.02f, 0.14f, -0.05f}; /* on top of the head */
            view_with(&sh, 0, lamp, r);
            view_with(&sh, VKVR_BTN_FLASHLIGHT, lamp, r);
        }
        assert(!two_hand && flash_req);
        memset(cmd, 0, sizeof(cmd));
        vkx_create_move(0.011f, cmd, 1);
        assert(cmd[UC_IMPULSE] == 100 && !flash_req);
        view_with(&sh, 0, far, r);
        strcpy(weap[1].name, "weapon_crowbar");
        strcpy(weap[5].name, "weapon_9mmAR");
        weap[1].known = weap[1].owned = weap[5].known = weap[5].owned = 1;
        {   /* the weapon in hand from CurWeapon: state, id (short), clips */
            unsigned char cw[11] = {0, 1, 0, 5, 0, 0, 0, 0, 0, 0, 0};
            msg_curweapon("CurWeapon", 11, cw);  /* not current: ignored */
            assert(cur_weapon == 0);
            cw[0] = 1, cw[1] = 5;
            msg_curweapon("CurWeapon", 11, cw);
            assert(cur_weapon == 5 && weapons_current() == 5);
        }
        /* crowbar from the hip (the bridge sends VKVR_BTN_MELEE), the gun
         * back on release */
        view_with(&sh, VKVR_BTN_MELEE, far, r);
        assert(select_id == 1 && !strcmp(server_cmd, "weapon_crowbar"));
        memset(cmd, 0, sizeof(cmd));
        vkx_create_move(0.011f, cmd, 1);
        assert(cmd[UC_WEAPONSELECT] == 1);
        cur_weapon = 1;
        view_with(&sh, VKVR_BTN_MELEE, far, r);
        view_with(&sh, 0, far, r);
        assert(select_id == 5 && !strcmp(server_cmd, "weapon_9mmAR"));
        cur_weapon = 0; /* weapon in hand unknown: back with lastinv */
        view_with(&sh, VKVR_BTN_MELEE, far, r);
        view_with(&sh, 0, far, r);
        assert(!strcmp(client_cmd, "lastinv"));
        cur_weapon = 0;
        select_id = 0;
        /* the backpack out: Sven Co-op's inventory; again with a menu up:
         * closed */
        view_with(&sh, VKVR_BTN_PACK, far, r);
        assert(!strcmp(client_cmd, "inventory"));
        view_with(&sh, 0, far, r);
        menu_up = 1;
        view_with(&sh, VKVR_BTN_PACK, far, r);
        assert(!strcmp(client_cmd, "-inventory"));
        view_with(&sh, 0, far, r);
        menu_up = 0;
    }
    { /* body gestures, the pure parts */
        float head[3] = {0, 0, 0}, out[3] = {-0.3f, 0, -0.35f}, in[3] = {0.1f, 0, -0.3f};
        float a[3], d[3] = {-1, 0, 0}, d2[3] = {0, 1, -1};
        struct gest_swing sw = {0};
        float tip[3] = {0, 0, -0.5f};
        int k, starts = 0;

        assert(!gest_crouch(0, -0.29f, 0.3f) && gest_crouch(0, -0.31f, 0.3f));
        assert(gest_crouch(1, -0.26f, 0.3f) && !gest_crouch(1, -0.24f, 0.3f));
        assert(!gest_crouch(0, -1.0f, 0)); /* off */
        assert(gest_eye(28) == 64 && gest_eye(12) == 30 && gest_eye(-6) == 30);
        assert(gest_reach(0, head, out, 0.45f) && !gest_reach(0, head, in, 0.45f));
        assert(!gest_reach(0, head, out, 0.47f) && gest_reach(1, head, out, 0.47f));
        assert(!gest_reach(0, head, out, 0));
        assert(gest_at_head(head, (float[3]){0.05f, 0.15f, -0.08f}) && !gest_at_head(head, in));
        assert(!gest_at_head(head, (float[3]){-0.15f, 0.0f, 0.02f}));  /* beside: no */
        assert(!gest_at_head(head, (float[3]){0.0f, 0.15f, 0.25f}));   /* behind: no */
        gest_dir_angles(d, 0, 90, a);       /* to the left: yaw +90 */
        assert(fabsf(a[0]) < 1e-4f && fabsf(a[1] - 180) < 1e-3f && a[2] == 0);
        gest_dir_angles(d2, 0.5f, 0, a);    /* 45 up = pitch -45, yaw0 taken off */
        assert(fabsf(a[0] + 45) < 1e-3f && fabsf(a[1] + 0.5f * 180 / M_PI) < 1e-3f);
        /* swing: 1 m/s is no swing, 4 m/s is one, held for a moment; the next
         * needs a slow-down first */
        assert(!gest_swing_update(&sw, tip, 10.0, 2.5f));
        for (k = 1; k <= 5; k++) {
            tip[0] += 0.02f * 1.0f; /* 1 m/s */
            starts += gest_swing_update(&sw, tip, 10.0 + 0.02 * k, 2.5f);
        }
        assert(!starts && sw.armed);
        for (k = 6; k <= 10; k++) {
            tip[0] += 0.02f * 4.0f; /* 4 m/s */
            starts += gest_swing_update(&sw, tip, 10.0 + 0.02 * k, 2.5f);
        }
        assert(starts == 1 && gest_swing_held(&sw, 10.21) && !gest_swing_held(&sw, 10.4));
        assert(!gest_swing_update(&sw, tip, 10.205, 2.5f)); /* too soon: no sample */
        assert(!gest_swing_update(&sw, tip, 11.0, 2.5f) && !sw.armed); /* gap: restart */
        assert(!gest_swing_update(&sw, tip, 11.0, 0) && !sw.have);     /* off */
        {   /* not strokes: a wrist flick (fast, 10 cm), a fast jiggle (3 m/s
             * back and forth), walking (slow) */
            double t = 20.0;
            starts = 0;
            gest_swing_update(&sw, tip, t, 2.5f);
            for (k = 0; k < 5; k++)
                starts += gest_swing_update(&sw, tip, t += 0.02, 2.5f); /* still */
            for (k = 0; k < 2; k++) {
                tip[1] += 0.05f; /* 2.5 m/s... */
                starts += gest_swing_update(&sw, tip, t += 0.02, 2.5f);
            }
            tip[1] += 0.06f; /* ...3 m/s, but only 16 cm in all */
            starts += gest_swing_update(&sw, tip, t += 0.02, 2.5f);
            assert(!starts);
            for (k = 0; k < 20; k++) {
                tip[0] += (k & 1) ? -0.06f : 0.06f;
                starts += gest_swing_update(&sw, tip, t += 0.02, 2.5f);
            }
            assert(!starts);
            for (k = 0; k < 40; k++) {
                tip[2] += 0.02f; /* 1 m/s */
                starts += gest_swing_update(&sw, tip, t += 0.02, 2.5f);
            }
            assert(!starts);
            /* then a real stroke: 4 m/s for 0.15 s */
            for (k = 0; k < 8; k++) {
                tip[0] += 0.08f;
                starts += gest_swing_update(&sw, tip, t += 0.02, 2.5f);
            }
            assert(starts == 1);
        }
    }
    { /* crouching for real, crouch-jump, reaching out to use, swinging */
        static struct vkvr_shm sh;
        float r[3] = {0.16f, -0.25f, -0.35f}, l[3] = {-0.15f, -0.3f, -0.1f};
        float reach[3] = {-0.3f, -0.1f, -0.6f}, z;
        unsigned char cmd[52];
        uint16_t in;
        int k;

        sh.pose_valid = 1;
        sh.pose_q[3] = 1;
        sh.eye_q[0][3] = sh.eye_q[1][3] = 1;
        sh.hand_valid[0] = sh.hand_valid[1] = 1;
        sh.hand_q[0][3] = sh.hand_q[1][3] = 1;
        sh.crouch_drop = 0.3f;
        sh.use_reach = 0.45f;
        sh.swing_speed = 2.5f;
        sh.crouch_jump = 1;
        shm = &sh;
        yaw0_set = 0;
        cur_weapon = 5; /* the 9mmAR */
        /* standing: the camera is the game's eye */
        z = view_at(&sh, 0, l, r, 0, 28, 1, 0, 64);
        assert(fabsf(z - 64) < 1e-3f && !crouch_on);
        memset(cmd, 0, sizeof(cmd));
        vkx_create_move(0.011f, cmd, 1);
        memcpy(&in, cmd + UC_BUTTONS, 2);
        assert(!(in & (1 << 2)) && !(in & (1 << 5)) && !(in & 1));
        /* head 0.4 m down: duck.  The game ducks (view height 12, eye 34
         * lower); the camera stays with the head, eased under the hull top */
        z = view_at(&sh, 0, l, r, -0.4f, 28, 1, 0, 64);
        assert(crouch_on && duck_follow && z < 64 - 0.4f * UNITS_PER_M + 0.1f);
        memset(cmd, 0, sizeof(cmd));
        vkx_create_move(0.011f, cmd, 1);
        memcpy(&in, cmd + UC_BUTTONS, 2);
        assert(in & (1 << 2));
        for (k = 0; k < 100; k++)
            z = view_at(&sh, 0, l, r, -0.4f, 12, 1, 0, 30);
        assert(fabsf(z - GEST_DUCK_CAP) < 0.1f);
        /* deeper than the hull: the head itself */
        for (k = 0; k < 100; k++)
            z = view_at(&sh, 0, l, r, -1.0f, 12, 1, 0, 30);
        assert(fabsf(z - (64 - UNITS_PER_M)) < 0.1f);
        /* up again but stuck under a ceiling (still ducked): kept under it */
        for (k = 0; k < 100; k++)
            z = view_at(&sh, 0, l, r, 0, 12, 1, 0, 30);
        assert(!crouch_on && duck_follow && fabsf(z - GEST_DUCK_CAP) < 0.1f);
        /* out from under it: standing, eased back to the head */
        for (k = 0; k < 100; k++)
            z = view_at(&sh, 0, l, r, 0, 28, 1, 0, 64);
        assert(!duck_follow && fabsf(z - 64) < 0.1f);
        /* ducking with the button: the game's own view */
        z = view_at(&sh, VKVR_BTN_DUCK, l, r, -0.4f, 12, 1, 0, 30);
        assert(!duck_follow && fabsf(z - (30 - 0.4f * UNITS_PER_M)) < 0.1f);
        z = view_at(&sh, 0, l, r, 0, 28, 1, 0, 64);
        /* jump held: ducks in the air, not on the ground or swimming */
        view_at(&sh, VKVR_BTN_JUMP, l, r, 0, 28, 0, 0, 64);
        memset(cmd, 0, sizeof(cmd));
        vkx_create_move(0.011f, cmd, 1);
        memcpy(&in, cmd + UC_BUTTONS, 2);
        assert((in & (1 << 1)) && (in & (1 << 2)));
        view_at(&sh, VKVR_BTN_JUMP, l, r, 0, 28, 1, 0, 64);
        memset(cmd, 0, sizeof(cmd));
        vkx_create_move(0.011f, cmd, 1);
        memcpy(&in, cmd + UC_BUTTONS, 2);
        assert(!(in & (1 << 2)));
        view_at(&sh, VKVR_BTN_JUMP, l, r, 0, 28, 0, 2, 64);
        memset(cmd, 0, sizeof(cmd));
        vkx_create_move(0.011f, cmd, 1);
        memcpy(&in, cmd + UC_BUTTONS, 2);
        assert(!(in & (1 << 2)));
        /* left hand reached out: use, looking at the hand; a buzz */
        {
            uint32_t buzz = sh.haptic[0].seq;
            float ang[3];
            view_at(&sh, 0, reach, r, 0, 28, 1, 0, 64);
            assert(use_on && sh.haptic[0].seq != buzz);
            memset(cmd, 0, sizeof(cmd));
            vkx_create_move(0.011f, cmd, 1);
            memcpy(&in, cmd + UC_BUTTONS, 2);
            memcpy(ang, cmd + UC_VIEWANGLES, 12);
            assert(in & (1 << 5));
            assert(fabsf(ang[1] - vr_angles[1] - 26.565f) < 0.05f); /* atan(0.3/0.6) left */
            assert(fabsf(ang[0] - 8.48f) < 0.05f);                 /* a bit down */
            /* shooting meanwhile: the gun keeps its aim */
            view_at(&sh, VKVR_BTN_ATTACK, reach, r, 0, 28, 1, 0, 64);
            memset(cmd, 0, sizeof(cmd));
            vkx_create_move(0.011f, cmd, 1);
            memcpy(ang, cmd + UC_VIEWANGLES, 12);
            assert(!memcmp(ang, vr_angles, 12));
        }
        /* not with the hand on the gun or two-handed, nor close in */
        {
            float near[3] = {0.10f, -0.17f, -0.62f};
            view_at(&sh, 0, near, r, 0, 28, 1, 0, 64);
            assert(!use_on);
            view_at(&sh, 0, l, r, 0, 28, 1, 0, 64);
            assert(!use_on);
        }
        /* a swing with the crowbar in hand: attack, towards the club */
        swing.have = 1;
        swing.n = 1;
        swing.s[0].t = now_s();
        swing.until = now_s() + 5;
        cur_weapon = 1;
        view_at(&sh, 0, l, r, 0, 28, 1, 0, 64);
        assert(swing_on);
        memset(cmd, 0, sizeof(cmd));
        vkx_create_move(0.011f, cmd, 1);
        memcpy(&in, cmd + UC_BUTTONS, 2);
        assert((in & 1) && !memcmp(cmd + UC_VIEWANGLES, swing_angles, 12));
        assert(swing_angles[1] < vr_angles[1]); /* tip right of the head */
        /* not with a gun */
        weap[5].bucket = 2;
        cur_weapon = 5;
        view_at(&sh, 0, l, r, 0, 28, 1, 0, 64);
        assert(!swing_on && !swing.have);
        assert(weapons_is_melee(1) && !weapons_is_melee(5) && !weapons_is_melee(0));
        cur_weapon = 0;
    }
    { /* menus: panel position to window pixel; while the menu has the
       * triggers they do not shoot */
        static struct vkvr_shm sh;
        float uv[2] = {0.5f, 0.25f}, lo[2] = {-0.2f, 1.5f};
        float r[3] = {0.16f, -0.25f, -0.35f}, l[3] = {-0.15f, -0.3f, -0.1f};
        unsigned char cmd[52];
        uint16_t in;
        int x, y;

        cursor_pixel(uv, 1281, 721, &x, &y);
        assert(x == 640 && y == 180);
        cursor_pixel(lo, 1280, 720, &x, &y);
        assert(x == 0 && y == 719);
        assert(cursor_frame(NULL) == 0 && !cursor_owns_triggers());
        sh.pose_valid = 1;
        sh.pose_q[3] = 1;
        sh.eye_q[0][3] = sh.eye_q[1][3] = 1;
        sh.hand_valid[0] = sh.hand_valid[1] = 1;
        sh.hand_q[0][3] = sh.hand_q[1][3] = 1;
        shm = &sh;
        view_at(&sh, VKVR_BTN_ATTACK | VKVR_BTN_ATTACK2 | VKVR_BTN_JUMP, l, r, 0, 28, 1, 0, 64);
        owns = 1; /* as cursor_frame sets it */
        memset(cmd, 0, sizeof(cmd));
        vkx_create_move(0.011f, cmd, 1);
        memcpy(&in, cmd + UC_BUTTONS, 2);
        assert(!(in & 1) && !(in & (1 << 11)) && (in & (1 << 1)));
        owns = 0;
        memset(cmd, 0, sizeof(cmd));
        vkx_create_move(0.011f, cmd, 1);
        memcpy(&in, cmd + UC_BUTTONS, 2);
        assert((in & 1) && (in & (1 << 11)));
    }
    puts("view ok");
    return 0;
}
