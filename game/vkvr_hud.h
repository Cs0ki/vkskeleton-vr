/* Wrist HUD (game side), see vkvr_hud.c */
#pragma once

struct vkvr_shm;

void hud_set_health(int v);
void hud_set_armor(int v);
void hud_add_chat(const char *text, int len);
void hud_status_text(int line, const char *text, int len);
void hud_status_value(int index, int value);
void hud_player_score(int player, float score, float health, float armor);
void hud_set_target(int player);        /* player the laser is on, or 0 */
int hud_label_on(void);                  /* status text showing */
int hud_label_player(void);              /* player it names (entity index), or 0 */
void hud_update(struct vkvr_shm *s);     /* game thread, each frame */
void hud_reset_publish(void);            /* new bridge connection */
