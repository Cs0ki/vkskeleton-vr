/* Body gestures: see vkvr_gestures.h. */
#include "vkvr_gestures.h"

#include <math.h>
#include <string.h>

#define HYST_M 0.05f

int gest_crouch(int on, float dy, float drop)
{
    if (drop <= 0)
        return 0;
    return on ? dy < -(drop - HYST_M) : dy < -drop;
}

/* Half-Life player hulls (Sven Co-op uses the same): standing, the origin is
 * 36 units above the feet and the hull 72 tall; ducked 18 and 36.  While
 * ducking the view height goes from vh_stand to 12 - 18 (the origin is still
 * the standing one), then the hull switches: view height 12, origin 18 lower.
 * Unducking snaps back. */
#define STAND_HALF 36.0f
#define DUCK_HALF 18.0f
#define DUCK_VIEW 12.0f

float gest_eye(float vh)
{
    return vh + (vh == DUCK_VIEW ? DUCK_HALF : STAND_HALF);
}

int gest_reach(int on, const float head[3], const float hand[3], float reach)
{
    float dx = hand[0] - head[0], dz = hand[2] - head[2], r;

    if (reach <= 0)
        return 0;
    r = on ? reach - HYST_M : reach;
    return dx * dx + dz * dz > r * r;
}

int gest_at_head(const float head[3], const float hand[3])
{
    float dx = hand[0] - head[0], dy = hand[1] - head[1], dz = hand[2] - head[2];

    return dy > 0.03f && dy < 0.35f && dx * dx + dz * dz < 0.18f * 0.18f;
}

/* OpenXR LOCAL: -Z forward, +Y up, +X right; yaw left positive. */
void gest_dir_angles(const float d[3], float yaw0, float body_deg, float a[3])
{
    float yaw = atan2f(-d[0], -d[2]);
    float up = atan2f(d[1], sqrtf(d[0] * d[0] + d[2] * d[2]));

    a[0] = -up * (180.0f / (float)M_PI);
    a[1] = body_deg + (yaw - yaw0) * (180.0f / (float)M_PI);
    a[2] = 0.0f;
}

#define SWING_SAMPLE_S 0.02 /* poses come at the headset's rate */

int gest_swing_update(struct gest_swing *s, const float tip[3], double now, float trig)
{
    float d2 = 0, path = 0, net2 = 0;
    double dt;
    int i, k, first;

    if (trig <= 0) {
        s->have = 0;
        return 0;
    }
    if (!s->have || now < s->s[s->n - 1].t || now - s->s[s->n - 1].t > 0.25) {
        s->n = 1; /* (re)start: no speed yet */
        s->s[0].t = now;
        memcpy(s->s[0].p, tip, sizeof(s->s[0].p));
        s->have = 1;
        s->armed = 0;
        s->speed = 0;
        return 0;
    }
    dt = now - s->s[s->n - 1].t;
    if (dt < SWING_SAMPLE_S)
        return 0;
    for (i = 0; i < 3; i++)
        d2 += (tip[i] - s->s[s->n - 1].p[i]) * (tip[i] - s->s[s->n - 1].p[i]);
    s->speed = sqrtf(d2) / (float)dt;
    if (s->n == GEST_SWING_SAMPLES) { /* drop the oldest */
        memmove(s->s, s->s + 1, sizeof(s->s[0]) * (GEST_SWING_SAMPLES - 1));
        s->n--;
    }
    s->s[s->n].t = now;
    memcpy(s->s[s->n].p, tip, sizeof(s->s[0].p));
    s->n++;
    if (s->speed < trig * 0.4f)
        s->armed = 1;
    if (!s->armed || s->speed <= trig)
        return 0;
    /* the stroke: path and net travel over the window */
    for (first = s->n - 1; first > 0 && now - s->s[first - 1].t <= GEST_SWING_WINDOW_S + 1e-6;)
        first--;
    for (k = first + 1; k < s->n; k++) {
        float seg = 0;
        for (i = 0; i < 3; i++)
            seg += (s->s[k].p[i] - s->s[k - 1].p[i]) * (s->s[k].p[i] - s->s[k - 1].p[i]);
        path += sqrtf(seg);
    }
    for (i = 0; i < 3; i++)
        net2 += (s->s[s->n - 1].p[i] - s->s[first].p[i]) * (s->s[s->n - 1].p[i] - s->s[first].p[i]);
    if (path < GEST_SWING_PATH_M || net2 < GEST_SWING_NET_M * GEST_SWING_NET_M)
        return 0;
    s->armed = 0;
    s->until = now + GEST_SWING_HOLD_S;
    return 1;
}

int gest_swing_held(const struct gest_swing *s, double now)
{
    return s->have && now < s->until;
}
