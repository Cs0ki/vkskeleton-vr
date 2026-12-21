/*
 * Controller buzz (32-bit game side): the game asks, the bridge plays it
 * (vkvr_shm.haptic, see ../common/vkvr_proto.h).
 *
 *  - shots: the client's weapon events (pfnHookEvent callbacks: the moment
 *    a gun fires on your screen, before the server hears of it) fired by
 *    the local player buzz the gun hand, the other hand too while it holds
 *    the gun with both hands; how hard depends on the event's name;
 *  - damage: the Damage message buzzes both hands, harder for more damage.
 *
 * The idea is from Team Beef's Lambda1VR / CSVR (Quest ports of Half-Life
 * and Counter-Strike); this is a new implementation, not their code.
 */
#include "../common/vkvr_proto.h"
#include "vkvr_haptics.h"
#include "vkvr_weapons.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static struct vkvr_shm *shm;
static int two_handed;

void haptics_attach(struct vkvr_shm *s) { shm = s; }
void haptics_two_handed(int on) { two_handed = on; }

void haptic(int hand, float amplitude, float seconds)
{
    struct vkvr_haptic *h;
    if (!shm || hand < 0 || hand > 1)
        return;
    h = &shm->haptic[hand];
    h->amplitude = amplitude;
    h->seconds = seconds;
    __atomic_add_fetch(&h->seq, 1, __ATOMIC_RELEASE);
}

/* ------------------------------------------------------------ events */

#define ENG_GET_LOCAL_PLAYER 51
#define EVARGS_ENTINDEX 4 /* event_args_t: flags, entindex, ... */
#define MAX_EVENTS 96

typedef void (*fn_event)(void *args);
static struct {
    fn_event real;
    float amplitude, seconds;
} ev[MAX_EVENTS];
static int nev;

/* How a weapon event feels, from its name ("events/shotgun1.sc"). */
static void event_feel(const char *name, float *amp, float *secs)
{
    static const struct { const char *word; float amp, secs; } k[] = {
        /* heavy */
        {"shotgun", 0.9f, 0.09f}, {"rpg", 1.0f, 0.12f}, {"gauss", 0.9f, 0.10f},
        {"357", 0.85f, 0.08f}, {"python", 0.85f, 0.08f}, {"eagle", 0.8f, 0.07f},
        {"sniper", 0.9f, 0.09f}, {"m40a1", 0.9f, 0.09f}, {"crossbow", 0.7f, 0.06f},
        {"displacer", 0.9f, 0.12f}, {"shock", 0.6f, 0.05f}, {"spore", 0.7f, 0.07f},
        {"m249", 0.55f, 0.04f}, {"saw", 0.55f, 0.04f},
        /* light, fast */
        {"mp5", 0.4f, 0.03f}, {"9mmar", 0.4f, 0.03f}, {"uzi", 0.35f, 0.025f},
        {"minigun", 0.45f, 0.03f}, {"egon", 0.25f, 0.03f}, {"hornet", 0.25f, 0.03f},
        {"m16", 0.45f, 0.035f}, {"glock", 0.5f, 0.04f}, {"9mmhandgun", 0.5f, 0.04f},
        /* swings */
        {"crowbar", 0.5f, 0.05f}, {"wrench", 0.55f, 0.06f}, {"knife", 0.4f, 0.04f},
    };
    char l[64];
    unsigned i;

    for (i = 0; i + 1 < sizeof(l) && name && name[i]; i++)
        l[i] = (char)tolower((unsigned char)name[i]);
    l[i] = 0;
    *amp = 0.5f;
    *secs = 0.04f;
    for (i = 0; i < sizeof(k) / sizeof(k[0]); i++)
        if (strstr(l, k[i].word)) {
            *amp = k[i].amp;
            *secs = k[i].secs;
            return;
        }
}

static void event_fired(int i, void *args)
{
    void *const *eng = weapons_engine();
    char *me;
    int idx, mine;

    if (args && eng && eng[ENG_GET_LOCAL_PLAYER] &&
        (me = ((void *(*)(void))eng[ENG_GET_LOCAL_PLAYER])())) {
        memcpy(&idx, (char *)args + EVARGS_ENTINDEX, 4);
        memcpy(&mine, me, 4); /* cl_entity_t.index */
        if (idx == mine) {
            haptic(1, ev[i].amplitude, ev[i].seconds);
            if (two_handed)
                haptic(0, ev[i].amplitude * 0.6f, ev[i].seconds);
        }
    }
    ev[i].real(args);
}

/* One small function per event slot: C has no closures.  Slots are named
 * 10..17, 20..27, ... 120..127 and map to 0..95. */
#define EV1(n) static void ev_##n(void *a) { event_fired(((n) / 10 - 1) * 8 + (n) % 10, a); }
#define EV8(n) EV1(n##0) EV1(n##1) EV1(n##2) EV1(n##3) EV1(n##4) EV1(n##5) EV1(n##6) EV1(n##7)
EV8(1) EV8(2) EV8(3) EV8(4) EV8(5) EV8(6) EV8(7) EV8(8) EV8(9) EV8(10) EV8(11) EV8(12)
#define EVP8(n) ev_##n##0, ev_##n##1, ev_##n##2, ev_##n##3, ev_##n##4, ev_##n##5, ev_##n##6, ev_##n##7
static const fn_event ev_fn[MAX_EVENTS] = {
    EVP8(1), EVP8(2), EVP8(3), EVP8(4), EVP8(5), EVP8(6),
    EVP8(7), EVP8(8), EVP8(9), EVP8(10), EVP8(11), EVP8(12),
};

void *haptics_wrap_event(const char *name, void *fn)
{
    int i;
    if (!fn)
        return fn;
    for (i = 0; i < nev; i++) /* the client hooks again after a restart */
        if (ev[i].real == (fn_event)fn)
            return (void *)ev_fn[i];
    if (nev == MAX_EVENTS)
        return fn; /* shortcut: events past the 96th get no buzz */
    ev[nev].real = (fn_event)fn;
    event_feel(name, &ev[nev].amplitude, &ev[nev].seconds);
    return (void *)ev_fn[nev++];
}

/* ------------------------------------------------------------ damage */

/* Damage message: armour taken, health taken (bytes), then damage bits and
 * where it came from (unused here). */
void haptics_damage(const unsigned char *b, int size)
{
    int amount;
    float a;
    if (size < 2)
        return;
    amount = b[0] + b[1];
    if (amount <= 0)
        return;
    a = 0.3f + amount / 40.0f;
    if (a > 1.0f)
        a = 1.0f;
    haptic(0, a, 0.06f + a * 0.12f);
    haptic(1, a, 0.06f + a * 0.12f);
}
