/*
 * Menus in VR: while the game shows its mouse cursor (main menu, the
 * in-game VGUI menus), the bridge reports where the right hand's laser meets
 * the HUD panel; this moves the game's mouse there and turns the triggers
 * into mouse buttons (right trigger: left click, left trigger: right click)
 * and the right stick up/down into the mouse wheel.  Through the game's own
 * SDL (looked up at run time), on the game thread.
 */
#pragma once
#include <stdint.h>

struct vkvr_shm;

/* Once per frame on the game thread.  Returns 1 while the cursor is up. */
int cursor_frame(struct vkvr_shm *s);

/* The triggers belong to the menu: from when the cursor comes up until they
 * are released after it goes away (no shot from the click on "Resume"). */
int cursor_owns_triggers(void);

/* The game window pixel for a panel position (0..1), rounded, clamped. */
void cursor_pixel(const float uv[2], int w, int h, int *x, int *y);
