/*
 * Body gestures, after Team Beef's Lambda1VR (the code is new): real
 * crouching ducks the player, reaching out with the left hand uses, holding
 * jump in the air ducks (crouch-jump), swinging a melee weapon hits.
 * Pure functions on poses; vkvr_game.c feeds them and acts on the results.
 */
#pragma once

/* Duck while the head is `drop` metres below standing (dy: head height
 * since the standing pose); stand up 5 cm above that.  drop <= 0: off. */
int gest_crouch(int on, float dy, float drop);

/* The game's eye above the player's feet (game units) for the view height
 * it uses now (ref_params viewheight z): ducking lowers it from 64 to 30,
 * on top of the head's own drop, so a real crouch would count twice.  The
 * camera instead stays where the head is, but under GEST_DUCK_CAP: the top
 * of the ducked hull (36), so it does not poke through vent ceilings. */
float gest_eye(float vh);
#define GEST_DUCK_CAP 34.0f

/* Left hand reached out more than `reach` m (horizontally) from the head:
 * use.  Lets go 5 cm closer in.  reach <= 0: off. */
int gest_reach(int on, const float head[3], const float hand[3], float reach);

/* Hand on top of the head, where a strap-on head lamp sits: 3 to 35 cm
 * above the eyes, within 18 cm of the head's axis.  The bridge keeps this
 * spot out of its backpack zone (vkvr_bridge.c lamp_spot, same numbers). */
int gest_at_head(const float head[3], const float hand[3]);

/* Game view angles (pitch down, yaw left, 0 roll) looking along OpenXR
 * LOCAL direction d; yaw0 / body_deg as in vkx_view. */
void gest_dir_angles(const float d[3], float yaw0, float body_deg, float a[3]);

/* Melee swing: the club's tip, sampled every frame (OpenXR LOCAL, m). */
#define GEST_SWING_SAMPLES 24
struct gest_swing {
    struct { double t; float p[3]; } s[GEST_SWING_SAMPLES]; /* newest at [n - 1] */
    int n;
    int have, armed;
    double until;               /* attack held until */
    float speed;                /* tip speed, m/s (last sample) */
};
#define GEST_SWING_HOLD_S 0.12  /* attack this long per swing */
#define GEST_CLUB_M 0.35f       /* hand to the tip of a crowbar */
#define GEST_SWING_WINDOW_S 0.3 /* a stroke is judged over this long */
#define GEST_SWING_PATH_M 0.35f /* ...the tip travelled at least this far */
#define GEST_SWING_NET_M 0.25f  /* ...and ended up this far from where it was */

/* Returns 1 when a swing starts: a real stroke, not a flick or a jiggle.
 * The tip is faster than `trig` m/s and, over the last GEST_SWING_WINDOW_S,
 * travelled GEST_SWING_PATH_M and got GEST_SWING_NET_M away from where it
 * was.  The next one needs it to slow down below 40% of `trig` first (the
 * wind-up).  trig <= 0: off. */
int gest_swing_update(struct gest_swing *s, const float tip[3], double now, float trig);
int gest_swing_held(const struct gest_swing *s, double now);
