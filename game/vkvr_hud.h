/* Wrist HUD (game side), see vkvr_hud.c */
#pragma once

struct vkvr_shm;

void hud_set_health(int v);
void hud_set_armor(int v);
void hud_add_chat(const char *text, int len);
void hud_update(struct vkvr_shm *s);     /* game thread, each frame */
void hud_reset_publish(void);            /* new bridge connection */
