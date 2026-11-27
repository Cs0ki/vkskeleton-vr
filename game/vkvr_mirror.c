/* vrview's floating panels: the weapon wheel, wrist panels and the aim
 * info label, as the bridge showed them this frame (vkvr_shm mirror list),
 * copied onto the window image over the left eye's view.
 *
 * Each panel image lives here as a VkImage, uploaded through a host-visible
 * buffer when the game or the bridge changes it. A quad is projected with
 * the left eye's pose and field of view, and its image is blitted into the
 * bounding rectangle of its corners: no blending (see-through parts come
 * out dark) and no perspective; a preview, the headset shows them properly.
 */
#include "vkvr_mirror.h"
#include "../common/vkvr_proto.h"

#include <math.h>
#include <string.h>

enum { SRC_N = 5 }; /* VKVR_SRC_* 1..4 */

static VkDevice dev;
static PFN_vkCreateImage p_CreateImage;
static PFN_vkCreateBuffer p_CreateBuffer;
static PFN_vkGetImageMemoryRequirements p_GetImageMemoryRequirements;
static PFN_vkGetBufferMemoryRequirements p_GetBufferMemoryRequirements;
static PFN_vkAllocateMemory p_AllocateMemory;
static PFN_vkBindImageMemory p_BindImageMemory;
static PFN_vkBindBufferMemory p_BindBufferMemory;
static PFN_vkMapMemory p_MapMemory;
static PFN_vkCmdPipelineBarrier p_CmdPipelineBarrier;
static PFN_vkCmdCopyBufferToImage p_CmdCopyBufferToImage;
static PFN_vkCmdBlitImage p_CmdBlitImage;
static PFN_vkGetFenceStatus p_GetFenceStatus;
static VkPhysicalDeviceMemoryProperties memprops;

static struct {
    VkImage image;
    VkBuffer buf;
    uint8_t *px;            /* mapped staging buffer */
    uint32_t w, h;          /* image size */
    uint32_t seq;           /* source version uploaded */
    int ready;              /* uploaded at least once: TRANSFER_SRC layout */
    VkFence fence;          /* the frame that last uploaded it */
    int failed;
} src[SRC_N];

void mirror_init(VkInstance instance, VkPhysicalDevice physdev, VkDevice device,
                 PFN_vkGetDeviceProcAddr gdpa, PFN_vkGetInstanceProcAddr gipa)
{
    PFN_vkGetPhysicalDeviceMemoryProperties gmp;
    dev = device;
#define LOAD(name) p_##name = (PFN_vk##name)gdpa(device, "vk" #name)
    LOAD(CreateImage);
    LOAD(CreateBuffer);
    LOAD(GetImageMemoryRequirements);
    LOAD(GetBufferMemoryRequirements);
    LOAD(AllocateMemory);
    LOAD(BindImageMemory);
    LOAD(BindBufferMemory);
    LOAD(MapMemory);
    LOAD(CmdPipelineBarrier);
    LOAD(CmdCopyBufferToImage);
    LOAD(CmdBlitImage);
    LOAD(GetFenceStatus);
#undef LOAD
    gmp = gipa ? (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(
                     instance, "vkGetPhysicalDeviceMemoryProperties") : NULL;
    if (gmp)
        gmp(physdev, &memprops);
}

static int mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    uint32_t i;
    for (i = 0; i < memprops.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (memprops.memoryTypes[i].propertyFlags & want) == want)
            return (int)i;
    return -1;
}

/* the image and staging buffer of source k, w x h RGBA (once) */
static int create_src(int k, uint32_t w, uint32_t h)
{
    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkMemoryRequirements mr;
    VkDeviceMemory m;
    int t;

    if (src[k].image || src[k].failed)
        return src[k].image != VK_NULL_HANDLE;
    src[k].failed = 1;
    if (!p_CreateImage || !memprops.memoryTypeCount)
        return 0;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent.width = w;
    ici.extent.height = h;
    ici.extent.depth = 1;
    ici.mipLevels = ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (p_CreateImage(dev, &ici, NULL, &src[k].image) != VK_SUCCESS)
        return 0;
    p_GetImageMemoryRequirements(dev, src[k].image, &mr);
    if ((t = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) < 0)
        return 0;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = (uint32_t)t;
    if (p_AllocateMemory(dev, &mai, NULL, &m) != VK_SUCCESS ||
        p_BindImageMemory(dev, src[k].image, m, 0) != VK_SUCCESS)
        return 0;
    bci.size = (VkDeviceSize)w * h * 4;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (p_CreateBuffer(dev, &bci, NULL, &src[k].buf) != VK_SUCCESS)
        return 0;
    p_GetBufferMemoryRequirements(dev, src[k].buf, &mr);
    if ((t = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                             VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) < 0)
        return 0;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = (uint32_t)t;
    if (p_AllocateMemory(dev, &mai, NULL, &m) != VK_SUCCESS ||
        p_BindBufferMemory(dev, src[k].buf, m, 0) != VK_SUCCESS ||
        p_MapMemory(dev, m, 0, VK_WHOLE_SIZE, 0, (void **)&src[k].px) != VK_SUCCESS)
        return 0;
    src[k].w = w;
    src[k].h = h;
    src[k].failed = 0;
    return 1;
}

static void img_barrier(VkCommandBuffer cb, VkImage image, VkImageLayout from,
                        VkImageLayout to, VkAccessFlags sa, VkAccessFlags da)
{
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = from;
    b.newLayout = to;
    b.srcAccessMask = sa;
    b.dstAccessMask = da;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = b.subresourceRange.layerCount = 1;
    p_CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);
}

/* Upload source k when it changed (seqlocked copy into the staging buffer,
 * then buffer -> image in this frame's commands). */
static void update_src(VkCommandBuffer cb, VkFence fence, int k, volatile uint32_t *seqp,
                       const volatile uint32_t *wp, const volatile uint32_t *hp,
                       const uint8_t *pixels, uint32_t max_w, uint32_t max_h)
{
    VkBufferImageCopy c = {0};
    uint32_t seq = __atomic_load_n(seqp, __ATOMIC_ACQUIRE), w, h, s2;

    if (seq & 1 || (src[k].ready && seq == src[k].seq) || !create_src(k, max_w, max_h))
        return;
    if (src[k].fence && p_GetFenceStatus(dev, src[k].fence) != VK_SUCCESS)
        return; /* its last upload is still in flight: next frame */
    w = *wp;
    h = *hp;
    if (!w || !h || w > max_w || h > max_h)
        return;
    memcpy(src[k].px, pixels, (size_t)w * h * 4);
    s2 = __atomic_load_n(seqp, __ATOMIC_ACQUIRE);
    if (s2 != seq)
        return; /* changed while copying: next frame */
    img_barrier(cb, src[k].image,
                src[k].ready ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT);
    c.bufferRowLength = w;
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.layerCount = 1;
    c.imageExtent.width = w;
    c.imageExtent.height = h;
    c.imageExtent.depth = 1;
    p_CmdCopyBufferToImage(cb, src[k].buf, src[k].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           1, &c);
    img_barrier(cb, src[k].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);
    src[k].seq = seq;
    src[k].ready = 1;
    src[k].fence = fence;
}

int mirror_project(const struct vkvr_mirror_quad *m, const struct mirror_eye *e,
                   int32_t dst[4], int32_t srect[4])
{
    static const float cs[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {-0.5f, 0.5f}, {0.5f, 0.5f}};
    float qx = m->q[0], qy = m->q[1], qz = m->q[2], qw = m->q[3];
    float R[3][3], E[3][3], x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    float sx0 = (float)m->x, sy0 = (float)m->y, sx1 = (float)(m->x + m->w),
          sy1 = (float)(m->y + m->h);
    int i, r;

#define QMAT(M, x, y, z, w)                                                    \
    M[0][0] = 1 - 2 * (y * y + z * z), M[0][1] = 2 * (x * y - z * w),          \
    M[0][2] = 2 * (x * z + y * w), M[1][0] = 2 * (x * y + z * w),              \
    M[1][1] = 1 - 2 * (x * x + z * z), M[1][2] = 2 * (y * z - x * w),          \
    M[2][0] = 2 * (x * z - y * w), M[2][1] = 2 * (y * z + x * w),              \
    M[2][2] = 1 - 2 * (x * x + y * y)
    QMAT(R, qx, qy, qz, qw);
    QMAT(E, e->q[0], e->q[1], e->q[2], e->q[3]);
#undef QMAT
    for (i = 0; i < 4; i++) {
        float l[3] = {cs[i][0] * m->size_w, cs[i][1] * m->size_h, 0}, c[3], d[3], tx, ty, u, v;
        for (r = 0; r < 3; r++) /* corner in LOCAL, then relative to the eye */
            c[r] = R[r][0] * l[0] + R[r][1] * l[1] + m->p[r] - e->p[r];
        for (r = 0; r < 3; r++) /* into the eye's frame: E^T c */
            d[r] = E[0][r] * c[0] + E[1][r] * c[1] + E[2][r] * c[2];
        if (d[2] > -0.05f)
            return 0; /* behind or at the eye */
        tx = d[0] / -d[2];
        ty = d[1] / -d[2];
        u = (tx - e->tan[0]) / (e->tan[1] - e->tan[0]) * e->ew;  /* eye image pixel */
        v = (e->tan[3] - ty) / (e->tan[3] - e->tan[2]) * e->eh;  /* rows top-down */
        u = (u - e->cx0) * e->win_w / e->cw;                     /* window pixel */
        v = (v - e->cy0) * e->win_h / e->ch;
        x0 = fminf(x0, u), x1 = fmaxf(x1, u), y0 = fminf(y0, v), y1 = fmaxf(y1, v);
    }
    if (x1 - x0 < 1 || y1 - y0 < 1)
        return 0;
    /* clip to the window, taking the same share off the source */
    if (x0 < 0)
        sx0 += (sx1 - sx0) * (0 - x0) / (x1 - x0), x0 = 0;
    if (y0 < 0)
        sy0 += (sy1 - sy0) * (0 - y0) / (y1 - y0), y0 = 0;
    if (x1 > e->win_w)
        sx1 -= (sx1 - sx0) * (x1 - e->win_w) / (x1 - x0), x1 = e->win_w;
    if (y1 > e->win_h)
        sy1 -= (sy1 - sy0) * (y1 - e->win_h) / (y1 - y0), y1 = e->win_h;
    if (x1 - x0 < 1 || y1 - y0 < 1 || sx1 - sx0 < 1 || sy1 - sy0 < 1)
        return 0;
    dst[0] = (int32_t)x0, dst[1] = (int32_t)y0, dst[2] = (int32_t)x1, dst[3] = (int32_t)y1;
    srect[0] = (int32_t)sx0, srect[1] = (int32_t)sy0;
    srect[2] = (int32_t)sx1, srect[3] = (int32_t)sy1;
    return 1;
}

void mirror_draw(VkCommandBuffer cb, VkFence fence, struct vkvr_shm *s, VkImage swap,
                 const struct mirror_eye *e)
{
    struct vkvr_mirror_quad q[VKVR_MIRROR_MAX];
    uint32_t n, seq, i;

    if (!s || !dev)
        return;
    update_src(cb, fence, VKVR_SRC_ATLAS, &s->atlas_seq, &s->atlas_w, &s->atlas_h, s->atlas,
               VKVR_ATLAS_MAX_W, VKVR_ATLAS_MAX_H);
    update_src(cb, fence, VKVR_SRC_CHAT, &s->chat.seq, &s->chat.w, &s->chat.h, s->chat.rgba,
               VKVR_PANEL_W, VKVR_PANEL_H);
    update_src(cb, fence, VKVR_SRC_VITALS, &s->vitals.seq, &s->vitals.w, &s->vitals.h,
               s->vitals.rgba, VKVR_PANEL_W, VKVR_PANEL_H);
    update_src(cb, fence, VKVR_SRC_LABEL, &s->label.seq, &s->label.w, &s->label.h,
               s->label.rgba, VKVR_PANEL_W, VKVR_PANEL_H);
    do {
        seq = __atomic_load_n(&s->mirror_seq, __ATOMIC_ACQUIRE);
        n = s->mirror_count < VKVR_MIRROR_MAX ? s->mirror_count : VKVR_MIRROR_MAX;
        memcpy(q, s->mirror, sizeof(q[0]) * n);
    } while ((seq & 1) || seq != __atomic_load_n(&s->mirror_seq, __ATOMIC_ACQUIRE));
    /* after the eye's copy onto the window */
    img_barrier(cb, swap, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT);
    for (i = 0; i < n; i++) {
        VkImageBlit b = {0};
        int32_t d[4], r[4];
        if (q[i].src < 1 || q[i].src >= SRC_N || !src[q[i].src].ready ||
            !mirror_project(&q[i], e, d, r))
            continue;
        b.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b.srcSubresource.layerCount = 1;
        b.dstSubresource = b.srcSubresource;
        b.srcOffsets[0].x = r[0], b.srcOffsets[0].y = r[1];
        b.srcOffsets[1].x = r[2], b.srcOffsets[1].y = r[3];
        b.dstOffsets[0].x = d[0], b.dstOffsets[0].y = d[1];
        b.dstOffsets[1].x = d[2], b.dstOffsets[1].y = d[3];
        b.srcOffsets[1].z = b.dstOffsets[1].z = 1;
        p_CmdBlitImage(cb, src[q[i].src].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, swap,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    }
}
