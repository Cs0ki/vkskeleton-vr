/*
 * The off hand (32-bit game side): a hand model drawn at the left
 * controller, as Team Beef's CSVR does with its models/v_hand.mdl.  The
 * model is not part of this project: tools/fetch_models.sh downloads CSVR's
 * into svencoop_addon/models/vkvr/v_hand.mdl.  Without it nothing is drawn.
 *
 * A client-side entity (model loaded through the studio API, as the client
 * loads player models): added to the frame's entity list in
 * HUD_CreateEntities (CL_CreateVisibleEntity), and moved to the hand in
 * the view hook, just before the frame is drawn from it.
 * Layouts: cl_entity_t / entity_state_t of the HL SDK (32-bit), as in
 * vkvr_game.c.  The model's own space: +X fingers, +Y left, +Z up; its
 * hand sits around HAND_CENTRE.
 */
#include "vkvr_offhand.h"
#include "vkvr_weapons.h"
#include "vkvr_hands.h"
#include "vkvr_vmoverride.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HAND_MODEL "models/vkvr/v_hand.mdl"
#define ENG_CL_CREATE_VISIBLE_ENTITY 61
#define ET_NORMAL 0

/* cl_entity_t (curstate at 688) */
#define ENT_SIZE 3000
#define ENT_CUR 688
#define ES_ORIGIN 16
#define ES_ANGLES 28
#define ES_MODELINDEX 40
#define ES_SEQUENCE 44
#define ES_RENDERAMT 76
#define ES_ANIMTIME 92
#define ES_FRAMERATE 96
#define ENT_ORIGIN 2888
#define ENT_ANGLES 2900
#define ENT_MODEL 2964

typedef void (*fn_void)(void);
typedef int (*fn_vidinit)(void);
static fn_void real_create_entities;
static fn_vidinit real_vidinit;
static _Alignas(16) char ent[4096];
static void *model;
static int file_ok = -1, tried, shown, model_nseq;
/* Model space point where the palm is: default for CSVR's v_hand.mdl;
 * origin-centered models (Lambda1VR's v_hand_*.mdl) auto-zero to {0,0,0}. */
static float hand_centre[3] = {10.5f, 4.5f, -4.4f};

static const char *hand_model_path(void)
{
    const char *e = getenv("VKVR_OFFHAND_MODEL");
    return (e && *e) ? e : HAND_MODEL;
}

static void hand_load(void)
{
    const char *path = hand_model_path();
    float mn[3], mx[3];

    if (tried || !studio_ready())
        return;
    tried = 1;
    if (file_ok < 0) {
        /* the engine may stop the game on a model it cannot find: look first */
        long len;
        void *f = read_game_file(path, &len);
        file_ok = f != NULL;
        free(f);
        if (!file_ok)
            fprintf(stderr, "vkvr: no %s (tools/fetch_models.sh): no off-hand model\n",
                    path);
    }
    if (!file_ok)
        return;
    /* the studio API's Mod_ForName: CL_LoadModel only finds models the
     * server precached */
    model = studio_load_model(path);
    if (model) {
        model_nseq = studio_numseq(model);
        if (studio_bounds(model, mn, mx) && mn[0] < 0.0f && mx[0] > 0.0f) {
            hand_centre[0] = hand_centre[1] = hand_centre[2] = 0.0f;
        } else {
            hand_centre[0] = 10.5f;
            hand_centre[1] = 4.5f;
            hand_centre[2] = -4.4f;
        }
    }
    fprintf(stderr, "vkvr: off-hand model %s%s\n", path, model ? "" : ": load failed");
}

/* each map: the engine may have dropped client-loaded models */
static int wrap_vidinit(void)
{
    tried = 0;
    model = NULL;
    shown = 0;
    weapons_reset_map();
    vmoverride_reset();
    return real_vidinit ? real_vidinit() : 1;
}

static void wrap_create_entities(void)
{
    void *const *eng = weapons_engine();
    if (real_create_entities)
        real_create_entities();
    if (!shown || !model || !eng || !eng[ENG_CL_CREATE_VISIBLE_ENTITY])
        return;
    memcpy(ent + ENT_MODEL, &model, sizeof(model));
    ((int (*)(int, void *))eng[ENG_CL_CREATE_VISIBLE_ENTITY])(ET_NORMAL, ent);
}

void *offhand_client_symbol(const char *name, void *real)
{
    if (!strcmp(name, "HUD_CreateEntities") && real != (void *)wrap_create_entities) {
        real_create_entities = (fn_void)real;
        return (void *)wrap_create_entities;
    }
    if (!strcmp(name, "HUD_VidInit") && real != (void *)wrap_vidinit) {
        real_vidinit = (fn_vidinit)real;
        return (void *)wrap_vidinit;
    }
    return NULL;
}

void offhand_place(const float org[3], const float ax[3][3], const float ang[3], int seq)
{
    static int hidden = -1;
    float o[3], zero = 0.0f;
    int k, one = 1, opaque = 255;

    if (hidden < 0) {
        const char *e = getenv("VKVR_OFFHAND");
        hidden = e && !strcmp(e, "0");
    }
    shown = 0;
    if (hidden || !org)
        return;
    hand_load();
    if (!model)
        return;
    if (model_nseq > 0 && (seq < 0 || seq >= model_nseq))
        seq = 0;
    /* origin: the palm centre at org, the model turned to ax */
    for (k = 0; k < 3; k++)
        o[k] = org[k] - (ax[0][k] * hand_centre[0] + ax[1][k] * hand_centre[1] +
                         ax[2][k] * hand_centre[2]);
    memcpy(ent + ENT_ORIGIN, o, 12);
    memcpy(ent + ENT_ANGLES, ang, 12);
    memcpy(ent + ENT_CUR + ES_ORIGIN, o, 12);
    memcpy(ent + ENT_CUR + ES_ANGLES, ang, 12);
    memcpy(ent + ENT_CUR + ES_SEQUENCE, &seq, 4);
    memcpy(ent + ENT_CUR + ES_MODELINDEX, &one, 4); /* nonzero: has a model */
    memcpy(ent + ENT_CUR + ES_RENDERAMT, &opaque, 4);
    memcpy(ent + ENT_CUR + ES_FRAMERATE, &zero, 4); /* hold frame 0 */
    memcpy(ent + ENT_CUR + ES_ANIMTIME, &zero, 4);
    shown = 1;
}
