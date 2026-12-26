/* Client-side VR viewmodel override (32-bit game side).
 * Replaces missing, error, GMR-medkit-swapped, or unported server viewmodels
 * with our ported 6DoF VR models in svencoop_addon/models/ while in VR mode. */
#pragma once

void vmoverride_reset(void);
void vmoverride_apply(void);
