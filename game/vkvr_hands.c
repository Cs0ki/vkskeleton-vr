/* Hide the hands on the viewmodel: your own hands are the controllers.
 *
 * In the engine's loaded copy of the model (never the file), meshes whose
 * texture looks like a hand/arm/glove get an empty triangle command list,
 * so the studio renderer draws nothing for them. VKVR_HIDE_HANDS=0 keeps
 * them. Layouts: svencoop_sdk common/studio.h, r_studioint.h.
 */
#include "vkvr_hands.h"
#include "vkvr_weapons.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*fn_get_studio)(int version, void **ppinterface, void *pstudio);
typedef void *(*fn_extradata)(void *model);

static fn_get_studio real_get_studio;
static void *const *studio_api;        /* engine_studio_api_t */
#define STUDIO_MOD_FOR_NAME 3
#define STUDIO_MOD_EXTRADATA 4

/* studiohdr_t / mstudio*_t offsets (32-bit) */
#define HDR_NUMTEXTURES 180
#define HDR_TEXTUREINDEX 184
#define HDR_NUMSKINREF 192
#define HDR_SKININDEX 200
#define HDR_NUMBODYPARTS 204
#define HDR_BODYPARTINDEX 208
#define TEX_SIZE 80                    /* name[64], flags, w, h, index */
#define BODYPART_SIZE 76               /* name[64], nummodels, base, modelindex */
#define MODEL_SIZE 112                 /* name[64], type, radius, nummesh, meshindex, ... */
#define MESH_SIZE 20                   /* numtris, triindex, skinref, numnorms, normindex */

static int32_t rd(const char *b, long off) { int32_t v; memcpy(&v, b + off, 4); return v; }

/* hand, arm, glove... in the texture name (not "handle", "farm", "armor"...) */
int hands_texture(const char *name)
{
    static const char *const words[] = {"glove", "finger", "knuckle", "sleeve",
                                        "forearm", "view_skin", "remap"};
    char l[64];
    const char *h;
    unsigned i;

    for (i = 0; i + 1 < sizeof(l) && name[i]; i++)
        l[i] = (char)tolower((unsigned char)name[i]);
    l[i] = 0;
    for (i = 0; i < sizeof(words) / sizeof(words[0]); i++)
        if (strstr(l, words[i]))
            return 1;
    for (h = l; (h = strstr(h, "hand")); h += 4)
        if (strncmp(h, "handle", 6))
            return 1;
    for (h = l; (h = strstr(h, "arm")); h += 3) {
        if (!strncmp(h, "armor", 5) || !strncmp(h, "armour", 6))
            continue;
        if (h > l && (h[-1] == 'f' || h[-1] == 'l' || h[-1] == 'w' || h[-1] == 'h'))
            continue;
        return 1;
    }
    return 0;
}

/* Blank the hand meshes of a loaded studio model (hdr: studiohdr_t in
 * memory, len: its size). Textures can live in the model or, when it has
 * none, in <name>T.mdl (tex). Returns the number of meshes hidden. */
int hands_strip(char *hdr, long len, const char *tex, long tlen)
{
    int nb, b, m, k, hidden = 0;
    int ntex, nskin;
    long texi, skini;

    if (!tex) {
        tex = hdr;
        tlen = len;
    }
    ntex = rd(tex, HDR_NUMTEXTURES);
    texi = rd(tex, HDR_TEXTUREINDEX);
    nskin = rd(tex, HDR_NUMSKINREF);
    skini = rd(tex, HDR_SKININDEX);
    if (ntex <= 0 || texi < 0 || texi + (long)ntex * TEX_SIZE > tlen ||
        nskin < 0 || skini < 0 || skini + (long)nskin * 2 > tlen)
        return 0;
    nb = rd(hdr, HDR_NUMBODYPARTS);
    for (b = 0; b < nb; b++) {
        long bp = rd(hdr, HDR_BODYPARTINDEX) + (long)b * BODYPART_SIZE;
        if (bp < 0 || bp + BODYPART_SIZE > len)
            return hidden;
        for (m = 0; m < rd(hdr, bp + 64); m++) {
            long mo = rd(hdr, bp + 72) + (long)m * MODEL_SIZE;
            if (mo < 0 || mo + MODEL_SIZE > len)
                return hidden;
            for (k = 0; k < rd(hdr, mo + 72); k++) {
                long me = rd(hdr, mo + 76) + (long)k * MESH_SIZE, tri;
                int skinref, t;
                int16_t t16;
                if (me < 0 || me + MESH_SIZE > len)
                    return hidden;
                skinref = rd(hdr, me + 8);
                if (skinref < 0 || skinref >= nskin)
                    continue;
                memcpy(&t16, tex + skini + (long)skinref * 2, 2); /* skin family 0 */
                t = t16;
                tri = rd(hdr, me + 4);
                if (t < 0 || t >= ntex || tri < 0 || tri + 2 > len ||
                    !hands_texture(tex + texi + (long)t * TEX_SIZE))
                    continue;
                memset(hdr + tri, 0, 2); /* tri command list ends at once */
                hidden++;
            }
        }
    }
    return hidden;
}

static int wrap_get_studio(int version, void **ppinterface, void *pstudio)
{
    if (!studio_api)
        fprintf(stderr, "vkvr: studio interface seen\n");
    studio_api = pstudio;
    return real_get_studio(version, ppinterface, pstudio);
}

void *hands_client_symbol(const char *name, void *real)
{
    /* every lookup: the export is looked up more than once, and the last
     * one is what gets called */
    if (!strcmp(name, "HUD_GetStudioModelInterface") && real != (void *)wrap_get_studio) {
        real_get_studio = (fn_get_studio)real;
        return (void *)wrap_get_studio;
    }
    return NULL;
}

int studio_ready(void) { return studio_api && studio_api[STUDIO_MOD_FOR_NAME]; }

/* Load a model the server never precached (the client's own models). */
void *studio_load_model(const char *name)
{
    if (!studio_api || !studio_api[STUDIO_MOD_FOR_NAME])
        return NULL;
    return ((void *(*)(const char *, int))studio_api[STUDIO_MOD_FOR_NAME])(name, 0);
}

/* A studio model's box around its whole mesh (studiohdr_t bbmin/bbmax, or
 * its first sequence's; model space); 0 if it is not a loaded studio model. */
int studio_bounds(void *model, float mn[3], float mx[3])
{
    char *hdr;
    if (!model || !studio_api || !studio_api[STUDIO_MOD_EXTRADATA] ||
        !(hdr = ((fn_extradata)studio_api[STUDIO_MOD_EXTRADATA])(model)) ||
        memcmp(hdr, "IDST", 4))
        return 0;
    memcpy(mn, hdr + 112, 12);
    memcpy(mx, hdr + 124, 12);
    if (!(mx[0] > mn[0] && mx[1] > mn[1] && mx[2] > mn[2]) && rd(hdr, 164) > 0) {
        /* often left empty: the first sequence's box (mstudioseqdesc_t) */
        memcpy(mn, hdr + rd(hdr, 168) + 96, 12);
        memcpy(mx, hdr + rd(hdr, 168) + 108, 12);
    }
    return mx[0] > mn[0] && mx[1] > mn[1] && mx[2] > mn[2];
}

/* Number of sequences in a loaded studio model (0 if unavailable). */
int studio_numseq(void *model)
{
    char *hdr;
    if (!model || !studio_api || !studio_api[STUDIO_MOD_EXTRADATA] ||
        !(hdr = ((fn_extradata)studio_api[STUDIO_MOD_EXTRADATA])(model)) ||
        memcmp(hdr, "IDST", 4))
        return 0;
    return rd(hdr, 164);
}

/* Called each frame with the viewmodel entity's model_t (name[64] first). */
void hands_update(void *model)
{
    static void *done[64];
    static int ndone, enabled = -1;
    const char *e, *name = model;
    char *hdr, rel[80];
    void *t = NULL;
    long len, tlen = 0;
    int i, n;

    if (enabled < 0)
        enabled = !(e = getenv("VKVR_HIDE_HANDS")) || strcmp(e, "0");
    if (!enabled || !model || !studio_api || !studio_api[STUDIO_MOD_EXTRADATA])
        return;
    if (!(hdr = ((fn_extradata)studio_api[STUDIO_MOD_EXTRADATA])(model)))
        return;
    for (i = 0; i < ndone; i++)
        if (done[i] == hdr)
            return;
    if (ndone == 64)
        ndone = 0; /* shortcut: forget old models; re-stripping is harmless */
    done[ndone++] = hdr;
    len = rd(hdr, 72); /* studiohdr_t.length */
    if (rd(hdr, HDR_NUMTEXTURES) == 0 && (n = (int)strnlen(name, 64)) > 4 && n < 64) {
        snprintf(rel, sizeof(rel), "%.*sT.mdl", n - 4, name);
        t = read_game_file(rel, &tlen);
    }
    n = hands_strip(hdr, len, t, tlen);
    free(t);
    fprintf(stderr, "vkvr: %s: %d hand mesh(es) hidden\n", name, n);
}
