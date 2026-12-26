/*
 * vkvr game module (32-bit) — linked with the vkskeleton renderer into
 * vkskeleton-vr.so.  Implements the renderer's vkx hooks (vkskeleton/src/vkx.h):
 *
 *  - view (game thread): the headset pose drives the camera: orientation
 *    (yaw relative to the first pose, added to the mouse-driven body yaw)
 *    and position (movement since the first pose, in the body's frame);
 *  - eyes (game thread): the renderer replays each frame once per eye, side
 *    by side, with the headset's per-eye frustum and eye offset;
 *  - HUD: 2D draws go to a separate image the bridge shows as a panel;
 *  - frame end (render side): connect to vkvr-bridge, import its shared frame
 *    images, copy the eyes and HUD into a free one and publish it once its
 *    fence has signalled;
 *  - create move (game thread): controller sticks/buttons -> usercmd, aim
 *    with the right controller; right stick turns (snap 45°, or smooth);
 *  - viewmodel: the first-person weapon is drawn at the right controller;
 *  - weapon wheel: the owned weapons and their HUD icons (vkvr_weapons.c)
 *    go to the bridge, which draws the wheel; picks come back here;
 *  - two-handed aim: left grip with the left hand near the gun steadies
 *    the aim along the line between the hands; on top of the head it is
 *    the flashlight (a head lamp); the backpack (the bridge's) opens Sven
 *    Co-op's inventory; right
 *    grip at the right hip: the crowbar while held;
 *  - per-weapon grips (vkvr_grips.c), controller buzz (vkvr_haptics.c), a
 *    hand model on the left controller (vkvr_offhand.c), body gestures
 *    (vkvr_gestures.c), menus pointed at (vkvr_cursor.c).
 * Two-handed aim, the backpack, buzz, gestures and per-weapon grips follow
 * Team Beef's Lambda1VR and CSVR; the code here is new, not theirs.
 *
 * Milestone 5.  Protocol: ../common/vkvr_proto.h
 */
#define _GNU_SOURCE
#include "vkx.h"
#include "../common/vkvr_proto.h"
#include "../common/vkvr_os.h"
#include "vkvr_weapons.h"
#include "vkvr_hud.h"
#include "vkvr_hands.h"
#include "vkvr_mirror.h"
#include "vkvr_haptics.h"
#include "vkvr_grips.h"
#include "vkvr_offhand.h"
#include "vkvr_gestures.h"
#include "vkvr_cursor.h"
#include "vkvr_scope.h"
#include "vkvr_vmoverride.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static VkPhysicalDevice g_physdev;
static VkDevice g_device;
static uint32_t g_family;
static PFN_vkCreateImage p_CreateImage;
static PFN_vkDestroyImage p_DestroyImage;
static PFN_vkAllocateMemory p_AllocateMemory;
static PFN_vkFreeMemory p_FreeMemory;
static PFN_vkBindImageMemory p_BindImageMemory;
static PFN_vkCmdPipelineBarrier p_CmdPipelineBarrier;
static PFN_vkCmdBlitImage p_CmdBlitImage;
static PFN_vkGetFenceStatus p_GetFenceStatus;
static PFN_vkGetPhysicalDeviceProperties2 p_GetPhysicalDeviceProperties2;

/* connection (render side): the bridge socket */
static int sock_fd = -1;
static struct vkvr_shm *shm;
static uint32_t img_w, img_h, eye_w, eye_h, hud_w, hud_h;
static VkImage img[VKVR_IMAGES];
static VkDeviceMemory mem[VKVR_IMAGES];
static double next_attempt;
static unsigned frame_no, retire_at; /* imported images are freed late */
static int retiring;

/* frame waiting for its fence before being published */
static uint32_t pend_idx = VKVR_NONE;
static VkFence pend_fence;
static float pend_q[4], pend_p[3], pend_eq[2][4], pend_ep[2][3], pend_tan[2][4];
static uint32_t pend_hud;

/* poses the current game frame was rendered with (game thread) */
static volatile int frame_pose_valid;
static int view_pose_fresh;
static float frame_q[4], frame_p[3];
static float frame_eq[2][4], frame_ep[2][3], frame_tan[2][4];
static int yaw0_set;
static float yaw0, pos0[3];

/* room scale: head offset (body frame: forward, right; game units) the
 * player has already walked, and what is left for create_move to walk */
static float room_done[2], room_left[2], room_prev[2];
static int room_prev_valid;
#define ROOM_CATCHUP_S 0.12f   /* walk the offset back within ~this time */
#define ROOM_MAX_SPEED 250.0f
#define ROOM_DEADZONE 2.0f     /* units: ignore smaller offsets (jitter) */

/* laser pointer: right hand ray in the head's eye space (game units) */
static int laser_valid;
static float laser_from[3], laser_dir[3];

/* controls (game thread) */
static float ctl_move[2];
static uint32_t ctl_buttons;
static float turn_yaw;            /* stick turning, degrees, added to body */
static int turn_latched;
static int vr_angles_valid;
static float vr_angles[3];        /* aim angles: right hand, else head */
static int vm_valid;
static float vm_mat[16];          /* viewmodel: head eye space -> hand */
static int two_hand;              /* left grip on the gun: aim with both hands */
static int flash_req;             /* left grip on top of the head: flashlight */
static int melee_on, melee_back;  /* crowbar drawn from the hip; weapon to go back to (0: lastinv) */
static uint32_t view_prev_buttons;
#define TWO_HAND_GRAB_M 0.35f     /* left hand this close to the right: grip */
#define TWO_HAND_MIN_M 0.10f      /* closer than this the line is too short */
/* body gestures (vkvr_gestures.c), for create_move */
static int crouch_on;             /* head low enough: duck */
static int duck_follow;           /* camera follows the head through the duck */
static float duck_stand = 64.0f;  /* the game's standing eye above the feet */
static float duck_cap;            /* eased: keeps the camera under the hull */
static int in_air;                /* not on the ground, not swimming */
static int use_on;                /* left hand reached out: use */
static float use_angles[3];       /* ... towards the left hand */
static struct gest_swing swing;
static int swing_on;              /* melee swing: attack, towards the club */
static float swing_angles[3];
static int menu_up;               /* the game shows its cursor (vkvr_cursor.c) */

static int select_init;
static uint32_t select_seen;
static int select_id; /* weapon picked on the wheel, for the next usercmd */
/* The game fires its predicted shots (holes, tracers) along its own view
 * angles. From each usercmd until the next view they hold the aim; the
 * player's own angles are put back before the view is built. */
#define ENG_GET_VIEWANGLES 34
#define ENG_SET_VIEWANGLES 35
typedef void (*fn_angles)(float *);
static float own_angles[3];
static int aim_lent;
/* The body's facing in VR: taken from the game once, then only the stick
 * turns it. Nothing the game does to its angles (shake, concussion, recoil,
 * server-forced angles, teleports) turns the world around you. */
static float body_yaw;
static int body_ok;
static void return_angles(float *p);

/* game units per metre (GoldSrc: about one unit per inch) */
#define UNITS_PER_M 39.37f

static void vlog(const char *msg) { fprintf(stderr, "vkvr: %s\n", msg); }

#define EXT_MEMORY_HANDLE_TYPE VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT

const char *const *vkx_device_extensions(void)
{
    static const char *exts[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, NULL};
    return exts;
}


void vkx_on_device(VkInstance instance, VkPhysicalDevice physdev,
                   VkDevice device, VkQueue queue, uint32_t queue_family,
                   PFN_vkGetDeviceProcAddr gdpa)
{
    void *lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_NOLOAD);
    PFN_vkGetInstanceProcAddr gipa =
        lib ? (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr") : NULL;

    (void)queue;
    g_physdev = physdev;
    g_device = device;
    g_family = queue_family;
#define LOAD(name) p_##name = (PFN_vk##name)gdpa(device, "vk" #name)
    LOAD(CreateImage);
    LOAD(DestroyImage);
    LOAD(AllocateMemory);
    LOAD(FreeMemory);
    LOAD(BindImageMemory);
    LOAD(CmdPipelineBarrier);
    LOAD(CmdBlitImage);
    LOAD(GetFenceStatus);
#undef LOAD
    mirror_init(instance, physdev, device, gdpa, gipa);
    if (gipa)
        p_GetPhysicalDeviceProperties2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(
            instance, "vkGetPhysicalDeviceProperties2");
    vlog("module loaded; waiting for vkvr-bridge");
}

static double now_s(void) { return vkvr_now_s(); }

static void free_images(void)
{
    uint32_t i;
    for (i = 0; i < VKVR_IMAGES; i++) {
        if (img[i])
            p_DestroyImage(g_device, img[i], NULL);
        if (mem[i])
            p_FreeMemory(g_device, mem[i], NULL);
        img[i] = VK_NULL_HANDLE;
        mem[i] = VK_NULL_HANDLE;
    }
}

/* Stop using the bridge; GPU resources are freed a few frames later, after
 * any frame still in flight that references them. */
static void disconnect(const char *why)
{
    if (sock_fd >= 0)
        close(sock_fd);
    sock_fd = -1;
    if (shm)
        munmap(shm, sizeof(*shm));
    shm = NULL;
    pend_idx = VKVR_NONE;
    frame_pose_valid = 0;
    view_pose_fresh = 0;
    return_angles(NULL);
    body_ok = 0;
    yaw0_set = 0;
    vr_angles_valid = 0;
    room_prev_valid = 0;
    room_left[0] = room_left[1] = 0.0f;
    laser_valid = 0;
    vm_valid = 0;
    select_init = 0;
    two_hand = 0;
    melee_on = 0;
    crouch_on = duck_follow = use_on = swing_on = in_air = 0;
    duck_cap = 0.0f;
    swing.have = 0;
    haptics_two_handed(0);
    haptics_attach(NULL);
    offhand_place(NULL, NULL, NULL, 0);
    scope_clear();
    vmoverride_reset();
    weapons_set_vr_scope(0);
    retiring = 1;
    retire_at = frame_no + 4; /* > FRAMES_IN_FLIGHT */
    next_attempt = now_s() + 2.0;
    vlog(why);
}

/* A shared-memory handle received from the bridge: an fd. */
typedef int native_t;
static void native_close(native_t h) { if (h >= 0) close(h); }

/* Import one frame image's memory: a successful import takes the fd. */
static int import_image(uint32_t i, native_t h, const struct vkvr_setup *su)
{
    VkExternalMemoryImageCreateInfo emi = {
        VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkImportMemoryFdInfoKHR imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
    VkMemoryDedicatedAllocateInfo dai = {
        VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkResult r;

    emi.handleTypes = EXT_MEMORY_HANDLE_TYPE;
    ici.pNext = &emi;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = (VkFormat)su->format;
    ici.extent.width = su->width;
    ici.extent.height = su->height;
    ici.extent.depth = 1;
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (p_CreateImage(g_device, &ici, NULL, &img[i]) != VK_SUCCESS) {
        native_close(h);
        return 0;
    }
    imp.handleType = EXT_MEMORY_HANDLE_TYPE;
    imp.fd = h;
    dai.image = img[i];
    imp.pNext = &dai;
    mai.pNext = &imp;
    /* same GPU and driver (UUID checked): the exporter's memory type index
     * is valid here too */
    mai.allocationSize = su->mem_size[i];
    mai.memoryTypeIndex = su->mem_type_index[i];
    r = p_AllocateMemory(g_device, &mai, NULL, &mem[i]);
    if (r != VK_SUCCESS)
        native_close(h); /* ownership only moves on success */
    if (r != VK_SUCCESS) {
        fprintf(stderr, "vkvr: importing frame image %u failed (%d)\n", i, (int)r);
        return 0;
    }
    return p_BindImageMemory(g_device, img[i], mem[i], 0) == VK_SUCCESS;
}


static void try_connect(VkExtent2D extent)
{
    struct vkvr_hello hello = {VKVR_MAGIC, VKVR_VERSION, extent.width, extent.height, 0};
    struct vkvr_setup su;
    native_t h[1 + VKVR_IMAGES];
    VkPhysicalDeviceIDProperties idp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 pp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    uint32_t i;
    int ok = 1;

    next_attempt = now_s() + 2.0;
    {
        struct sockaddr_un addr;
        socklen_t addr_len = vkvr_socket_addr(&addr);
        char cbuf[CMSG_SPACE(sizeof(h))];
        struct iovec iov = {&su, sizeof(su)};
        struct msghdr msg = {0};
        struct cmsghdr *cm;
        struct timeval tv = {3, 0};
        uint32_t nfds;

        hello.pid = (uint32_t)getpid();
        sock_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (sock_fd < 0)
            return;
        if (connect(sock_fd, (struct sockaddr *)&addr, addr_len) < 0) {
            close(sock_fd); /* bridge not running: retry later, silently */
            sock_fd = -1;
            return;
        }
        setsockopt(sock_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        if (send(sock_fd, &hello, sizeof(hello), MSG_NOSIGNAL) != (ssize_t)sizeof(hello)) {
            disconnect("bridge handshake failed (send)");
            return;
        }
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof(cbuf);
        if (recvmsg(sock_fd, &msg, MSG_WAITALL | MSG_CMSG_CLOEXEC) != (ssize_t)sizeof(su)) {
            disconnect("bridge handshake failed (recv)");
            return;
        }
        cm = CMSG_FIRSTHDR(&msg);
        nfds = cm && cm->cmsg_type == SCM_RIGHTS
                   ? (uint32_t)((cm->cmsg_len - CMSG_LEN(0)) / sizeof(int)) : 0;
        if (nfds != 1 + VKVR_IMAGES) {
            disconnect("bridge sent no image handles");
            return;
        }
        memcpy(h, CMSG_DATA(cm), sizeof(h));
    }
    if (su.magic != VKVR_MAGIC || su.version != VKVR_VERSION ||
        su.image_count != VKVR_IMAGES || su.width > 8192 || su.height > 8192 ||
        !su.eye_w || !su.eye_h || su.hud_w != extent.width ||
        su.hud_h != extent.height || 2 * su.eye_w > su.width ||
        su.hud_w > su.width || su.eye_h + su.hud_h > su.height)
        ok = 0;
    if (ok && p_GetPhysicalDeviceProperties2) {
        pp.pNext = &idp;
        p_GetPhysicalDeviceProperties2(g_physdev, &pp);
        if (memcmp(idp.deviceUUID, su.device_uuid, 16))
            ok = 0; /* different GPU: images cannot be shared */
    }
    if (ok) {
        shm = mmap(NULL, sizeof(*shm), PROT_READ | PROT_WRITE, MAP_SHARED, h[0], 0);
        if (shm == MAP_FAILED || shm->magic != VKVR_MAGIC)
            shm = NULL, ok = 0;
    }
    native_close(h[0]); /* the mapping stays valid */
    for (i = 0; i < VKVR_IMAGES; i++) {
        if (ok)
            ok = import_image(i, h[1 + i], &su);
        else
            native_close(h[1 + i]);
    }
    if (!ok) {
        free_images();
        disconnect("bridge setup rejected (version/GPU mismatch: rebuild both)");
        retiring = 0; /* nothing was used by any frame yet */
        return;
    }
    img_w = su.width;
    img_h = su.height;
    eye_w = su.eye_w;
    eye_h = su.eye_h;
    hud_w = su.hud_w;
    hud_h = su.hud_h;
    weapons_reset_publish();
    hud_reset_publish();
    fprintf(stderr, "vkvr: connected to vkvr-bridge, eyes %ux%u, HUD %ux%u\n",
            2 * eye_w, eye_h, hud_w, hud_h);
}

static void barrier(VkCommandBuffer cb, VkImage image, VkImageLayout from,
                    VkImageLayout to, uint32_t src_family, uint32_t dst_family,
                    VkAccessFlags sa, VkAccessFlags da, VkPipelineStageFlags ss,
                    VkPipelineStageFlags ds)
{
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = from;
    b.newLayout = to;
    b.srcAccessMask = sa;
    b.dstAccessMask = da;
    b.srcQueueFamilyIndex = src_family;
    b.dstQueueFamilyIndex = dst_family;
    b.image = image;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    p_CmdPipelineBarrier(cb, ss, ds, 0, 0, NULL, 0, NULL, 1, &b);
}

static void publish_pending(void)
{
    if (pend_idx == VKVR_NONE || !shm ||
        p_GetFenceStatus(g_device, pend_fence) != VK_SUCCESS)
        return; /* GPU not done yet; the next frame checks again */
    __atomic_add_fetch(&shm->frame_seq, 1, __ATOMIC_ACQ_REL);
    memcpy(shm->frame_q, pend_q, sizeof(pend_q));
    memcpy(shm->frame_p, pend_p, sizeof(pend_p));
    memcpy(shm->frame_eye_q, pend_eq, sizeof(pend_eq));
    memcpy(shm->frame_eye_p, pend_ep, sizeof(pend_ep));
    memcpy(shm->frame_eye_tan, pend_tan, sizeof(pend_tan));
    shm->frame_has_hud = pend_hud;
    shm->frame_count++;
    __atomic_store_n(&shm->latest, pend_idx, __ATOMIC_RELEASE);
    __atomic_add_fetch(&shm->frame_seq, 1, __ATOMIC_ACQ_REL);
    pend_idx = VKVR_NONE;
}

/* vrview: the desktop window shows what the headset sees (left eye) */
#define ENG_ADD_COMMAND 17
#define ENG_CMD_ARGC 38
#define ENG_CMD_ARGV 39
static int vrview_on, vrview_added;

static void vrview_cmd(void)
{
    void *const *eng = weapons_engine();
    if (eng && ((int (*)(void))eng[ENG_CMD_ARGC])() > 1)
        vrview_on = atoi(((const char *(*)(int))eng[ENG_CMD_ARGV])(1)) != 0;
    else
        vrview_on = !vrview_on;
    fprintf(stderr, "vkvr: vrview %s\n", vrview_on ? "on: the window shows the headset view"
                                                   : "off");
}

static void vrview_register(void)
{
    void *const *eng = weapons_engine();
    if (vrview_added || !eng || !eng[ENG_ADD_COMMAND])
        return;
    ((int (*)(const char *, void (*)(void)))eng[ENG_ADD_COMMAND])("vrview", vrview_cmd);
    vrview_added = 1;
}

/* The left eye over the window image (PRESENT_SRC after the frame's
 * render pass), cropped from its middle to the window's shape. */
static void vrview_blit(VkCommandBuffer cb, VkFence fence, VkImage swap_image,
                        VkExtent2D extent, VkImage eye_image, VkExtent2D eye_target)
{
    struct mirror_eye me;
    VkImageBlit b = {0};
    float ew = eye_target.width / 2.0f, eh = (float)eye_target.height;
    float a = (float)extent.width / (float)extent.height, cw = ew, ch = eh;

    if (ew / eh > a)
        cw = eh * a;
    else
        ch = ew / a;
    barrier(cb, eye_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT);
    barrier(cb, swap_image, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT);
    b.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.srcSubresource.layerCount = 1;
    b.dstSubresource = b.srcSubresource;
    b.srcOffsets[0].x = (int32_t)((ew - cw) / 2);
    b.srcOffsets[0].y = (int32_t)((eh - ch) / 2);
    b.srcOffsets[1].x = (int32_t)((ew + cw) / 2);
    b.srcOffsets[1].y = (int32_t)((eh + ch) / 2);
    b.dstOffsets[1].x = (int32_t)extent.width;
    b.dstOffsets[1].y = (int32_t)extent.height;
    b.srcOffsets[1].z = b.dstOffsets[1].z = 1;
    p_CmdBlitImage(cb, eye_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, swap_image,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    /* the wheel, wrist panels and label the headset shows, from this eye */
    memcpy(me.q, frame_eq[0], sizeof(me.q));
    memcpy(me.p, frame_ep[0], sizeof(me.p));
    memcpy(me.tan, frame_tan[0], sizeof(me.tan));
    me.ew = ew, me.eh = eh;
    me.cx0 = (ew - cw) / 2, me.cy0 = (eh - ch) / 2, me.cw = cw, me.ch = ch;
    me.win_w = (float)extent.width, me.win_h = (float)extent.height;
    mirror_draw(cb, fence, shm, swap_image, &me);
    barrier(cb, swap_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
}

void vkx_frame_end(VkCommandBuffer cb, VkImage swap_image, VkFormat format,
                   VkExtent2D extent, VkFence fence, const float proj_tan[4],
                   VkImage eye_image, VkExtent2D eye_target,
                   VkImage hud_image)
{
    uint32_t latest, in_use, k, idx = VKVR_NONE;
    VkImageBlit blit = {0};

    (void)format;
    (void)proj_tan;
    frame_no++;
    if (vrview_on && eye_image && swap_image)
        vrview_blit(cb, fence, swap_image, extent, eye_image, eye_target);
    if (retiring && frame_no >= retire_at) {
        free_images();
        retiring = 0;
    }
    if (!shm) {
        if (!retiring && now_s() >= next_attempt && p_GetFenceStatus)
            try_connect(extent);
        if (!shm)
            return;
    }
    {
        char c;
        ssize_t n = recv(sock_fd, &c, 1, MSG_DONTWAIT);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            disconnect("bridge closed the connection");
            return;
        }
    }
    if (extent.width != hud_w || extent.height != hud_h) {
        disconnect("window resized; reconnecting to the bridge");
        return;
    }
    publish_pending();
    if (!eye_image || pend_idx != VKVR_NONE)
        return; /* no eyes this frame, or previous copy still in flight */

    latest = __atomic_load_n(&shm->latest, __ATOMIC_ACQUIRE);
    in_use = __atomic_load_n(&shm->in_use, __ATOMIC_ACQUIRE);
    for (k = 0; k < VKVR_IMAGES; k++)
        if (k != latest && k != in_use) {
            idx = k;
            break;
        }
    if (idx == VKVR_NONE)
        return;

    /* eye_image: TRANSFER_SRC_OPTIMAL, just written by the eye passes */
    barrier(cb, eye_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT);
    barrier(cb, img[idx], VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    blit.srcSubresource.layerCount = 1;
    blit.dstSubresource = blit.srcSubresource;
    blit.srcOffsets[1].x = (int32_t)eye_target.width;
    blit.srcOffsets[1].y = (int32_t)eye_target.height;
    blit.dstOffsets[1].x = (int32_t)(2 * eye_w);
    blit.dstOffsets[1].y = (int32_t)eye_h;
    blit.srcOffsets[1].z = blit.dstOffsets[1].z = 1;
    /* blit, not copy: converts the renderer's BGRA to the shared RGBA (and
     * scales for the frame after a bridge reconnect changed the size) */
    p_CmdBlitImage(cb, eye_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img[idx],
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                   VK_FILTER_LINEAR);
    if (hud_image) { /* window-sized, below the eyes */
        barrier(cb, hud_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
                VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
        blit.srcOffsets[1].x = blit.dstOffsets[1].x = (int32_t)hud_w;
        blit.srcOffsets[1].y = (int32_t)hud_h;
        blit.dstOffsets[0].y = (int32_t)eye_h;
        blit.dstOffsets[1].y = (int32_t)(eye_h + hud_h);
        p_CmdBlitImage(cb, hud_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       img[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                       VK_FILTER_NEAREST);
    }
    /* hand the image to the bridge (another process = external queue) */
    barrier(cb, img[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_GENERAL, g_family, VK_QUEUE_FAMILY_EXTERNAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);

    /* shortcut: with VKSKELETON_RENDER_THREAD=1 the pose may be one game
     * frame newer than the image; snapshot it per frame if that shows. */
    pend_idx = idx;
    pend_fence = fence;
    memcpy(pend_q, frame_q, sizeof(pend_q));
    memcpy(pend_p, frame_p, sizeof(pend_p));
    memcpy(pend_eq, frame_eq, sizeof(pend_eq));
    memcpy(pend_ep, frame_ep, sizeof(pend_ep));
    memcpy(pend_tan, frame_tan, sizeof(pend_tan));
    pend_hud = hud_image != VK_NULL_HANDLE;
}

int vkx_hud(void) { return shm != NULL; }

/* Eye views for the renderer: eye i's frustum and the transform from the
 * game's (head) eye space into eye i's, i.e. the inverse of the eye's pose
 * relative to the head, with the offset in game units. */
int vkx_eyes(VkExtent2D *eye_extent, vkx_eye_t eyes[2])
{
    int e, r, c;

    menu_up = cursor_frame(shm); /* game thread, every frame, menus too */
    if (!shm || !eye_w)
        return 0;
    /* Main menu (no map loaded): V_CalcRefdef/vkx_view does not run, so read
     * the bridge's current pose directly here so the HUD/menu panel renders. */
    if (!view_pose_fresh && shm->pose_valid) {
        uint32_t seq;
        do {
            seq = __atomic_load_n(&shm->pose_seq, __ATOMIC_ACQUIRE);
            memcpy(frame_q, shm->pose_q, sizeof(frame_q));
            memcpy(frame_p, shm->pose_p, sizeof(frame_p));
            memcpy(frame_eq, shm->eye_q, sizeof(frame_eq));
            memcpy(frame_ep, shm->eye_p, sizeof(frame_ep));
            memcpy(frame_tan, shm->eye_tan, sizeof(frame_tan));
        } while ((seq & 1) || seq != __atomic_load_n(&shm->pose_seq, __ATOMIC_ACQUIRE));
        frame_pose_valid = 1;
    }
    view_pose_fresh = 0;
    if (!frame_pose_valid)
        return 0;
    eye_extent->width = eye_w;
    eye_extent->height = eye_h;
    for (e = 0; e < 2; e++) {
        const float *q = frame_eq[e], *t = frame_ep[e];
        float x = q[0], y = q[1], z = q[2], w = q[3], m[3][3];
        float *o = eyes[e].eye;

        /* rotation matrix of q, row-major m[row][col] */
        m[0][0] = 1 - 2 * (y * y + z * z); m[0][1] = 2 * (x * y - w * z); m[0][2] = 2 * (x * z + w * y);
        m[1][0] = 2 * (x * y + w * z); m[1][1] = 1 - 2 * (x * x + z * z); m[1][2] = 2 * (y * z - w * x);
        m[2][0] = 2 * (x * z - w * y); m[2][1] = 2 * (y * z + w * x); m[2][2] = 1 - 2 * (x * x + y * y);
        memset(o, 0, 16 * sizeof(float));
        /* inverse: R^T, -R^T t (column-major: o[col * 4 + row]) */
        for (r = 0; r < 3; r++) {
            for (c = 0; c < 3; c++)
                o[c * 4 + r] = m[c][r];
            o[12 + r] = -(m[0][r] * t[0] + m[1][r] * t[1] + m[2][r] * t[2]) *
                        UNITS_PER_M;
        }
        o[15] = 1.0f;
        memcpy(eyes[e].tan, frame_tan[e], sizeof(eyes[e].tan));
    }
    return 2;
}

static float rad2deg(float r) { return r * (180.0f / (float)M_PI); }

/* Yaw (about +Y), pitch (about +X), roll (about -Z) of an OpenXR rotation. */
static void quat_angles(const float *q, float *yaw, float *pitch, float *roll)
{
    *yaw = atan2f(2.0f * (q[3] * q[1] + q[0] * q[2]),
                  1.0f - 2.0f * (q[0] * q[0] + q[1] * q[1]));
    *pitch = asinf(fmaxf(-1.0f, fminf(1.0f, 2.0f * (q[3] * q[0] - q[1] * q[2]))));
    *roll = atan2f(2.0f * (q[3] * q[2] + q[0] * q[1]),
                   1.0f - 2.0f * (q[0] * q[0] + q[2] * q[2]));
}

/* r = conj(a) * b ; v' = conj(a) rotates v */
static void quat_rel(const float *a, const float *b, float *r)
{
    float x = -a[0], y = -a[1], z = -a[2], w = a[3];
    r[0] = w * b[0] + x * b[3] + y * b[2] - z * b[1];
    r[1] = w * b[1] - x * b[2] + y * b[3] + z * b[0];
    r[2] = w * b[2] + x * b[1] - y * b[0] + z * b[3];
    r[3] = w * b[3] - x * b[0] - y * b[1] - z * b[2];
}

static void quat_matrix(const float *q, float m[3][3]) /* row-major */
{
    float x = q[0], y = q[1], z = q[2], w = q[3];
    m[0][0] = 1 - 2 * (y * y + z * z); m[0][1] = 2 * (x * y - w * z); m[0][2] = 2 * (x * z + w * y);
    m[1][0] = 2 * (x * y + w * z); m[1][1] = 1 - 2 * (x * x + z * z); m[1][2] = 2 * (y * z - w * x);
    m[2][0] = 2 * (x * z - w * y); m[2][1] = 2 * (y * z + w * x); m[2][2] = 1 - 2 * (x * x + y * y);
}

void *vkx_client_symbol(const char *name, void *real)
{
    void *w = weapons_client_symbol(name, real);
    if (!w)
        w = hands_client_symbol(name, real);
    return w ? w : offhand_client_symbol(name, real);
}


/* Column-major 4x4: o = a * b */
static void mul4(const float *a, const float *b, float *o)
{
    float r[16];
    int c, w, k;
    for (c = 0; c < 4; c++)
        for (w = 0; w < 4; w++) {
            float v = 0;
            for (k = 0; k < 4; k++)
                v += a[k * 4 + w] * b[c * 4 + k];
            r[c * 4 + w] = v;
        }
    memcpy(o, r, sizeof(r));
}

/* GoldSrc view matrix (world -> GL eye space) from origin and the
 * forward/right/up vectors of ref_params (p[6..14]); inverse if `inv`. */
static void view_matrix(const float *org, const float *fru, int inv, float *m)
{
    const float *rows[3] = {fru + 3, fru + 6, fru};  /* right, up, -forward */
    const float sign[3] = {1, 1, -1};
    int r, c;
    memset(m, 0, 16 * sizeof(float));
    for (r = 0; r < 3; r++) {
        float t = 0;
        for (c = 0; c < 3; c++) {
            float v = sign[r] * rows[r][c];
            if (inv)
                m[r * 4 + c] = v;               /* transpose */
            else
                m[c * 4 + r] = v;
            t += v * org[c];
        }
        if (!inv)
            m[12 + r] = -t;
    }
    if (inv)
        memcpy(m + 12, org, 3 * sizeof(float)); /* eye -> world: + origin */
    m[15] = 1.0f;
}

/* The game's viewmodel entity (cl_enginefunc_t GetViewModel; cl_entity_t
 * offsets from svencoop_sdk common/cl_entity.h, 32-bit) */
#define ENG_GET_VIEWMODEL 52
#define ENT_CUR_ORIGIN 704   /* curstate.origin */
#define ENT_CUR_ANGLES 716   /* curstate.angles */
#define ENT_PREV_ORIGIN 2844 /* latched.prevorigin */
#define ENT_PREV_ANGLES 2856 /* latched.prevangles */
#define ENT_ORIGIN 2888
#define ENT_ANGLES 2900
#define ENT_MODEL 2964       /* model_t * */

static int aim_target;   /* player on the laser */
static int aim_ent;      /* physent the laser hits, 0 = world */
static float aim_hit[3]; /* where the laser hit, world */
static int aim_hit_ok;

#define ENG_PM_TRACELINE 59
typedef void *(*fn_traceline)(float *start, float *end, int flags, int hull, int ignore);

/* The game fires from its eye (org0), not the hand: aim that ray at the
 * point the hand's laser hits, so shots land where the laser points.
 * from/dir: the laser in world space. */
static void converge_aim(const float *org0, const float *from, const float *dir)
{
    void *const *eng = weapons_engine();
    float end[3], st[3], hit[3], d[3], l;
    int k;
    void *tr;

    if (!eng || !eng[ENG_PM_TRACELINE])
        return;
    for (k = 0; k < 3; k++) {
        st[k] = from[k];
        end[k] = from[k] + dir[k] * 8192.0f;
    }
    /* flags 0 = physents only, hull 2 = point (as cl_dll/view.cpp) */
    tr = ((fn_traceline)eng[ENG_PM_TRACELINE])(st, end, 0, 2, -1);
    if (!tr)
        return;
    memcpy(hit, (char *)tr + 20, sizeof(hit)); /* pmtrace_t.endpos */
    memcpy(aim_hit, hit, sizeof(hit));
    aim_hit_ok = 1;
    memcpy(&aim_ent, (char *)tr + 48, 4); /* pmtrace_t.ent: 0 = the world */
    for (k = 0; k < 3; k++)
        d[k] = hit[k] - org0[k];
    l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (l < 8.0f) /* hit right at the eye: keep the hand's angles */
        return;
    vr_angles[0] = rad2deg(asinf(-d[2] / l));
    vr_angles[1] = rad2deg(atan2f(d[1], d[0]));
}

/* mathlib AngleMatrix columns: forward, left, up (degrees) */
static void angle_axes(float pitch, float yaw, float roll, float ax[3][3])
{
    float sp = sinf(pitch * (float)M_PI / 180), cp = cosf(pitch * (float)M_PI / 180);
    float sy = sinf(yaw * (float)M_PI / 180), cy = cosf(yaw * (float)M_PI / 180);
    float sr = sinf(roll * (float)M_PI / 180), cr = cosf(roll * (float)M_PI / 180);
    float f[3] = {cp * cy, cp * sy, -sp};
    float l[3] = {sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp};
    float u[3] = {cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp};
    memcpy(ax[0], f, sizeof(f));
    memcpy(ax[1], l, sizeof(l));
    memcpy(ax[2], u, sizeof(u));
}

/* Move the game's viewmodel entity by world transform w = Vh^-1 * vm * Vh,
 * so the engine draws it at the hand and muzzle flashes, shells and other
 * effects at its attachments follow. 0 if the entity isn't reachable. */
static int place_viewmodel(const float *w)
{
    const int psign = -1; /* studio pitch = -view pitch (svencoop_sdk view.cpp) */
    void *const *eng = weapons_engine();
    char *ent;
    float *o, *a, ax[3][3], n[3][3], no[3], vp;
    int k, r;

    if (!eng || !eng[ENG_GET_VIEWMODEL] ||
        !(ent = ((void *(*)(void))eng[ENG_GET_VIEWMODEL])()))
        return 0;
    o = (float *)(ent + ENT_ORIGIN);
    a = (float *)(ent + ENT_ANGLES);
    {
        void *model;
        memcpy(&model, ent + ENT_MODEL, sizeof(model));
        hands_update(model);
    }
    angle_axes(psign * a[0], a[1], a[2], ax);
    for (k = 0; k < 3; k++)
        for (r = 0; r < 3; r++)
            n[k][r] = w[r] * ax[k][0] + w[4 + r] * ax[k][1] + w[8 + r] * ax[k][2];
    for (r = 0; r < 3; r++)
        no[r] = w[r] * o[0] + w[4 + r] * o[1] + w[8 + r] * o[2] + w[12 + r];
    vp = rad2deg(asinf(fmaxf(-1.0f, fminf(1.0f, -n[0][2]))));
    a[0] = psign * vp;
    a[1] = rad2deg(atan2f(n[0][1], n[0][0]));
    a[2] = rad2deg(atan2f(n[1][2], n[2][2]));
    memcpy(o, no, sizeof(no));
    memcpy(ent + ENT_CUR_ORIGIN, o, 12);
    memcpy(ent + ENT_PREV_ORIGIN, o, 12);
    memcpy(ent + ENT_CUR_ANGLES, a, 12);
    memcpy(ent + ENT_PREV_ANGLES, a, 12);
    return 1;
}

int vkx_laser(float from[3], float dir[3])
{
    if (!laser_valid || menu_up) /* the bridge shows a dot on the menu */
        return 0;
    memcpy(from, laser_from, sizeof(laser_from));
    memcpy(dir, laser_dir, sizeof(laser_dir));
    return 1;
}

int vkx_viewmodel(float m[16])
{
    if (!vm_valid)
        return 0;
    memcpy(m, vm_mat, sizeof(vm_mat));
    return 1;
}

int vkx_scope(vkx_scope_t *scope)
{
    if (!scope || menu_up)
        return 0;
    return scope_get(scope);
}

/* Give the game back the player's own view angles (see aim_lent). */
static void return_angles(float *p)
{
    void *const *eng = weapons_engine();
    if (!aim_lent || !eng)
        return;
    ((fn_angles)eng[ENG_SET_VIEWANGLES])(own_angles);
    aim_lent = 0;
    if (p)
        p[4] = own_angles[1]; /* the client built this view from the aim */
}

#define ENG_GET_ENTITY_BY_INDEX 53
#define ENG_GET_MAX_CLIENTS 36
#define ENG_GET_LOCAL_PLAYER 51
#define ENT_MESSAGENUM 700   /* curstate.messagenum: updated this packet */

/* The player whose body the laser passes through first, before `maxd`
 * (the wall it hits), or 0. Bodies: a 20-unit radius around the origin,
 * 40 up and down (the player hull is 32 x 72). */
static int laser_player(const float *from, const float *dir, float maxd)
{
    void *const *eng = weapons_engine();
    char *me, *e;
    int i, n, best = 0, my, mymsg;
    float bt = maxd + 16.0f;

    if (!eng || !eng[ENG_GET_ENTITY_BY_INDEX] || !eng[ENG_GET_MAX_CLIENTS] ||
        !eng[ENG_GET_LOCAL_PLAYER] || !(me = ((void *(*)(void))eng[ENG_GET_LOCAL_PLAYER])()))
        return 0;
    memcpy(&my, me, 4);
    memcpy(&mymsg, me + ENT_MESSAGENUM, 4);
    n = ((int (*)(void))eng[ENG_GET_MAX_CLIENTS])();
    for (i = 1; i <= n && i <= 64; i++) {
        float o[3], v[3], t, c[3];
        void *model;
        int msg, k;
        if (i == my || !(e = ((void *(*)(int))eng[ENG_GET_ENTITY_BY_INDEX])(i)))
            continue;
        memcpy(&model, e + ENT_MODEL, sizeof(model));
        memcpy(&msg, e + ENT_MESSAGENUM, 4);
        if (!model || msg != mymsg) /* not in this update: gone or out of view */
            continue;
        memcpy(o, e + ENT_ORIGIN, sizeof(o));
        for (k = 0; k < 3; k++)
            v[k] = o[k] - from[k];
        t = v[0] * dir[0] + v[1] * dir[1] + v[2] * dir[2];
        if (t < 0 || t >= bt)
            continue;
        for (k = 0; k < 3; k++)
            c[k] = from[k] + dir[k] * t - o[k]; /* ray's nearest point, from the body */
        if (c[0] * c[0] + c[1] * c[1] < 20.0f * 20.0f && fabsf(c[2]) < 40.0f)
            bt = t, best = i;
    }
    return best;
}

/* Where the name/health label floats: above the player the status text
 * names, else above the point the laser hit when the text appeared (held
 * until it changes). Sent in LOCAL space: world -> head eye space (the view
 * p is drawn from) -> head pose (q, pos). */
#define ENT_MINS 812          /* curstate.mins, maxs: the entity's box */
#define ENT_MAXS 824
#define MAX_ENTITIES 2048

static char *entity(int i)
{
    void *const *eng = weapons_engine();
    return eng && eng[ENG_GET_ENTITY_BY_INDEX] && i > 0
               ? ((void *(*)(int))eng[ENG_GET_ENTITY_BY_INDEX])(i) : NULL;
}

/* Is entity e in this update (not gone, not out of view)? */
static int entity_live(const char *e)
{
    void *const *eng = weapons_engine();
    char *me;
    void *model;
    int msg, mymsg;
    if (!e || !eng || !eng[ENG_GET_LOCAL_PLAYER] ||
        !(me = ((void *(*)(void))eng[ENG_GET_LOCAL_PLAYER])()))
        return 0;
    memcpy(&model, e + ENT_MODEL, sizeof(model));
    memcpy(&msg, e + ENT_MESSAGENUM, 4);
    memcpy(&mymsg, me + ENT_MESSAGENUM, 4);
    return model && msg == mymsg && e != me;
}

/* The entity's box: what the server sent, or its model's mesh box when the
 * server leaves it out (many monsters). 0 if it has neither. */
static int entity_box(const char *e, float mn[3], float mx[3])
{
    void *model;
    memcpy(mn, e + ENT_MINS, 12);
    memcpy(mx, e + ENT_MAXS, 12);
    if (mx[0] > mn[0] && mx[1] > mn[1] && mx[2] > mn[2])
        return 1;
    memcpy(&model, e + ENT_MODEL, sizeof(model));
    return studio_bounds(model, mn, mx);
}

/* The entity whose box holds the point (16 units slack), smallest box first. */
static int entity_at(const float *pt)
{
    int i, best = 0;
    float bv = 1e30f;
    for (i = 1; i < MAX_ENTITIES; i++) {
        char *e = entity(i);
        float o[3], mn[3], mx[3], vol;
        int k, in = 1;
        if (!entity_live(e))
            continue;
        if (!entity_box(e, mn, mx))
            continue;
        memcpy(o, e + ENT_ORIGIN, 12);
        for (k = 0; k < 2; k++) { /* the mesh box turns with the model: use its reach */
            float rr = fmaxf(fmaxf(-mn[0], mx[0]), fmaxf(-mn[1], mx[1]));
            mn[k] = -rr, mx[k] = rr;
        }
        for (k = 0; k < 3; k++)
            in &= pt[k] >= o[k] + mn[k] - 16.0f && pt[k] <= o[k] + mx[k] + 16.0f;
        vol = (mx[0] - mn[0]) * (mx[1] - mn[1]) * (mx[2] - mn[2]);
        if (in && vol > 0 && vol < bv)
            bv = vol, best = i;
    }
    return best;
}

/* Where the name/health label floats: beside the entity the text is about
 * (found when the text comes: the player on the laser, or the entity at
 * the laser's hit point), following it until the text fades; else at the
 * hit point. Sent in LOCAL space: world -> head eye space (the view p is
 * drawn from) -> head pose (q, pos). */
static void label_place(struct vkvr_shm *s, const float *p, const float *q, const float *pos)
{
    static float anchor[3];
    static uint32_t anchor_seq;
    static int anchor_ok, about;
    int r;
    float v[16], e[3], m[3][3];
    char *ent;

    if (!hud_label_on()) {
        s->label_on = 0;
        anchor_ok = 0;
        about = 0;
        return;
    }
    if (anchor_seq != s->label.seq || !anchor_ok) { /* new text: what about? */
        anchor_seq = s->label.seq;
        int found = aim_target ? aim_target : hud_label_player();
        if (!found && aim_hit_ok)
            found = entity_at(aim_hit);
        if (found) /* a late refresh after the laser left: keep what it was */
            about = found;
        if (!about && aim_hit_ok) {
            memcpy(anchor, aim_hit, sizeof(anchor));
            anchor[2] += 24.0f;
            anchor_ok = 1;
        }
    }
    if (about && entity_live(ent = entity(about))) {
        float o[3], mn[3], mx[3], side;
        memcpy(o, ent + ENT_ORIGIN, 12);
        if (!entity_box(ent, mn, mx))
            mn[0] = mn[1] = -16, mn[2] = 0, mx[0] = mx[1] = 16, mx[2] = 72;
        side = fmaxf(fmaxf(-mn[0], mx[0]), fmaxf(-mn[1], mx[1])) + 8.0f;
        for (r = 0; r < 3; r++) /* box centre, then out to your right of it */
            anchor[r] = o[r] + (mn[r] + mx[r]) * 0.5f + p[9 + r] * side;
        anchor[2] += (mx[2] - mn[2]) * 0.25f; /* upper body */
        anchor_ok = 1;
    }
    if (!anchor_ok) {
        s->label_on = 0;
        return;
    }
    view_matrix(p, p + 6, 0, v);
    for (r = 0; r < 3; r++)
        e[r] = (v[r] * anchor[0] + v[4 + r] * anchor[1] + v[8 + r] * anchor[2] + v[12 + r]) /
               UNITS_PER_M;
    quat_matrix(q, m);
    for (r = 0; r < 3; r++)
        s->label_pos[r] = m[r][0] * e[0] + m[r][1] * e[1] + m[r][2] * e[2] + pos[r];
    s->label_on = 1;
}

/* Rotation (columns x, y, z) to an x,y,z,w quaternion. */
static void mat_quat(const float x[3], const float y[3], const float z[3], float *q)
{
    float t = x[0] + y[1] + z[2], r;
    if (t > 0.0f) {
        r = sqrtf(1.0f + t) * 2.0f;
        q[3] = 0.25f * r;
        q[0] = (y[2] - z[1]) / r;
        q[1] = (z[0] - x[2]) / r;
        q[2] = (x[1] - y[0]) / r;
    } else if (x[0] > y[1] && x[0] > z[2]) {
        r = sqrtf(1.0f + x[0] - y[1] - z[2]) * 2.0f;
        q[3] = (y[2] - z[1]) / r;
        q[0] = 0.25f * r;
        q[1] = (y[0] + x[1]) / r;
        q[2] = (z[0] + x[2]) / r;
    } else if (y[1] > z[2]) {
        r = sqrtf(1.0f + y[1] - x[0] - z[2]) * 2.0f;
        q[3] = (z[0] - x[2]) / r;
        q[0] = (y[0] + x[1]) / r;
        q[1] = 0.25f * r;
        q[2] = (z[1] + y[2]) / r;
    } else {
        r = sqrtf(1.0f + z[2] - x[0] - y[1]) * 2.0f;
        q[3] = (x[1] - y[0]) / r;
        q[0] = (z[0] + x[2]) / r;
        q[1] = (z[1] + y[2]) / r;
        q[2] = 0.25f * r;
    }
}

static void normalize3(float *v)
{
    float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-6f)
        v[0] /= l, v[1] /= l, v[2] /= l;
}

/* Two-handed aim (Lambda1VR's weapon stabilisation): the gun points from
 * the right hand through the left, keeping the right hand's roll.  Only
 * when the left hand is ahead of the gun; q (right hand) is changed. */
static int two_hand_aim(const float *right_p, const float *left_p, float *q)
{
    float f[3], m[3][3], x[3], y[3], z[3], l;
    int k;
    for (k = 0; k < 3; k++)
        f[k] = left_p[k] - right_p[k];
    l = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (l < TWO_HAND_MIN_M)
        return 0;
    for (k = 0; k < 3; k++)
        f[k] /= l;
    quat_matrix(q, m);
    if (-(f[0] * m[0][2] + f[1] * m[1][2] + f[2] * m[2][2]) < 0.5f)
        return 0; /* left hand not in front of the gun (60 degrees) */
    for (k = 0; k < 3; k++)
        z[k] = -f[k], y[k] = m[k][1]; /* forward is -Z; the hand's up */
    x[0] = y[1] * z[2] - y[2] * z[1];
    x[1] = y[2] * z[0] - y[0] * z[2];
    x[2] = y[0] * z[1] - y[1] * z[0];
    normalize3(x);
    y[0] = z[1] * x[2] - z[2] * x[1];
    y[1] = z[2] * x[0] - z[0] * x[2];
    y[2] = z[0] * x[1] - z[1] * x[0];
    mat_quat(x, y, z, q);
    return 1;
}

/* Entity angles (studio convention, as place_viewmodel) for world axes
 * forward, left, up. */
static void axes_angles(const float ax[3][3], float *a)
{
    a[0] = -rad2deg(asinf(fmaxf(-1.0f, fminf(1.0f, -ax[0][2]))));
    a[1] = rad2deg(atan2f(ax[0][1], ax[0][0]));
    a[2] = rad2deg(atan2f(ax[1][2], ax[2][2]));
}

/* The left hand model: hand pose (LOCAL) -> head eye space -> world. */
static void place_offhand(const float *p, const float *q, const float *pos,
                          const float *hq, const float *hp, int seq)
{
    float rq[4], m[3][3], d[3], e[3], vi[16], org[3], ax[3][3], ang[3];
    /* the palm sits behind and below the aim pose's origin (metres) */
    static const float palm[3] = {0.0f, -0.015f, 0.045f};
    int r, k;

    quat_rel(q, hq, rq);
    quat_matrix(q, m);
    for (r = 0; r < 3; r++)
        d[r] = hp[r] - pos[r];
    for (r = 0; r < 3; r++)
        e[r] = m[0][r] * d[0] + m[1][r] * d[1] + m[2][r] * d[2];
    quat_matrix(rq, m);
    for (r = 0; r < 3; r++)
        e[r] = (e[r] + m[r][0] * palm[0] + m[r][1] * palm[1] + m[r][2] * palm[2]) *
               UNITS_PER_M;
    view_matrix(p, p + 6, 1, vi);
    for (r = 0; r < 3; r++)
        org[r] = vi[r] * e[0] + vi[4 + r] * e[1] + vi[8 + r] * e[2] + vi[12 + r];
    /* the hand's forward (-Z), left (-X), up (+Y), eye space -> world */
    for (k = 0; k < 3; k++) {
        float v[3];
        for (r = 0; r < 3; r++)
            v[r] = k == 0 ? -m[r][2] : k == 1 ? -m[r][0] : m[r][1];
        for (r = 0; r < 3; r++)
            ax[k][r] = vi[r] * v[0] + vi[4 + r] * v[1] + vi[8 + r] * v[2];
    }
    axes_angles(ax, ang);
    offhand_place(org, ax, ang, seq);
}

/* The viewmodel's file name ("models/v_9mmar.mdl"), or NULL. */
static const char *viewmodel_name(void)
{
    void *const *eng = weapons_engine();
    char *ent;
    void *model;
    if (!eng || !eng[ENG_GET_VIEWMODEL] ||
        !(ent = ((void *(*)(void))eng[ENG_GET_VIEWMODEL])()))
        return NULL;
    memcpy(&model, ent + ENT_MODEL, sizeof(model));
    return model ? (const char *)model : NULL; /* model_t.name[64] first */
}

void vkx_view(float *p)
{
    struct vkvr_shm *s = shm;

    vrview_register();
    grips_register();
    scope_register();
    weapons_set_vr_scope(s && s->pose_valid && scope_enabled());
    haptics_attach(s && s->pose_valid ? s : NULL);

    return_angles(p);
    float q[4], pos[3], eq[2][4], ep[2][3], tan[2][4], mv[2], tn[2];
    float hq[2][4], hp[2][3], vmo[3], body_deg, org0[3], fru0[9];
    uint32_t buttons, hv[2];
    float yaw, pitch, roll, sy, cy, sp, cp, sr, cr, body, dx, dy, dz, fwd, right;
    uint32_t seq;

    if (!s || !s->pose_valid)
        return;
    do {
        seq = __atomic_load_n(&s->pose_seq, __ATOMIC_ACQUIRE);
        memcpy(q, s->pose_q, sizeof(q));
        memcpy(pos, s->pose_p, sizeof(pos));
        memcpy(eq, s->eye_q, sizeof(eq));
        memcpy(ep, s->eye_p, sizeof(ep));
        memcpy(tan, s->eye_tan, sizeof(tan));
        memcpy(mv, s->move, sizeof(mv));
        memcpy(tn, s->turn, sizeof(tn));
        buttons = s->buttons;
        memcpy(hq, s->hand_q, sizeof(hq));
        memcpy(hp, s->hand_p, sizeof(hp));
        memcpy(hv, s->hand_valid, sizeof(hv));
        memcpy(vmo, s->vm_offset, sizeof(vmo));
    } while ((seq & 1) || seq != __atomic_load_n(&s->pose_seq, __ATOMIC_ACQUIRE));

    /* the client placed the viewmodel for this view: keep it */
    memcpy(org0, p, sizeof(org0));
    memcpy(fru0, p + 6, sizeof(fru0));

    /* weapon wheel */
    weapons_update(s);
    hud_update(s);
    seq = __atomic_load_n(&s->select_seq, __ATOMIC_ACQUIRE);
    if (!select_init) {
        select_seen = seq;
        select_init = 1;
    } else if (seq != select_seen) {
        select_seen = seq;
        select_id = weapons_select(s->select_list, s->select_index);
    }

    /* OpenXR LOCAL space: -Z forward, +Y up, +X right (x,y,z,w quaternion) */
    quat_angles(q, &yaw, &pitch, &roll);
    if ((buttons & VKVR_BTN_RECENTER) && !(ctl_buttons & VKVR_BTN_RECENTER))
        yaw0_set = 0; /* where the head is now becomes the body's forward */
    memcpy(ctl_move, mv, sizeof(ctl_move));
    ctl_buttons = buttons;
    {
        uint32_t pressed = buttons & ~view_prev_buttons;
        uint32_t released = view_prev_buttons & ~buttons;
        /* left grip: on the gun (hands close) it steadies the aim; on top
         * of the head (a strap-on head lamp) it switches the flashlight */
        if (pressed & VKVR_BTN_FLASHLIGHT) {
            float d2 = 0;
            int r;
            for (r = 0; r < 3; r++)
                d2 += (hp[0][r] - hp[1][r]) * (hp[0][r] - hp[1][r]);
            if (hv[0] && hv[1] && d2 < TWO_HAND_GRAB_M * TWO_HAND_GRAB_M) {
                two_hand = 1;
                haptic(0, 0.3f, 0.03f);
            } else if (hv[0] && gest_at_head(pos, hp[0])) {
                flash_req = 1;
                haptic(0, 0.2f, 0.02f);
            }
        }
        if (!(buttons & VKVR_BTN_FLASHLIGHT))
            two_hand = 0;
        /* right grip at the right hip: the melee weapon, the gun back in
         * hand when you let go */
        if (pressed & VKVR_BTN_MELEE) {
            int id = weapons_melee(), cur = weapons_current();
            if (id && id != cur) {
                melee_on = 1;
                melee_back = cur;
                select_id = weapons_select_id(id);
                haptic(1, 0.7f, 0.06f);
            }
        }
        /* the backpack pulled out: Sven Co-op's inventory menu, pointed at
         * like any menu; pulled again while a menu is up: closed */
        if (pressed & VKVR_BTN_PACK) {
            void *const *eng = weapons_engine();
            if (eng)
                ((int (*)(const char *))eng[20])(menu_up ? "-inventory" : "inventory");
        }
        if ((released & VKVR_BTN_MELEE) && melee_on) {
            void *const *eng = weapons_engine();
            int id = weapons_select_id(melee_back);
            if (id)
                select_id = id;
            else if (eng)
                ((int (*)(const char *))eng[20])("lastinv"); /* pfnClientCmd */
            melee_on = 0;
        }
        view_prev_buttons = buttons;
    }
    /* right stick turns the body */
    if (s->smooth_turn) {
        if (fabsf(tn[0]) > 0.15f) /* past the dead zone, from 0 up */
            turn_yaw -= (tn[0] - copysignf(0.15f, tn[0])) / 0.85f *
                        (s->turn_speed > 0 ? s->turn_speed : 120.0f) * p[15];
    } else if (!turn_latched && fabsf(tn[0]) > 0.7f) {
        float a = s->snap_angle > 0 ? s->snap_angle : 45.0f;
        turn_yaw -= tn[0] > 0 ? a : -a;
        turn_latched = 1;
    } else if (fabsf(tn[0]) < 0.3f) {
        turn_latched = 0;
    }
    turn_yaw = fmodf(turn_yaw, 360.0f);
    {
        if (!body_ok)
            body_yaw = p[4];
        body_ok = 1;
        p[4] = body_yaw;
    }
    p[4] += turn_yaw;
    body_deg = p[4];
    if (!yaw0_set) {
        yaw0 = yaw; /* the first pose faces where the player faces */
        memcpy(pos0, pos, sizeof(pos0));
        room_done[0] = room_done[1] = 0.0f;
        yaw0_set = 1;
    }
    /* Head movement since the first pose, in the first pose's facing frame
     * (undo yaw0 about +Y), then into the game's body frame (mouse yaw).
     * shortcut: the camera moves, the player does not; walking into a wall
     * looks through it.  Move the player via usercmd if that matters. */
    dx = pos[0] - pos0[0];
    dy = pos[1] - pos0[1];
    dz = pos[2] - pos0[2];
    right = dx * cosf(yaw0) - dz * sinf(yaw0);
    fwd = -(dx * sinf(yaw0) + dz * cosf(yaw0));
    body = p[4] * (float)M_PI / 180.0f;
    {
        /* Room scale: the player walks after the head (create_move), and
         * whatever it walked along the head offset is taken off the camera
         * offset, so the camera stays where the head is.  Body frame:
         * forward (cb, sb), right (sb, -cb). */
        float cb = cosf(body), sb = sinf(body);
        float of = fwd * UNITS_PER_M, orr = right * UNITS_PER_M, rf, rr, rl;
        if (room_prev_valid) {
            float mx = org0[0] - room_prev[0], my = org0[1] - room_prev[1];
            float mf = mx * cb + my * sb, mr = mx * sb - my * cb;
            rf = of - room_done[0];
            rr = orr - room_done[1];
            rl = sqrtf(rf * rf + rr * rr);
            if (mf * mf + mr * mr < 64.0f * 64.0f && rl > 0.01f) { /* not a teleport */
                float a = (mf * rf + mr * rr) / rl; /* walked towards the head */
                if (a > rl)
                    a = rl;
                if (a > 0) {
                    room_done[0] += a * rf / rl;
                    room_done[1] += a * rr / rl;
                }
            }
        }
        room_prev[0] = org0[0];
        room_prev[1] = org0[1];
        room_prev_valid = 1;
        rf = of - room_done[0];
        rr = orr - room_done[1];
        room_left[0] = rf * cb + rr * sb; /* world xy, for create_move */
        room_left[1] = rf * sb - rr * cb;
        p[0] += room_left[0];
        p[1] += room_left[1];
    }
    {   /* Real crouching ducks the player (create_move).  The game's duck
         * lowers its eye too: while it lasts the camera follows the head
         * instead, under the top of the ducked hull (vkvr_gestures.h). */
        float head_u = (dy + s->height) * UNITS_PER_M, vh = p[30], eye = gest_eye(vh), cap_t;
        int ground, water;

        memcpy(&ground, p + 20, sizeof(ground)); /* ref_params onground */
        memcpy(&water, p + 21, sizeof(water));   /* waterlevel */
        in_air = !ground && water < 2;
        crouch_on = gest_crouch(crouch_on, dy, s->crouch_drop);
        if (buttons & VKVR_BTN_DUCK)
            duck_follow = 0; /* ducking with the button: the game's view */
        else if (crouch_on)
            duck_follow = 1;
        else if (duck_follow && eye >= duck_stand - 0.5f)
            duck_follow = 0; /* standing again (not while stuck under a ceiling) */
        if (!duck_follow && !(buttons & VKVR_BTN_DUCK) && ground && vh > 20.0f)
            duck_stand = eye;
        cap_t = duck_follow ? fminf(0.0f, GEST_DUCK_CAP - (duck_stand + head_u)) : 0.0f;
        duck_cap += (cap_t - duck_cap) * fminf(1.0f, p[15] * 10.0f);
        p[2] += head_u + duck_cap + (duck_follow ? duck_stand - eye : 0.0f);
    }
    /* GoldSrc: pitch positive = down, yaw positive = left, roll positive =
     * tilt right; the mouse still turns the body (p[4]). */
    p[3] = -rad2deg(pitch);
    p[4] = p[4] + rad2deg(yaw - yaw0);
    p[5] = -rad2deg(roll);
    sy = sinf(p[4] * (float)M_PI / 180.0f);
    cy = cosf(p[4] * (float)M_PI / 180.0f);
    sp = sinf(p[3] * (float)M_PI / 180.0f);
    cp = cosf(p[3] * (float)M_PI / 180.0f);
    sr = sinf(p[5] * (float)M_PI / 180.0f);
    cr = cosf(p[5] * (float)M_PI / 180.0f);
    /* AngleVectors (GoldSrc) */
    p[6] = cp * cy;
    p[7] = cp * sy;
    p[8] = -sp;
    p[9] = -sr * sp * cy + cr * sy;
    p[10] = -sr * sp * sy - cr * cy;
    p[11] = -sr * cp;
    p[12] = cr * sp * cy + sr * sy;
    p[13] = cr * sp * sy - sr * cy;
    p[14] = cr * cp;

    memcpy(frame_q, q, sizeof(frame_q));
    memcpy(frame_p, pos, sizeof(frame_p));
    memcpy(frame_eq, eq, sizeof(frame_eq));
    memcpy(frame_ep, ep, sizeof(frame_ep));
    memcpy(frame_tan, tan, sizeof(frame_tan));
    frame_pose_valid = 1;
    view_pose_fresh = 1;
    memcpy(vr_angles, p + 3, sizeof(vr_angles));
    vr_angles_valid = 1;

    /* right hand: aim direction and viewmodel placement */
    vm_valid = 0;
    laser_valid = 0;
    scope_clear();
    aim_target = 0;
    aim_ent = 0;
    haptics_two_handed(0);
    if (hv[1] && hv[0] && two_hand)
        haptics_two_handed(two_hand_aim(hp[1], hp[0], hq[1]));
    {   /* left hand reached out (not on the gun): use, towards the hand */
        int was = use_on, r;
        float d[3], d2 = 0;

        for (r = 0; r < 3; r++)
            d2 += (hp[0][r] - hp[1][r]) * (hp[0][r] - hp[1][r]);
        use_on = hv[0] && !two_hand && !(hv[1] && d2 < TWO_HAND_GRAB_M * TWO_HAND_GRAB_M) &&
                 gest_reach(use_on, pos, hp[0], s->use_reach);
        if (use_on) {
            for (r = 0; r < 3; r++)
                d[r] = hp[0][r] - pos[r];
            gest_dir_angles(d, yaw0, body_deg, use_angles);
            if (!was)
                haptic(0, 0.25f, 0.02f);
        }
    }
    if (hv[0])
        place_offhand(p, q, pos, hq[0], hp[0],
                      (use_on || (buttons & (VKVR_BTN_USE | VKVR_BTN_ATTACK2))) ? 1 : 0);
    else
        offhand_place(NULL, NULL, NULL, 0);
    if (hv[1]) {
        float hy, hpi, hr, rq[4], d[3], rp[3], m[3][3], k[3], goff[3], gang[2], mc[3][3];
        int r, c;

        /* swinging a melee weapon hits: attack towards the club's tip */
        swing_on = 0;
        if (weapons_is_melee(weapons_current())) {
            float hm[3][3], tip[3], td[3];
            double t = now_s();

            quat_matrix(hq[1], hm);
            for (r = 0; r < 3; r++) {
                tip[r] = hp[1][r] - hm[r][2] * GEST_CLUB_M; /* along the hand's -Z */
                td[r] = tip[r] - pos[r];
            }
            gest_swing_update(&swing, tip, t, s->swing_speed);
            swing_on = gest_swing_held(&swing, t);
            if (swing_on)
                gest_dir_angles(td, yaw0, body_deg, swing_angles);
        } else {
            swing.have = 0;
        }
        quat_angles(hq[1], &hy, &hpi, &hr);
        vr_angles[0] = -rad2deg(hpi);
        vr_angles[1] = body_deg + rad2deg(hy - yaw0);
        vr_angles[2] = -rad2deg(hr);
        /* hand relative to the head, in the head's eye space (game units) */
        quat_rel(q, hq[1], rq);
        quat_matrix(q, m);
        for (r = 0; r < 3; r++)
            d[r] = hp[1][r] - pos[r];
        for (r = 0; r < 3; r++) /* R(q)^T d */
            rp[r] = (m[0][r] * d[0] + m[1][r] * d[1] + m[2][r] * d[2]) * UNITS_PER_M;
        quat_matrix(rq, m);
        for (r = 0; r < 3; r++) { /* aim ray: the hand's -Z */
            laser_from[r] = rp[r];
            laser_dir[r] = -m[r][2];
        }
        vmoverride_apply();
        scope_update(viewmodel_name(), weapons_current_name(), weapons_fov(),
                     rp, m, p[15]);
        /* vm = [R | rp] * Rgrip * translate(-grip): the weapon's grip, which
         * sits at `grip` in the game's eye space, goes to the hand, turned
         * by the weapon's correction (vkvr_grips.c; default vm_offset) */
        grips_get(viewmodel_name(), vmo, goff, gang);
        {
            float pr = gang[0] * (float)M_PI / 180.0f, yr = gang[1] * (float)M_PI / 180.0f;
            float sp = sinf(pr), cp = cosf(pr), sy = sinf(yr), cy = cosf(yr);
            /* Ry(yaw) * Rx(pitch): pitch up about +X, yaw left about +Y */
            const float g[3][3] = {{cy, sy * sp, sy * cp}, {0, cp, -sp}, {-sy, cy * sp, cy * cp}};
            for (r = 0; r < 3; r++)
                for (c = 0; c < 3; c++)
                    mc[r][c] = m[r][0] * g[0][c] + m[r][1] * g[1][c] + m[r][2] * g[2][c];
        }
        memset(vm_mat, 0, sizeof(vm_mat));
        for (r = 0; r < 3; r++) {
            k[r] = rp[r];
            for (c = 0; c < 3; c++) {
                vm_mat[c * 4 + r] = mc[r][c];
                k[r] -= mc[r][c] * goff[c];
            }
            vm_mat[12 + r] = k[r];
        }
        vm_mat[15] = 1.0f;
        /* The client built the viewmodel from its own view (mouse angles,
         * un-moved origin), but the frame is drawn from the head: first
         * take it back into that view's eye space: D = V_client * V_head^-1 */
        {
            float vc[16], vhi[16], dm[16];
            view_matrix(org0, fru0, 0, vc);
            view_matrix(p, p + 6, 1, vhi);
            mul4(vc, vhi, dm);
            mul4(vm_mat, dm, vm_mat);
            /* same move as a world transform, applied to the entity itself;
             * the renderer only moves the polygons if that isn't possible */
            view_matrix(p, p + 6, 0, vc);
            mul4(vm_mat, vc, dm);
            mul4(vhi, dm, dm);
            vm_valid = !place_viewmodel(dm);
        }
        laser_valid = 1;
        {
            float vi[16], wf[3], wd[3];
            view_matrix(p, p + 6, 1, vi);
            for (r = 0; r < 3; r++) {
                wf[r] = vi[r] * laser_from[0] + vi[4 + r] * laser_from[1] +
                        vi[8 + r] * laser_from[2] + vi[12 + r];
                wd[r] = vi[r] * laser_dir[0] + vi[4 + r] * laser_dir[1] + vi[8 + r] * laser_dir[2];
            }
            converge_aim(org0, wf, wd);
            {
                float maxd = 8192.0f, d2 = 0;
                if (aim_hit_ok) {
                    for (r = 0; r < 3; r++)
                        d2 += (aim_hit[r] - wf[r]) * (aim_hit[r] - wf[r]);
                    maxd = sqrtf(d2);
                }
                aim_target = laser_player(wf, wd, maxd);
            }
        }
    }
    {   /* still on what the text was about: keep it (the engine passes
         * the server's refreshes on only when the text changes) */
        static uint32_t info_seq;
        static int info_ent;
        if (s->label.seq != info_seq)
            info_seq = s->label.seq, info_ent = aim_ent;
        else if (aim_ent && aim_ent == info_ent)
            hud_info_keep();
    }
    label_place(s, p, q, pos);
}

/* HL SDK usercmd_t offsets and IN_* button bits */
#define UC_VIEWANGLES 4
#define UC_FORWARDMOVE 16
#define UC_SIDEMOVE 20
#define UC_BUTTONS 30
#define UC_IMPULSE 32
#define UC_WEAPONSELECT 33
#define STICK_SPEED 400.0f /* cl_forwardspeed; the server clamps to maxspeed */

void vkx_create_move(float frametime, void *cmd, int active)
{
    static const struct { uint32_t vr; uint16_t in; } map[] = {
        {VKVR_BTN_ATTACK, 1 << 0},   {VKVR_BTN_JUMP, 1 << 1},
        {VKVR_BTN_DUCK, 1 << 2},     {VKVR_BTN_USE, 1 << 5},
        {VKVR_BTN_ATTACK2, 1 << 11}, {VKVR_BTN_RELOAD, 1 << 13},
    };
    unsigned char *c = cmd;
    float f;
    uint16_t in;
    unsigned i;

    (void)frametime;
    if (!shm || !vr_angles_valid || !active)
        return;
    memcpy(c + UC_VIEWANGLES, vr_angles, sizeof(vr_angles)); /* aim with the right hand */
    /* gestures aim where they happen: a swing at the club, a reach (unless
     * shooting) at the left hand */
    if (swing_on)
        memcpy(c + UC_VIEWANGLES, swing_angles, sizeof(swing_angles));
    else if (use_on && !(ctl_buttons & (VKVR_BTN_ATTACK | VKVR_BTN_ATTACK2)))
        memcpy(c + UC_VIEWANGLES, use_angles, sizeof(use_angles));
    {
        /* round dead zone, speed rising from 0 at its edge (no jump), so
         * slow walking is easy */
        float l = sqrtf(ctl_move[0] * ctl_move[0] + ctl_move[1] * ctl_move[1]);
        if (l > 0.15f) {
            float sc = fminf(1.0f, (l - 0.15f) / 0.85f) / l * STICK_SPEED;
            memcpy(&f, c + UC_FORWARDMOVE, 4);
            f += ctl_move[1] * sc;
            memcpy(c + UC_FORWARDMOVE, &f, 4);
            memcpy(&f, c + UC_SIDEMOVE, 4);
            f += ctl_move[0] * sc;
            memcpy(c + UC_SIDEMOVE, &f, 4);
        }
    }
    {
        /* room scale: walk the player towards the head; forward/side are
         * relative to the command's yaw (the aim we just set) */
        float lx = room_left[0], ly = room_left[1], l = sqrtf(lx * lx + ly * ly);
        if (l > ROOM_DEADZONE) {
            float sp = fminf(l / ROOM_CATCHUP_S, ROOM_MAX_SPEED) / l;
            float y = vr_angles[1] * (float)M_PI / 180.0f, fm, sm;
            fm = (lx * cosf(y) + ly * sinf(y)) * sp;
            sm = (lx * sinf(y) - ly * cosf(y)) * sp;
            memcpy(&f, c + UC_FORWARDMOVE, 4);
            f += fm;
            memcpy(c + UC_FORWARDMOVE, &f, 4);
            memcpy(&f, c + UC_SIDEMOVE, 4);
            f += sm;
            memcpy(c + UC_SIDEMOVE, &f, 4);
        }
    }
    memcpy(&in, c + UC_BUTTONS, 2);
    for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if ((ctl_buttons & map[i].vr) &&
            !(cursor_owns_triggers() && (map[i].vr & (VKVR_BTN_ATTACK | VKVR_BTN_ATTACK2))))
            in |= map[i].in; /* the triggers click menus while the cursor is up */
    if (crouch_on || (shm->crouch_jump && in_air && (ctl_buttons & VKVR_BTN_JUMP)))
        in |= 1 << 2; /* IN_DUCK: real crouch; crouch-jump */
    if (use_on)
        in |= 1 << 5; /* IN_USE */
    if (swing_on && !menu_up)
        in |= 1 << 0; /* IN_ATTACK */
    memcpy(c + UC_BUTTONS, &in, 2);
    if (flash_req && !c[UC_IMPULSE]) {
        c[UC_IMPULSE] = 100; /* flashlight toggle */
        flash_req = 0;
    }
    {
        void *const *eng = weapons_engine();
        if (!aim_lent && eng && eng[ENG_GET_VIEWANGLES] && eng[ENG_SET_VIEWANGLES]) {
            ((fn_angles)eng[ENG_GET_VIEWANGLES])(own_angles);
            ((fn_angles)eng[ENG_SET_VIEWANGLES])(vr_angles);
            aim_lent = 1;
        }
    }
    if (select_id && select_id < 256) /* switch now, as the game's own menu does */
        c[UC_WEAPONSELECT] = (unsigned char)select_id;
    select_id = 0;
}
