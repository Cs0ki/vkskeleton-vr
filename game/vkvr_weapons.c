/*
 * Weapons for the VR weapon wheel (32-bit game side).
 *
 * Wraps client.so's Initialize to see the engine function table, and through
 * it the client's user-message hooks: WeaponList (name, bucket, position,
 * id of every weapon) and, for the wrist HUD (vkvr_hud.c), Health, Battery
 * and SayText.  Owned weapons come from HUD_TxferPredictionData, exactly as
 * the game's weapon menu does it: weapon_data_t[id].m_iId != 0 (Sven Co-op
 * SDK, cl_dll/entity.cpp and ammo.cpp UpdateWeaponList).
 * The owned weapons' HUD icons ("weapon" entry of sprites/<name>.txt, from
 * the .spr sheet it names) are decoded here and published in the shm; the
 * bridge draws the wheel, and a pick comes back as a wheel index, sent to
 * the server as the weapon's name (what the game's own weapon menu does).
 *
 * Message layouts are Sven Co-op 5.26's (ScriptedSnark/svencoop_sdk);
 * sizes are checked, anything else is ignored.
 */
#define _GNU_SOURCE
#include "../common/vkvr_proto.h"
#include "vkvr_weapons.h"
#include "vkvr_hud.h"
#include "vkvr_haptics.h"

#include <stdint.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_WEAPONS 256
#define ENG_TABLE 256 /* pointers copied from cl_enginefunc_t (>= its size) */
#define ENG_HOOK_USER_MSG 18
#define ENG_SERVER_CMD 19
#define ENG_CLIENT_CMD 20
#define ENG_V_APPLYSHAKE 56
#define ENG_HOOK_EVENT 69

typedef int (*fn_msg)(const char *name, int size, void *buf);
typedef int (*fn_hook_user_msg)(const char *name, fn_msg fn);
typedef int (*fn_initialize)(void *funcs, int version);
typedef void (*fn_txfer)(void *ps, const void *pps, void *pcd, const void *ppcd,
                         void *wd, const void *pwd);
#define WEAPON_DATA_SIZE 88 /* weapon_data_t: 22 four-byte fields */
typedef int (*fn_cmd)(const char *);

static void *const *engine;            /* the engine's own table */
static void *eng_copy[ENG_TABLE];      /* what client.so gets */
static fn_initialize real_initialize;
static fn_txfer real_txfer;
static fn_msg real_weaponlist, real_health, real_battery, real_saytext, real_custweapon,
    real_weaponspr, real_statustext, real_statusvalue, real_hudtext, real_damage,
    real_curweapon, real_setfov;
typedef int (*fn_hook_event)(const char *name, void *fn);
static int cur_weapon; /* the weapon in hand (CurWeapon) */
static int cur_fov = 90; /* server SetFOV (90 = unzoomed) */
static int suppress_flat_zoom;

static struct {
    char name[64];
    char sprite[64], dir[64];          /* HUD file: sprites/[dir/]sprite.txt */
    int bucket, pos, known, owned;
    int icon_state;                    /* 0 not tried, 1 ok, -1 none */
    struct vkvr_icon icon;
} weap[MAX_WEAPONS];
static int list_ids[VKVR_WHEEL_MAX], list_count = -1;
static uint32_t list_seq;              /* wheel_seq the list was published as */
static int changed = 1;

void *const *weapons_engine(void) { return engine; }

/* ---------------------------------------------------------- messages */

static int msg_weaponlist(const char *name, int size, void *buf)
{
    const unsigned char *b = buf;
    size_t n = size > 0 ? strnlen((const char *)b, (size_t)size) : 0;
    static int logged;

    /* Sven Co-op: name, ammo1 (byte), max1 (long), ammo2 (byte), max2
     * (long), slot, pos (bytes), id (short), flags = 15 bytes after the name.
     * HL: all bytes, 8. */
    if ((int)n + 1 + 8 <= size) {
        const unsigned char *f = b + n + 1;
        int sven = (int)n + 1 + 15 <= size;
        int id = sven ? f[12] | f[13] << 8 : f[6];
        if (id > 0 && id < MAX_WEAPONS && n < sizeof(weap[0].name)) {
            memcpy(weap[id].name, b, n + 1);
            memcpy(weap[id].sprite, b, n + 1); /* as the HUD: a fresh entry */
            weap[id].dir[0] = 0;
            weap[id].icon_state = 0;
            list_count = -1;
            weap[id].bucket = (signed char)f[sven ? 10 : 4];
            weap[id].pos = (signed char)f[sven ? 11 : 5];
            weap[id].known = 1;
            changed = 1;
        }
    } else if (!logged) {
        logged = 1;
        fprintf(stderr, "vkvr: WeaponList message of %d bytes not understood\n", size);
    }
    return real_weaponlist ? real_weaponlist(name, size, buf) : 1;
}

/* Sven: CustWeapon / WeaponSpr = short id, string: the HUD file's
 * directory / name for custom weapons (svencoop_sdk cl_dll/ammo.cpp) */
static void set_hud_file(const unsigned char *b, int size, int dir)
{
    int id = size >= 3 ? b[0] | b[1] << 8 : 0;
    size_t n = size >= 3 ? strnlen((const char *)b + 2, (size_t)size - 2) : 0;
    char *dst;
    if (id <= 0 || id >= MAX_WEAPONS || n >= sizeof(weap[0].dir))
        return;
    dst = dir ? weap[id].dir : weap[id].sprite;
    memcpy(dst, b + 2, n);
    dst[n] = 0;
    weap[id].icon_state = 0;
    list_count = -1; /* republish with the new icon */
    changed = 1;
}

static int msg_custweapon(const char *name, int size, void *buf)
{
    set_hud_file(buf, size, 1);
    return real_custweapon ? real_custweapon(name, size, buf) : 1;
}

static int msg_weaponspr(const char *name, int size, void *buf)
{
    set_hud_file(buf, size, 0);
    return real_weaponspr ? real_weaponspr(name, size, buf) : 1;
}

static int msg_health(const char *name, int size, void *buf)
{
    int32_t v;
    if (size >= 4) { /* READ_LONG */
        memcpy(&v, buf, 4);
        hud_set_health(v);
    }
    return real_health ? real_health(name, size, buf) : 1;
}

static int msg_battery(const char *name, int size, void *buf)
{
    const unsigned char *b = buf;
    if (size >= 2) /* READ_SHORT */
        hud_set_armor((int16_t)(b[0] | b[1] << 8));
    return real_battery ? real_battery(name, size, buf) : 1;
}

static int msg_saytext(const char *name, int size, void *buf)
{
    const char *b = buf;
    if (size >= 2) /* READ_BYTE client, READ_STRING text */
        hud_add_chat(b + 1, size - 1);
    return real_saytext ? real_saytext(name, size, buf) : 1;
}

/* StatusText: byte line, string; StatusValue: byte index, short value
 * (svencoop_sdk cl_dll/statusbar.cpp) */
static int msg_statustext(const char *name, int size, void *buf)
{
    const unsigned char *b = buf;
    if (size >= 2)
        hud_status_text(b[0], (const char *)b + 1, size - 1);
    return real_statustext ? real_statustext(name, size, buf) : 1;
}

static int msg_statusvalue(const char *name, int size, void *buf)
{
    const unsigned char *b = buf;
    if (size >= 3)
        hud_status_value(b[0], (int16_t)(b[1] | b[2] << 8));
    return real_statusvalue ? real_statusvalue(name, size, buf) : 1;
}

/* HudText: a message name; the engine holds the text (TextMessageGet,
 * client_textmessage_t). Sven's info on what you aim at is the one at
 * x 0.04 held 1.75 s (svencoop_sdk dlls/player_monsterinfo.cpp). */
#define ENG_TEXT_MESSAGE_GET 25
static int msg_hudtext(const char *name, int size, void *buf)
{
    char n[64];
    const unsigned char *m;
    /* the name is not always NUL-terminated in the message (READ_STRING
     * stops at the end) */
    snprintf(n, sizeof(n), "%.*s", size > 0 ? size : 0, (const char *)buf);
    if (n[0] && engine &&
        (m = ((void *(*)(const char *))engine[ENG_TEXT_MESSAGE_GET])(n[0] == '#' ? n + 1 : n))) {
        float x, hold;
        const char *text;
        memcpy(&x, m + 12, 4);
        memcpy(&hold, m + 28, 4);
        memcpy(&text, m + 40, sizeof(text));
        if (text && fabsf(x - 0.04f) < 0.001f && fabsf(hold - 1.75f) < 0.01f)
            hud_info_text(text, m[8], m[9], m[10]); /* colour 2, the brighter */
    }
    return real_hudtext ? real_hudtext(name, size, buf) : 1;
}

static void set_current(int id)
{
    if (id > 0 && id < MAX_WEAPONS && id != cur_weapon) {
        cur_weapon = id;
        cur_fov = 90;
        if (weap[id].known)
            fprintf(stderr, "vkvr: weapon in hand: %s\n", weap[id].name);
    }
}

/* SetFOV: byte fov (0 or 90 = normal, 18 = sniper, 20 = crossbow, etc.).
 * While VR optical scope is active, keep the real fov for vkvr_scope.c but
 * pass 0 (default) to client.so so the 3D weapon model stays visible and the
 * flat-screen 2D black scope mask does not cover the floating VR HUD. */
static int msg_setfov(const char *name, int size, void *buf)
{
    int fov = size >= 1 ? ((const unsigned char *)buf)[0] : 0;
    cur_fov = (fov > 0 && fov < 90) ? fov : 90;
    if (suppress_flat_zoom && cur_fov < 90) {
        unsigned char z = 0;
        return real_setfov ? real_setfov(name, 1, &z) : 1;
    }
    return real_setfov ? real_setfov(name, size, buf) : 1;
}

/* Sven: state (byte, bit 1 = current), id (short), clip, clip2 (longs);
 * HL: state, id, clip (bytes) */
static int msg_curweapon(const char *name, int size, void *buf)
{
    const unsigned char *b = buf;
    if (size >= 11 && (b[0] & 1))
        set_current((int16_t)(b[1] | b[2] << 8));
    else if (size == 3 && (b[0] & 1))
        set_current(b[1]);
    return real_curweapon ? real_curweapon(name, size, buf) : 1;
}

static int msg_damage(const char *name, int size, void *buf)
{
    haptics_damage(buf, size);
    return real_damage ? real_damage(name, size, buf) : 1;
}

static int hook_user_msg(const char *name, fn_msg fn)
{
    static const struct { const char *name; fn_msg *real, ours; } m[] = {
        {"WeaponList", &real_weaponlist, msg_weaponlist},
        {"Health", &real_health, msg_health},
        {"Battery", &real_battery, msg_battery},
        {"SayText", &real_saytext, msg_saytext},
        {"CustWeapon", &real_custweapon, msg_custweapon},
        {"WeaponSpr", &real_weaponspr, msg_weaponspr},
        {"StatusText", &real_statustext, msg_statustext},
        {"StatusValue", &real_statusvalue, msg_statusvalue},
        {"HudText", &real_hudtext, msg_hudtext},
        {"Damage", &real_damage, msg_damage},
        {"CurWeapon", &real_curweapon, msg_curweapon},
        {"SetFOV", &real_setfov, msg_setfov},
    };
    unsigned i;
    for (i = 0; i < sizeof(m) / sizeof(m[0]); i++)
        if (name && !strcmp(name, m[i].name)) {
            *m[i].real = fn;
            fn = m[i].ours;
            break;
        }
    return ((fn_hook_user_msg)engine[ENG_HOOK_USER_MSG])(name, fn);
}

/* Screen shake moves the view and the gun with the camera: in VR that is
 * the world shaking around you, so the client's V_ApplyShake does nothing. */
static void no_shake(float *origin, float *angles, float factor)
{
    (void)origin, (void)angles, (void)factor;
}

/* Weapon events (shots): wrapped so the gun hand buzzes (vkvr_haptics.c) */
static int hook_event(const char *name, void *fn)
{
    return ((fn_hook_event)engine[ENG_HOOK_EVENT])(name, haptics_wrap_event(name, fn));
}

static int wrap_initialize(void *funcs, int version)
{
    engine = funcs;
    /* shortcut: copies ENG_TABLE pointers, more than any known table; the
     * client copies its own (smaller) size out of this */
    memcpy(eng_copy, funcs, sizeof(eng_copy));
    eng_copy[ENG_HOOK_USER_MSG] = (void *)hook_user_msg;
    eng_copy[ENG_V_APPLYSHAKE] = (void *)no_shake;
    if (engine[ENG_HOOK_EVENT])
        eng_copy[ENG_HOOK_EVENT] = (void *)hook_event;
    return real_initialize(eng_copy, version);
}

/* The client copies the engine's weapon data, then its weapon menu takes a
 * weapon as owned when weapon_data_t[id].m_iId is set. */
static void wrap_txfer(void *ps, const void *pps, void *pcd, const void *ppcd,
                       void *wd, const void *pwd)
{
    int id;
    real_txfer(ps, pps, pcd, ppcd, wd, pwd);
    if (!wd)
        return;
    for (id = 1; id < MAX_WEAPONS; id++) {
        int32_t m;
        if (!weap[id].known)
            continue; /* only ids from WeaponList: within the engine's array */
        memcpy(&m, (char *)wd + (size_t)id * WEAPON_DATA_SIZE, 4);
        if ((m != 0) != weap[id].owned) {
            weap[id].owned = m != 0;
            changed = 1;
        }
    }
}

void *weapons_client_symbol(const char *name, void *real)
{
    if (!strcmp(name, "Initialize") && !real_initialize) {
        real_initialize = (fn_initialize)real;
        return (void *)wrap_initialize;
    }
    if (!strcmp(name, "HUD_TxferPredictionData") && !real_txfer) {
        real_txfer = (fn_txfer)real;
        return (void *)wrap_txfer;
    }
    return NULL;
}

/* ------------------------------------------------------------- icons */

void *read_game_file(const char *rel, long *len)
{
    static const char *dirs[] = {"svencoop_addon", "svencoop_downloads",
                                 "svencoop", "valve"};
    char path[512];
    unsigned i;

    for (i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        FILE *f;
        char *d;
        snprintf(path, sizeof(path), "%s/%s", dirs[i], rel);
        if (!(f = fopen(path, "rb"))) {
            /* the game's file system ignores case; most files are lowercase */
            char *c;
            for (c = path + strlen(dirs[i]); *c; c++)
                *c = (char)tolower((unsigned char)*c);
            if (!(f = fopen(path, "rb")))
                continue;
        }
        fseek(f, 0, SEEK_END);
        *len = ftell(f);
        fseek(f, 0, SEEK_SET);
        d = *len > 0 && *len < (32 << 20) ? malloc((size_t)*len + 1) : NULL;
        if (d && fread(d, 1, (size_t)*len, f) == (size_t)*len) {
            d[*len] = 0;
            fclose(f);
            return d;
        }
        free(d);
        fclose(f);
    }
    return NULL;
}

/* Decode rectangle (x,y,w,h) of frame 0 of a GoldSrc .spr into an icon. */
static int load_sprite_rect(const char *spr, int x, int y, int w, int h,
                            struct vkvr_icon *icon)
{
    char rel[160];
    long len = 0;
    unsigned char *d;
    int fmt, npal, fw, fh, ix, iy, ok = 0;
    float sc;

    snprintf(rel, sizeof(rel), "sprites/%s.spr", spr);
    if (!(d = read_game_file(rel, &len)))
        return 0;
    if (len >= 42 && !memcmp(d, "IDSP", 4) && d[4] == 2) {
        memcpy(&fmt, d + 12, 4);
        npal = d[40] | d[41] << 8;
        if (npal <= 256 && 42 + npal * 3 + 20 <= len) {
            const unsigned char *pal = d + 42, *fr = d + 42 + npal * 3;
            memcpy(&fw, fr + 12, 4);
            memcpy(&fh, fr + 16, 4);
            if (fw > 0 && fh > 0 && (long)(fr - d) + 20 + (long)fw * fh <= len &&
                x >= 0 && y >= 0 && w > 0 && h > 0 && x + w <= fw && y + h <= fh) {
                const unsigned char *px = fr + 20;
                sc = 1.0f;
                if (w * sc > VKVR_ICON_W) sc = (float)VKVR_ICON_W / w;
                if (h * sc > VKVR_ICON_H) sc = (float)VKVR_ICON_H / h;
                icon->w = (uint32_t)(w * sc);
                icon->h = (uint32_t)(h * sc);
                for (iy = 0; iy < (int)icon->h; iy++)
                    for (ix = 0; ix < (int)icon->w; ix++) {
                        int idx = px[(y + (int)(iy / sc)) * fw + x + (int)(ix / sc)];
                        unsigned char *o = icon->rgba + (iy * icon->w + ix) * 4;
                        const unsigned char *c = pal + 3 * (idx < npal ? idx : 0);
                        int a = 255;
                        if (fmt == 1) {                                 /* additive */
                            a = 0;
                            if (c[0] < 40 && c[1] < 40 && c[2] < 40)
                                a = -1; /* the sheets' near-black background */
                        }
                        else if (fmt == 3 && idx == 255) a = -1;        /* alphatest */
                        else if (fmt == 2) { a = idx; c = pal + 3 * (npal - 1); }
                        if (a < 0) {
                            memset(o, 0, 4);
                            continue;
                        }
                        o[0] = fmt == 2 ? c[0] * a / 255 : c[0];
                        o[1] = fmt == 2 ? c[1] * a / 255 : c[1];
                        o[2] = fmt == 2 ? c[2] * a / 255 : c[2];
                        o[3] = (unsigned char)a;
                    }
                ok = 1;
            }
        }
    }
    free(d);
    return ok;
}

/* Sprite `entry` of sprites/<txtname>.txt (640 resolution preferred). */
int load_txt_sprite(const char *txtname, const char *entry, struct vkvr_icon *icon)
{
    char rel[128], *txt, *tok, *save = NULL;
    char best_spr[64] = "";
    int best_res = -1, bx = 0, by = 0, bw = 0, bh = 0, n, i;
    long len;

    snprintf(rel, sizeof(rel), "sprites/%s.txt", txtname);
    if (!(txt = read_game_file(rel, &len)))
        return 0;
    for (tok = txt; (tok = strstr(tok, "//")); ) /* blank out // comments */
        while (*tok && *tok != '\n')
            *tok++ = ' ';
    tok = strtok_r(txt, " \t\r\n", &save);
    n = tok ? atoi(tok) : 0;
    for (i = 0; i < n; i++) {
        char *f[7];
        int k;
        for (k = 0; k < 7 && (f[k] = strtok_r(NULL, " \t\r\n", &save)); k++)
            ;
        if (k < 7)
            break;
        if (!strcmp(f[0], entry)) {
            int res = atoi(f[1]);
            int score = res == 640 ? 100000 : res; /* 640 icons fit the wheel */
            if (score > best_res && strlen(f[2]) < sizeof(best_spr)) {
                best_res = score;
                strcpy(best_spr, f[2]);
                bx = atoi(f[3]); by = atoi(f[4]); bw = atoi(f[5]); bh = atoi(f[6]);
            }
        }
    }
    free(txt);
    return best_res >= 0 && load_sprite_rect(best_spr, bx, by, bw, bh, icon);
}

/* ----------------------------------------------------- list and picks */

static int owned(int id)
{
    return weap[id].known && weap[id].owned;
}

void weapons_update(struct vkvr_shm *s)
{
    int all[MAX_WEAPONS], ids[VKVR_WHEEL_MAX], na = 0, n, id, i, j;

    if (!changed && list_count >= 0)
        return;
    changed = 0;
    for (id = 1; id < MAX_WEAPONS; id++) { /* insertion sort: bucket, pos */
        if (!owned(id))
            continue;
        for (i = na; i > 0 && (weap[all[i - 1]].bucket > weap[id].bucket ||
                               (weap[all[i - 1]].bucket == weap[id].bucket &&
                                weap[all[i - 1]].pos > weap[id].pos)); i--)
            all[i] = all[i - 1];
        all[i] = id;
        na++;
    }
    /* shortcut: more than VKVR_WHEEL_MAX (32) weapons -> the last buckets
     * are left off the wheel */
    n = na < VKVR_WHEEL_MAX ? na : VKVR_WHEEL_MAX;
    memcpy(ids, all, sizeof(int) * (size_t)n);
    if (n == list_count && !memcmp(ids, list_ids, sizeof(int) * (size_t)n))
        return;
    memcpy(list_ids, ids, sizeof(int) * (size_t)n);
    list_count = n;
    for (i = 0; i < n; i++)
        if (!weap[ids[i]].icon_state) {
            char txt[130];
            snprintf(txt, sizeof(txt), "%s%s%s", weap[ids[i]].dir,
                     weap[ids[i]].dir[0] ? "/" : "", weap[ids[i]].sprite);
            weap[ids[i]].icon_state =
                load_txt_sprite(txt, "weapon", &weap[ids[i]].icon) ? 1 : -1;
        }
    __atomic_add_fetch(&s->wheel_seq, 1, __ATOMIC_ACQ_REL);
    s->wheel_count = (uint32_t)n;
    for (i = 0; i < n; i++) {
        if (weap[ids[i]].icon_state == 1) {
            s->wheel_icon[i] = weap[ids[i]].icon;
        } else { /* no icon: the bridge shows the wheel number */
            s->wheel_icon[i].w = s->wheel_icon[i].h = 0;
        }
    }
    list_seq = __atomic_add_fetch(&s->wheel_seq, 1, __ATOMIC_ACQ_REL);
    for (j = 0, i = 0; i < MAX_WEAPONS; i++)
        j += weap[i].known;
    fprintf(stderr, "vkvr: weapon wheel (%d known): %d weapon(s):", j, n);
    for (j = 0; j < n; j++) {
        fprintf(stderr, " %s%s%s%s%s", weap[ids[j]].name,
                weap[ids[j]].icon_state == 1 ? "" : "(no icon: sprites/",
                weap[ids[j]].icon_state == 1 ? "" : weap[ids[j]].dir,
                weap[ids[j]].icon_state == 1 || !weap[ids[j]].dir[0] ? "" : "/",
                weap[ids[j]].icon_state == 1 ? "" : weap[ids[j]].sprite);
        if (weap[ids[j]].icon_state != 1)
            fprintf(stderr, ".txt)");
    }
    fprintf(stderr, "\n");
}

void weapons_reset_publish(void)
{
    list_count = -1; /* republish to the next bridge */
    changed = 1;
}

void weapons_reset_map(void)
{
    cur_weapon = 0;
    cur_fov = 90;
}

int weapons_select(uint32_t list, uint32_t index)
{
    char c[80];

    if (!engine)
        return 0;
    if (list == 0) { /* numbered wheel: the game's slot command */
        if (index < VKVR_SLOTS) {
            snprintf(c, sizeof(c), "slot%u", index + 1);
            ((fn_cmd)engine[ENG_CLIENT_CMD])(c);
        }
    } else if (list == list_seq && (int)index < list_count) {
        ((fn_cmd)engine[ENG_SERVER_CMD])(weap[list_ids[index]].name);
        return list_ids[index];
    }
    return 0;
}

int weapons_current(void)
{
    return owned(cur_weapon) ? cur_weapon : 0;
}

const char *weapons_current_name(void)
{
    return (cur_weapon > 0 && cur_weapon < MAX_WEAPONS && weap[cur_weapon].known)
               ? weap[cur_weapon].name : "";
}

int weapons_fov(void)
{
    return cur_fov;
}

void weapons_set_vr_scope(int on)
{
    suppress_flat_zoom = on != 0;
}

int weapons_select_id(int id)
{
    if (!engine || id <= 0 || id >= MAX_WEAPONS || !owned(id))
        return 0;
    ((fn_cmd)engine[ENG_SERVER_CMD])(weap[id].name);
    return id;
}

/* Melee weapons: the crowbar, the pipe wrench, knives, and any other
 * weapon of the first slot but the medkit and the barnacle grapple. */
int weapons_is_melee(int id)
{
    if (id <= 0 || id >= MAX_WEAPONS || !weap[id].name[0])
        return 0;
    if (!strcmp(weap[id].name, "weapon_crowbar") || !strcmp(weap[id].name, "weapon_pipewrench") ||
        strstr(weap[id].name, "knife"))
        return 1;
    return weap[id].bucket == 0 && !strstr(weap[id].name, "medkit") &&
           !strstr(weap[id].name, "grapple");
}

/* The weapon on your hip: the crowbar, else the pipe wrench, else any other
 * owned melee weapon. */
int weapons_melee(void)
{
    static const char *const pref[] = {"weapon_crowbar", "weapon_pipewrench"};
    unsigned k;
    int id;

    for (k = 0; k < sizeof(pref) / sizeof(pref[0]); k++)
        for (id = 1; id < MAX_WEAPONS; id++)
            if (owned(id) && !strcmp(weap[id].name, pref[k]))
                return id;
    for (id = 1; id < MAX_WEAPONS; id++)
        if (owned(id) && weapons_is_melee(id))
            return id;
    return 0;
}
