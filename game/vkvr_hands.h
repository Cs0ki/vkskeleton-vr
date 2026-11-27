/* Hide the viewmodel's hands (game side), see vkvr_hands.c */
#pragma once

void *hands_client_symbol(const char *name, void *real);
void hands_update(void *model);        /* viewmodel's model_t, each frame */
int hands_texture(const char *name);
int hands_strip(char *hdr, long len, const char *tex, long tlen);
int studio_bounds(void *model, float mn[3], float mx[3]);
