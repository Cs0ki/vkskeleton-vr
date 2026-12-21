/*
 * Per-weapon grip (32-bit game side): where each viewmodel's grip sits in
 * the game's view, so it lands in your hand, and a small turn that lines
 * its barrel up with the laser.  Weapons differ a lot; without an entry a
 * weapon uses VKVR_VM_OFFSET (bridge setting, default 4,-6,-10).
 *
 * Kept in svencoop/vkvr_grips.cfg, one weapon per line:
 *     models/v_9mmar.mdl  4 -6 -10  0 0
 * right, up, back (game units, the game's eye space) and pitch up, yaw left
 * (degrees).  Console, for the weapon in your hand:
 *     vr_grip                         show its grip
 *     vr_grip x y z [pitch yaw]       set it (saved)
 *     vr_grip_adjust dx dy dz [dp dy] nudge it (saved), e.g. bound to keys
 *     vr_grip_reset                   back to the default
 *
 * The idea (a per-model calibration file) is from Team Beef's CSVR
 * (models/vr_weapons.cfg); this is a new implementation, not their code.
 */
#include "vkvr_grips.h"
#include "vkvr_weapons.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define GRIPS_FILE "svencoop/vkvr_grips.cfg"
#define MAX_GRIPS 256
#define ENG_ADD_COMMAND 17
#define ENG_CONSOLE_PRINT 30
#define ENG_CMD_ARGC 38
#define ENG_CMD_ARGV 39

static struct {
    char model[64];
    float v[5]; /* right, up, back, pitch, yaw */
} grip[MAX_GRIPS];
static int ngrip, loaded, registered;
static char cur_model[64];
static float cur_def[3];

__attribute__((format(printf, 1, 2))) static void say(const char *fmt, ...)
{
    void *const *eng = weapons_engine();
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fprintf(stderr, "vkvr: %s", buf);
    if (eng && eng[ENG_CONSOLE_PRINT])
        ((void (*)(const char *))eng[ENG_CONSOLE_PRINT])(buf);
}

static int find(const char *model)
{
    int i;
    for (i = 0; i < ngrip; i++)
        if (!strcasecmp(grip[i].model, model))
            return i;
    return -1;
}

/* Parse one line; 1 if it held a grip. */
int grips_parse_line(const char *line, char model[64], float v[5])
{
    int n;
    v[3] = v[4] = 0.0f;
    while (*line == ' ' || *line == '\t')
        line++;
    if (*line == '#' || *line == '/' || !*line)
        return 0;
    n = sscanf(line, "%63s %f %f %f %f %f", model, &v[0], &v[1], &v[2], &v[3], &v[4]);
    return n == 4 || n == 6;
}

static void grips_load(void)
{
    FILE *f = fopen(GRIPS_FILE, "r");
    char line[256];
    loaded = 1;
    ngrip = 0;
    if (!f)
        return;
    while (fgets(line, sizeof(line), f) && ngrip < MAX_GRIPS) {
        char model[64];
        float v[5];
        int i;
        if (!grips_parse_line(line, model, v))
            continue;
        i = find(model);
        if (i < 0)
            i = ngrip++;
        snprintf(grip[i].model, sizeof(grip[i].model), "%s", model);
        memcpy(grip[i].v, v, sizeof(v));
    }
    fclose(f);
    fprintf(stderr, "vkvr: %d weapon grip(s) from %s\n", ngrip, GRIPS_FILE);
}

static void save(void)
{
    FILE *f = fopen(GRIPS_FILE, "w");
    int i;
    if (!f) {
        say("cannot write %s\n", GRIPS_FILE);
        return;
    }
    fprintf(f, "# vkskeleton-vr weapon grips: model  right up back (units)  pitch yaw (degrees)\n"
               "# set in game with vr_grip / vr_grip_adjust (weapon in hand)\n");
    for (i = 0; i < ngrip; i++)
        fprintf(f, "%s %.1f %.1f %.1f %.1f %.1f\n", grip[i].model, grip[i].v[0],
                grip[i].v[1], grip[i].v[2], grip[i].v[3], grip[i].v[4]);
    fclose(f);
}

int grips_get(const char *model, const float def[3], float off[3], float ang[2])
{
    int i;
    if (!loaded)
        grips_load();
    if (model && *model)
        snprintf(cur_model, sizeof(cur_model), "%s", model);
    else
        cur_model[0] = 0;
    memcpy(cur_def, def, sizeof(cur_def));
    i = model ? find(model) : -1;
    if (i < 0) {
        memcpy(off, def, 3 * sizeof(float));
        ang[0] = ang[1] = 0.0f;
        return 0;
    }
    memcpy(off, grip[i].v, 3 * sizeof(float));
    ang[0] = grip[i].v[3];
    ang[1] = grip[i].v[4];
    return 1;
}

/* ---------------------------------------------------------- commands */

static int argc(void)
{
    void *const *eng = weapons_engine();
    return eng ? ((int (*)(void))eng[ENG_CMD_ARGC])() : 0;
}

static float argf(int i)
{
    void *const *eng = weapons_engine();
    return strtof(((const char *(*)(int))eng[ENG_CMD_ARGV])(i), NULL);
}

static int current(void)
{
    int i;
    if (!cur_model[0]) {
        say("no weapon in hand\n");
        return -1;
    }
    if ((i = find(cur_model)) >= 0)
        return i;
    if (ngrip == MAX_GRIPS) {
        say("too many grips in %s\n", GRIPS_FILE);
        return -1;
    }
    i = ngrip++;
    snprintf(grip[i].model, sizeof(grip[i].model), "%s", cur_model);
    memcpy(grip[i].v, cur_def, sizeof(cur_def));
    grip[i].v[3] = grip[i].v[4] = 0.0f;
    return i;
}

static void show(int i)
{
    if (i < 0)
        say("%s: default grip %.1f %.1f %.1f (VKVR_VM_OFFSET)\n", cur_model, cur_def[0],
            cur_def[1], cur_def[2]);
    else
        say("%s: grip %.1f %.1f %.1f, pitch %.1f yaw %.1f\n", grip[i].model, grip[i].v[0],
            grip[i].v[1], grip[i].v[2], grip[i].v[3], grip[i].v[4]);
}

static void cmd_grip(void)
{
    int n = argc(), i, k;
    if (n < 4) {
        if (cur_model[0])
            show(find(cur_model));
        else
            say("no weapon in hand\n");
        say("usage: vr_grip right up back [pitch yaw]\n");
        return;
    }
    if ((i = current()) < 0)
        return;
    for (k = 0; k < 5 && k + 1 < n; k++)
        grip[i].v[k] = argf(k + 1);
    save();
    show(i);
}

static void cmd_adjust(void)
{
    int n = argc(), i, k;
    if (n < 2) {
        say("usage: vr_grip_adjust dright dup dback [dpitch dyaw]\n");
        return;
    }
    if ((i = current()) < 0)
        return;
    for (k = 0; k < 5 && k + 1 < n; k++)
        grip[i].v[k] += argf(k + 1);
    save();
    show(i);
}

static void cmd_reset(void)
{
    int i = cur_model[0] ? find(cur_model) : -1;
    if (i >= 0) {
        grip[i] = grip[--ngrip];
        save();
    }
    if (cur_model[0])
        show(-1);
}

void grips_register(void)
{
    void *const *eng = weapons_engine();
    typedef int (*fn_add)(const char *, void (*)(void));
    if (registered || !eng || !eng[ENG_ADD_COMMAND] || !eng[ENG_CMD_ARGC] || !eng[ENG_CMD_ARGV])
        return;
    ((fn_add)eng[ENG_ADD_COMMAND])("vr_grip", cmd_grip);
    ((fn_add)eng[ENG_ADD_COMMAND])("vr_grip_adjust", cmd_adjust);
    ((fn_add)eng[ENG_ADD_COMMAND])("vr_grip_reset", cmd_reset);
    registered = 1;
}
