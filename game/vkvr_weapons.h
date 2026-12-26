/* Weapon wheel support (game side), see vkvr_weapons.c */
#pragma once
#include <stdint.h>

struct vkvr_shm;

void *weapons_client_symbol(const char *name, void *real);
void *const *weapons_engine(void);          /* cl_enginefunc_t, or NULL */
void weapons_update(struct vkvr_shm *s);    /* game thread, each frame */
void weapons_reset_publish(void);           /* new bridge connection */
void weapons_reset_map(void);               /* new map (HUD_VidInit) */
/* returns the weapon id for usercmd.weaponselect, 0 for none */
int weapons_select(uint32_t list, uint32_t index);
int weapons_current(void);                  /* weapon id in hand, 0 unknown */
const char *weapons_current_name(void);     /* weapon class name, or "" */
int weapons_fov(void);                      /* server SetFOV (90 = unzoomed) */
void weapons_set_vr_scope(int on);          /* suppress flat 2D zoom overlay */
int weapons_is_melee(int id);               /* crowbar, wrench, knife... */
int weapons_melee(void);                    /* owned melee weapon id, or 0 */
int weapons_select_id(int id);              /* switch to it: id, or 0 */

struct vkvr_icon;
/* game files (svencoop_addon, _downloads, svencoop, valve); malloc'd */
void *read_game_file(const char *rel, long *len);
/* sprite `entry` of sprites/<txtname>.txt into an icon */
int load_txt_sprite(const char *txtname, const char *entry, struct vkvr_icon *icon);
