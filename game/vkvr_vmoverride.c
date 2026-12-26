/*
 * vkvr_vmoverride.c - Client-side VR viewmodel override (32-bit game side).
 *
 * Some Sven Co-op maps (e.g. yabma via yabma_models.txt) use Global Model
 * Replacement (.gmr) to swap unused weapons (crossbow, eagle, egon, gauss,
 * saw, barnacle grapple) to models/v_medkit.mdl to save precache slots, or
 * servers push unported custom/event viewmodels.
 *
 * In VR mode (VKVR_FORCE_MODELS=1, default on), when the active weapon has a
 * ported VR model in svencoop_addon/models/ and the engine's viewmodel is
 * missing, error.mdl, a mismatched medkit, or not present in svencoop_addon/,
 * we load our ported VR model client-side via studio_load_model() and write it
 * directly into cl.viewent->model before grips, scope, and rendering run.
 */
#include "vkvr_vmoverride.h"
#include "vkvr_weapons.h"
#include "vkvr_hands.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ENG_GET_VIEWMODEL 52
#define ENT_CUR 688
#define ES_MODELINDEX 40
#define ES_SEQUENCE 44
#define ES_SKIN 56
#define ES_BODY 100
#define ENT_MODEL 2964

struct vm_map {
    const char *weapon;  /* CurWeapon / WeaponList class name */
    const char *model;   /* canonical VR model under svencoop_addon/ */
    const char *alt_sub; /* optional substring in engine model -> alt_model */
    const char *alt_model;
};

/* Canonical VR models live under models/vkvr/weapons/ so GoldSrc seasonal
 * event folders (e.g. svencoop_event_xmas/models/v_crowbar.mdl) and map GMR
 * swaps (e.g. yabma_models.txt) can NEVER shadow them. */
static const struct vm_map weapon_models[] = {
    {"weapon_crowbar",       "models/vkvr/weapons/v_crowbar.mdl",        NULL, NULL},
    {"weapon_pipewrench",    "models/vkvr/weapons/v_pipe_wrench.mdl",    NULL, NULL},
    {"weapon_medkit",        "models/vkvr/weapons/v_medkit.mdl",         NULL, NULL},
    {"weapon_grapple",       "models/vkvr/weapons/v_bgrap.mdl",          NULL, NULL},
    {"weapon_9mmhandgun",    "models/vkvr/weapons/v_9mmhandgun.mdl",     NULL, NULL},
    {"weapon_glock",         "models/vkvr/weapons/v_9mmhandgun.mdl",     NULL, NULL},
    {"weapon_357",           "models/vkvr/weapons/v_357.mdl",            NULL, NULL},
    {"weapon_eagle",         "models/vkvr/weapons/v_desert_eagle.mdl",   NULL, NULL},
    {"weapon_uzi",           "models/vkvr/weapons/v_uzi.mdl",            NULL, NULL},
    {"weapon_uziakimbo",     "models/vkvr/weapons/v_uzi.mdl",            NULL, NULL},
    {"weapon_9mmAR",         "models/vkvr/weapons/v_9mmar.mdl",          NULL, NULL},
    {"weapon_9mmar",         "models/vkvr/weapons/v_9mmar.mdl",          NULL, NULL},
    {"weapon_mp5",           "models/vkvr/weapons/v_9mmar.mdl",          NULL, NULL},
    {"weapon_shotgun",       "models/vkvr/weapons/v_shotgun.mdl",        NULL, NULL},
    {"weapon_crossbow",      "models/vkvr/weapons/v_crossbow.mdl",       NULL, NULL},
    {"weapon_m16",           "models/vkvr/weapons/v_m16a2.mdl",          NULL, NULL},
    {"weapon_rpg",           "models/vkvr/weapons/v_rpg.mdl",            NULL, NULL},
    {"weapon_gauss",         "models/vkvr/weapons/v_gauss.mdl",          NULL, NULL},
    {"weapon_egon",          "models/vkvr/weapons/v_egon.mdl",           NULL, NULL},
    {"weapon_hornetgun",     "models/vkvr/weapons/v_hgun.mdl",           NULL, NULL},
    {"weapon_handgrenade",   "models/vkvr/weapons/v_grenade.mdl",        NULL, NULL},
    {"weapon_satchel",       "models/vkvr/weapons/v_satchel.mdl",        "radio", "models/vkvr/weapons/v_satchel_radio.mdl"},
    {"weapon_tripmine",      "models/vkvr/weapons/v_tripmine.mdl",       NULL, NULL},
    {"weapon_snark",         "models/vkvr/weapons/v_squeak.mdl",         NULL, NULL},
    {"weapon_sniperrifle",   "models/vkvr/weapons/v_m40a1.mdl",          NULL, NULL},
    {"weapon_m249",          "models/vkvr/weapons/v_saw.mdl",            NULL, NULL},
    {"weapon_sporelauncher", "models/vkvr/weapons/v_spore_launcher.mdl", NULL, NULL},
    {"weapon_displacer",     "models/vkvr/weapons/v_displacer.mdl",      NULL, NULL},
    {"weapon_shockrifle",    "models/vkvr/weapons/v_shock.mdl",          NULL, NULL},
    {"weapon_minigun",       "models/vkvr/weapons/v_minigun.mdl",        NULL, NULL},
    {"weapon_flamethrower",  "models/vkvr/weapons/v_flamethrower.mdl",   NULL, NULL},
    {"weapon_knife",         "models/vkvr/weapons/v_knife.mdl",          NULL, NULL},
    {"weapon_penguin",       "models/vkvr/weapons/v_penguin.mdl",        NULL, NULL},
    {"weapon_chubtoad",      "models/vkvr/weapons/v_chub.mdl",           NULL, NULL},
};
#define NUM_VM_MAPS ((int)(sizeof(weapon_models) / sizeof(weapon_models[0])))

/* Per-map cache of studio_load_model() pointers (cleared on HUD_VidInit). */
#define CACHE_MAX 64
static struct {
    const char *path;
    void *model;
    int nseq;
    int tried;
} load_cache[CACHE_MAX];
static int load_cache_n;

/* Per-map cache of whether an engine model name has an override in svencoop_addon/. */
static struct {
    char name[64];
    int in_addon;
} addon_cache[64];
static int addon_cache_n;

static int mode = -1; /* 0 = off, 1 = broken/unported only, 2 = always overwrite (default) */

static void init_mode(void)
{
    if (mode < 0) {
        const char *e = getenv("VKVR_FORCE_MODELS");
        if (e && !strcmp(e, "0"))
            mode = 0;
        else if (e && !strcmp(e, "1"))
            mode = 1;
        else
            mode = 2;
    }
}

void vmoverride_reset(void)
{
    load_cache_n = 0;
    addon_cache_n = 0;
}

static int str_contains_ci(const char *hay, const char *needle)
{
    char h[128], n[64];
    size_t i;
    if (!hay || !needle)
        return 0;
    for (i = 0; i + 1 < sizeof(h) && hay[i]; i++)
        h[i] = (char)tolower((unsigned char)hay[i]);
    h[i] = 0;
    for (i = 0; i + 1 < sizeof(n) && needle[i]; i++)
        n[i] = (char)tolower((unsigned char)needle[i]);
    n[i] = 0;
    return strstr(h, n) != NULL;
}

static int is_in_addon(const char *name)
{
    char path[256];
    FILE *f;
    int i;

    if (!name || !name[0])
        return 0;
    for (i = 0; i < addon_cache_n; i++)
        if (!strcmp(addon_cache[i].name, name))
            return addon_cache[i].in_addon;

    snprintf(path, sizeof(path), "svencoop_addon/%s", name);
    f = fopen(path, "rb");
    if (!f) {
        char *p;
        for (p = path + strlen("svencoop_addon/"); *p; p++)
            *p = (char)tolower((unsigned char)*p);
        f = fopen(path, "rb");
    }
    i = f != NULL;
    if (f)
        fclose(f);
    if (addon_cache_n < 64) {
        snprintf(addon_cache[addon_cache_n].name,
                 sizeof(addon_cache[addon_cache_n].name), "%s", name);
        addon_cache[addon_cache_n].in_addon = i;
        addon_cache_n++;
    }
    return i;
}

static void *load_vr_model(const char *path, int *nseq_out)
{
    int i;
    for (i = 0; i < load_cache_n; i++) {
        if (!strcmp(load_cache[i].path, path)) {
            if (nseq_out)
                *nseq_out = load_cache[i].nseq;
            return load_cache[i].model;
        }
    }
    if (!studio_ready() || load_cache_n >= CACHE_MAX)
        return NULL;
    /* Check file exists on disk before calling Mod_ForName */
    {
        long len = 0;
        void *f = read_game_file(path, &len);
        if (!f) {
            load_cache[load_cache_n].path = path;
            load_cache[load_cache_n].model = NULL;
            load_cache[load_cache_n].nseq = 0;
            load_cache[load_cache_n].tried = 1;
            load_cache_n++;
            return NULL;
        }
        free(f);
    }
    {
        void *m = studio_load_model(path);
        int ns = m ? studio_numseq(m) : 0;
        load_cache[load_cache_n].path = path;
        load_cache[load_cache_n].model = m;
        load_cache[load_cache_n].nseq = ns;
        load_cache[load_cache_n].tried = 1;
        load_cache_n++;
        if (nseq_out)
            *nseq_out = ns;
        return m;
    }
}

void vmoverride_apply(void)
{
    static void *last_logged_orig;
    static const char *last_logged_weap;
    void *const *eng = weapons_engine();
    const char *wname = weapons_current_name();
    char *ent;
    void *cur_model = NULL, *vr_model = NULL;
    const char *cur_name, *want_path = NULL;
    int i, nseq = 0, need_swap = 0;

    init_mode();
    if (!mode || !eng || !eng[ENG_GET_VIEWMODEL] || !wname || !wname[0] || !studio_ready())
        return;
    ent = ((void *(*)(void))eng[ENG_GET_VIEWMODEL])();
    if (!ent)
        return;
    memcpy(&cur_model, ent + ENT_MODEL, sizeof(cur_model));
    cur_name = cur_model ? (const char *)cur_model : "";
    /* Nothing drawn (dead / spectating / weapon holstered): do not spawn a gun */
    if (!cur_model || !cur_name[0])
        return;

    for (i = 0; i < NUM_VM_MAPS; i++) {
        if (!strcmp(wname, weapon_models[i].weapon)) {
            if (weapon_models[i].alt_sub && str_contains_ci(cur_name, weapon_models[i].alt_sub))
                want_path = weapon_models[i].alt_model;
            else
                want_path = weapon_models[i].model;
            break;
        }
    }
    if (!want_path)
        return;

    if (mode >= 2) {
        need_swap = strcmp(cur_name, want_path) != 0;
    } else {
        int is_medkit_weap = !strcmp(wname, "weapon_medkit");
        if (!cur_model || !cur_name[0])
            need_swap = 1;
        else if (str_contains_ci(cur_name, "error.mdl"))
            need_swap = 1;
        else if (!is_medkit_weap && str_contains_ci(cur_name, "medkit"))
            need_swap = 1;
        else if (!is_in_addon(cur_name))
            need_swap = 1;
    }
    if (!need_swap)
        return;

    vr_model = load_vr_model(want_path, &nseq);
    if (!vr_model || vr_model == cur_model)
        return;

    if (last_logged_orig != cur_model || last_logged_weap != wname) {
        last_logged_orig = cur_model;
        last_logged_weap = wname;
        fprintf(stderr, "vkvr: VR model override: %s (was %s) -> %s\n",
                wname, cur_name[0] ? cur_name : "<none>", want_path);
    }

    memcpy(ent + ENT_MODEL, &vr_model, sizeof(vr_model));
    {
        int32_t seq = 0, body = 0, midx = 0;
        int16_t skin = 0;
        int mismatched = !cur_model || !cur_name[0] ||
                         str_contains_ci(cur_name, "error.mdl") ||
                         (strcmp(wname, "weapon_medkit") != 0 &&
                          str_contains_ci(cur_name, "medkit"));
        memcpy(&midx, ent + ENT_CUR + ES_MODELINDEX, 4);
        if (midx == 0) {
            midx = 1;
            memcpy(ent + ENT_CUR + ES_MODELINDEX, &midx, 4);
        }
        memcpy(&seq, ent + ENT_CUR + ES_SEQUENCE, 4);
        if (nseq > 0 && (seq < 0 || seq >= nseq)) {
            seq = 0;
            memcpy(ent + ENT_CUR + ES_SEQUENCE, &seq, 4);
        }
        if (mismatched) {
            memcpy(ent + ENT_CUR + ES_SKIN, &skin, 2);
            memcpy(ent + ENT_CUR + ES_BODY, &body, 4);
        }
    }
}
