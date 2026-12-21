/* Per-weapon grip offsets (game side), see vkvr_grips.c */
#pragma once

void grips_register(void);   /* console commands, once the engine is known */
/* The grip of `model` (viewmodel file name): off = right, up, back (game
 * units), ang = pitch up, yaw left (degrees).  def when it has none (0). */
int grips_get(const char *model, const float def[3], float off[3], float ang[2]);
int grips_parse_line(const char *line, char model[64], float v[5]); /* tests */
