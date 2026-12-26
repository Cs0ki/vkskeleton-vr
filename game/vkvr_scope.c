/*
 * vkvr_scope.c - VR Picture-in-Picture optical scope (sniper rifle, crossbow,
 * CS 1.6 sniper rifles, ACOG optics).
 *
 * Places a 3D circular optical lens disc on the weapon's ocular eyepiece in
 * head-eye space and aims a dedicated magnified scope camera straight down
 * the weapon's aim ray (so crosshair center == exact bullet/bolt impact!).
 *
 * Console commands:
 *   vr_scope [0|1]                 toggle optical scope shader
 *   vr_scope_zoom <mult>           override zoomed magnification (0 = auto)
 *   vr_scope_offset <x> <y> <z> [r] nudge current weapon lens in hand space
 */
#include "vkvr_scope.h"
#include "vkvr_weapons.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ENG_ADD_COMMAND 17
#define ENG_CMD_ARGC 38
#define ENG_CMD_ARGV 39

struct scope_spec {
    const char *match;   /* lowercase substring of viewmodel or weapon name */
    float ox, oy, oz;    /* ocular lens center in hand-eye space (game units) */
    float radius;        /* lens radius (game units) */
    float reticle;       /* 0 = sniper mil-dot, 1 = crossbow, 2 = ACOG */
    float base_zoom;     /* standby optical magnification (unzoomed) */
    float full_zoom;     /* zoomed magnification when SetFOV is active */
};

/* Ordered from most-specific path to generic fallback. */
static struct scope_spec specs[] = {
    /* Opposing Force M40A1 Sniper Rifle (Lambda1VR gearbox/models/v_m40a1.mdl) */
    {"v_m40a1.mdl",              0.10f, 2.75f, -4.94f, 0.90f, 0.0f, 2.4f, 6.0f},
    {"weapon_sniperrifle",       0.10f, 2.75f, -4.94f, 0.90f, 0.0f, 2.4f, 6.0f},
    /* Half-Life 1 Classic 1998 SD Crossbow (used across all HL1/Sven variants) */
    {"hlclassic/v_crossbow.mdl", 0.00f, 1.68f,  1.72f, 0.90f, 1.0f, 2.0f, 4.5f},
    {"v_crossbow.mdl",           0.00f, 1.68f,  1.72f, 0.90f, 1.0f, 2.0f, 4.5f},
    {"v_hungercrossbow.mdl",     0.00f, 1.68f,  1.72f, 0.90f, 1.0f, 2.0f, 4.5f},
    {"v_xbow.mdl",               0.00f, 1.68f,  1.72f, 0.90f, 1.0f, 2.0f, 4.5f},
    {"weapon_crossbow",          0.00f, 1.68f,  1.72f, 0.90f, 1.0f, 2.0f, 4.5f},
    /* CS 1.6 Sniper Rifles & Scoped Rifles */
    {"v_awp.mdl",               -0.35f, 5.64f,  1.85f, 0.92f, 0.0f, 2.6f, 6.0f},
    {"v_scout.mdl",             -0.30f, 4.50f, -0.05f, 0.68f, 0.0f, 2.4f, 5.0f},
    {"v_g3sg1.mdl",              0.26f, 5.86f,  3.85f, 0.80f, 0.0f, 2.4f, 5.0f},
    {"v_sg550.mdl",             -2.38f, 4.88f,  2.65f, 0.90f, 0.0f, 2.4f, 5.0f},
    {"v_sg552.mdl",             -0.35f, 5.42f,  3.00f, 0.78f, 2.0f, 2.0f, 3.5f},
    {"v_aug.mdl",               -0.25f, 5.35f,  1.35f, 0.78f, 2.0f, 2.0f, 3.5f},
    /* They Hunger HK G36 */
    {"v_hkg36.mdl",             -0.04f, 2.06f,  1.72f, 0.80f, 2.0f, 2.0f, 3.5f},
};
#define NUM_SPECS ((int)(sizeof(specs) / sizeof(specs[0])))

static int enabled = -1;
static int cmds_added;
static float zoom_override; /* 0 = auto */
static int active_spec = -1;
static int scope_valid;
static vkx_scope_t cur_scope;
static float smooth_tan = 0.30f;
static float smooth_zoomed;

static void init_enabled(void)
{
    if (enabled < 0) {
        const char *e = getenv("VKVR_SCOPE");
        enabled = !(e && !strcmp(e, "0"));
    }
}

int scope_enabled(void)
{
    init_enabled();
    return enabled;
}

static int find_spec(const char *name)
{
    char low[128];
    int i;
    size_t k;

    if (!name || !name[0])
        return -1;
    for (k = 0; k + 1 < sizeof(low) && name[k]; k++)
        low[k] = (char)tolower((unsigned char)name[k]);
    low[k] = 0;
    for (i = 0; i < NUM_SPECS; i++)
        if (strstr(low, specs[i].match))
            return i;
    return -1;
}

static void cmd_scope(void)
{
    void *const *eng = weapons_engine();
    init_enabled();
    if (eng && ((int (*)(void))eng[ENG_CMD_ARGC])() > 1)
        enabled = atoi(((const char *(*)(int))eng[ENG_CMD_ARGV])(1)) != 0;
    else
        enabled = !enabled;
    fprintf(stderr, "vkvr: VR optical scope %s\n", enabled ? "on" : "off");
}

static void cmd_scope_zoom(void)
{
    void *const *eng = weapons_engine();
    if (eng && ((int (*)(void))eng[ENG_CMD_ARGC])() > 1)
        zoom_override = (float)atof(((const char *(*)(int))eng[ENG_CMD_ARGV])(1));
    if (zoom_override < 0.0f)
        zoom_override = 0.0f;
    if (zoom_override > 16.0f)
        zoom_override = 16.0f;
    fprintf(stderr, "vkvr: vr_scope_zoom = %.2f (0 = auto)\n", zoom_override);
}

static void cmd_scope_offset(void)
{
    void *const *eng = weapons_engine();
    int argc;
    if (!eng || active_spec < 0) {
        fprintf(stderr, "vkvr: hold a scoped weapon to adjust vr_scope_offset\n");
        return;
    }
    argc = ((int (*)(void))eng[ENG_CMD_ARGC])();
    if (argc >= 4) {
        specs[active_spec].ox = (float)atof(((const char *(*)(int))eng[ENG_CMD_ARGV])(1));
        specs[active_spec].oy = (float)atof(((const char *(*)(int))eng[ENG_CMD_ARGV])(2));
        specs[active_spec].oz = (float)atof(((const char *(*)(int))eng[ENG_CMD_ARGV])(3));
        if (argc >= 5)
            specs[active_spec].radius =
                (float)atof(((const char *(*)(int))eng[ENG_CMD_ARGV])(4));
    }
    fprintf(stderr, "vkvr: scope %s offset=(%.2f, %.2f, %.2f) radius=%.2f\n",
            specs[active_spec].match, specs[active_spec].ox, specs[active_spec].oy,
            specs[active_spec].oz, specs[active_spec].radius);
}

void scope_register(void)
{
    void *const *eng = weapons_engine();
    init_enabled();
    if (cmds_added || !eng || !eng[ENG_ADD_COMMAND])
        return;
    ((int (*)(const char *, void (*)(void)))eng[ENG_ADD_COMMAND])("vr_scope", cmd_scope);
    ((int (*)(const char *, void (*)(void)))eng[ENG_ADD_COMMAND])("vr_scope_zoom",
                                                                  cmd_scope_zoom);
    ((int (*)(const char *, void (*)(void)))eng[ENG_ADD_COMMAND])("vr_scope_offset",
                                                                  cmd_scope_offset);
    cmds_added = 1;
}

void scope_clear(void)
{
    scope_valid = 0;
}

void scope_update(const char *vm_name, const char *weap_name, int fov,
                  const float rp[3], const float m[3][3], float dt)
{
    int idx, r, c;
    const struct scope_spec *sp;
    float center[3], target_zoom, target_tan, target_zflag, alpha;

    init_enabled();
    if (!enabled) {
        scope_valid = 0;
        return;
    }
    idx = find_spec(vm_name);
    if (idx < 0)
        idx = find_spec(weap_name);
    if (idx < 0) {
        active_spec = -1;
        scope_valid = 0;
        return;
    }
    sp = &specs[idx];

    /* Compute lens disc center in head-eye space (game units) */
    for (r = 0; r < 3; r++)
        center[r] = rp[r] + m[r][0] * sp->ox + m[r][1] * sp->oy + m[r][2] * sp->oz;

    /* Skip rendering scope pass when weapon is behind the head */
    if (center[2] > -0.5f) {
        scope_valid = 0;
        return;
    }

    /* Target magnification: standby optic when unzoomed, full zoom when
     * SetFOV is active (fov < 70).  Dual-stage scopes (CS16 AWP/Scout:
     * fov 40 -> 15 -> 10) scale automatically with 90 / fov. */
    if (fov > 0 && fov < 70) {
        target_zflag = 1.0f;
        if (zoom_override > 0.5f) {
            target_zoom = zoom_override;
        } else if (fov <= 12) {
            target_zoom = sp->full_zoom * 1.45f; /* CS16 2nd zoom stage */
        } else if (fov >= 35) {
            target_zoom = sp->full_zoom * 0.72f; /* CS16 1st zoom stage */
        } else {
            target_zoom = sp->full_zoom;
        }
    } else {
        target_zflag = 0.0f;
        target_zoom = sp->base_zoom;
    }
    /* Reference 1x half-FOV tangent ~ 0.68 (~68 deg); divide by magnification */
    target_tan = 0.68f / target_zoom;
    if (target_tan < 0.035f)
        target_tan = 0.035f;
    if (target_tan > 0.55f)
        target_tan = 0.55f;

    if (idx != active_spec || !scope_valid) {
        smooth_tan = target_tan;
        smooth_zoomed = target_zflag;
        active_spec = idx;
    } else {
        alpha = dt > 0.0f ? fminf(1.0f, dt * 14.0f) : 1.0f;
        smooth_tan += (target_tan - smooth_tan) * alpha;
        smooth_zoomed += (target_zflag - smooth_zoomed) * alpha;
    }

    /* Scope camera transform: head eye space -> weapon aim space, anchored
     * at rp (the exact laser/aim ray origin) so center crosshair == exact
     * converged shot impact at every range.  Column-major [m^T | -m^T rp]. */
    memset(cur_scope.view, 0, sizeof(cur_scope.view));
    for (r = 0; r < 3; r++) {
        for (c = 0; c < 3; c++)
            cur_scope.view[c * 4 + r] = m[c][r];
        cur_scope.view[12 + r] = -(m[0][r] * rp[0] + m[1][r] * rp[1] + m[2][r] * rp[2]);
    }
    cur_scope.view[15] = 1.0f;
    cur_scope.tan_half = smooth_tan;
    memcpy(cur_scope.center, center, sizeof(center));
    for (r = 0; r < 3; r++) {
        cur_scope.right[r] = m[r][0];
        cur_scope.up[r] = m[r][1];
    }
    cur_scope.radius = sp->radius;
    cur_scope.reticle = sp->reticle;
    cur_scope.zoomed = smooth_zoomed;
    scope_valid = 1;
}

int scope_get(vkx_scope_t *out)
{
    if (!scope_valid || !scope_enabled())
        return 0;
    *out = cur_scope;
    return 1;
}
