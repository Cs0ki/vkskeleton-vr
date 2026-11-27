/* Weapon wheel support (game side), see vkvr_weapons.c */
#pragma once
#include <stdint.h>

struct vkvr_shm;

void *weapons_client_symbol(const char *name, void *real);
void *const *weapons_engine(void);          /* cl_enginefunc_t, or NULL */
void weapons_update(struct vkvr_shm *s);    /* game thread, each frame */
void weapons_reset_publish(void);           /* new bridge connection */
void weapons_select(uint32_t list, uint32_t index);
