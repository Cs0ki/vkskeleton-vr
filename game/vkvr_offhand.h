/* The off-hand model at the left controller (game side), see vkvr_offhand.c */
#pragma once

void *offhand_client_symbol(const char *name, void *real);
/* Each view: the hand's palm centre and axes (forward, left, up; world),
 * the entity angles for those axes, the model sequence (0 open, 1
 * pointing); org NULL hides it. */
void offhand_place(const float org[3], const float ax[3][3], const float ang[3], int seq);
