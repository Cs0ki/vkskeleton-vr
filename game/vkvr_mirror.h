/* vrview's floating panels (game side), see vkvr_mirror.c */
#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>

struct vkvr_shm;
struct vkvr_mirror_quad;

/* the left eye the window shows: pose (LOCAL), tangents (left, right,
 * down, up), eye image size, the crop of it shown, the window size */
struct mirror_eye {
    float q[4], p[3], tan[4];
    float ew, eh, cx0, cy0, cw, ch, win_w, win_h;
};

void mirror_init(VkInstance instance, VkPhysicalDevice physdev, VkDevice device,
                 PFN_vkGetDeviceProcAddr gdpa, PFN_vkGetInstanceProcAddr gipa);
/* swap must be in TRANSFER_DST_OPTIMAL */
void mirror_draw(VkCommandBuffer cb, VkFence fence, struct vkvr_shm *s, VkImage swap,
                 const struct mirror_eye *e);
/* window rect (x0,y0,x1,y1) and source rect of a quad; 0 if not visible */
int mirror_project(const struct vkvr_mirror_quad *m, const struct mirror_eye *e,
                   int32_t dst[4], int32_t srect[4]);
