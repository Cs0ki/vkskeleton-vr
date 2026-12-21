/* Controller buzz (game side), see vkvr_haptics.c */
#pragma once

struct vkvr_shm;

void haptics_attach(struct vkvr_shm *s);          /* each frame, or NULL */
void haptics_two_handed(int on);                  /* buzz the left hand too */
void haptic(int hand, float amplitude, float seconds); /* 0 left, 1 right */
void *haptics_wrap_event(const char *name, void *fn);   /* pfnHookEvent */
void haptics_damage(const unsigned char *b, int size);  /* Damage message */
