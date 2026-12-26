/* VR Picture-in-Picture optical scope for sniper rifles and crossbows. */
#pragma once
#include "vkx.h"

void scope_register(void);
int scope_enabled(void);
void scope_clear(void);
void scope_update(const char *vm_name, const char *weap_name, int fov,
                  const float rp[3], const float m[3][3], float dt);
int scope_get(vkx_scope_t *out);
