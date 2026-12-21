/*
 * vkvr-bridge — 64-bit OpenXR side of vkskeleton-vr (milestone 4).
 *
 * Runs the OpenXR session (SteamVR, WiVRn, any runtime with
 * XR_KHR_vulkan_enable2),
 * publishes the head pose to the game and shows the game's frames in the
 * headset.  The game (32-bit, vkskeleton-vr.so) connects over a Unix
 * socket; see common/vkvr_proto.h.
 *
 * Stereo: the game renders both eyes side by side at the runtime's
 * recommended per-eye size (times VKVR_RES_SCALE, default 1); each eye is
 * shown at the pose and field of view it was rendered with (the runtime
 * reprojects to the current head pose).  The HUD/menus come as a separate
 * image, shown as a head-locked panel (VKVR_HUD_DIST metres away,
 * VKVR_HUD_WIDTH metres wide).  Controller input (Touch, Index, Vive, WMR
 * and simple-controller bindings) goes to the game through the shm.
 *
 *   ./build/vkvr-bridge        start before the game; Ctrl-C to quit
 */
#define _GNU_SOURCE
#define XR_USE_GRAPHICS_API_VULKAN
#include "../common/vkvr_os.h"
#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include "../common/vkvr_proto.h"

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define MAX_IMAGES 8

static volatile sig_atomic_t quit_requested;
static void on_signal(int sig) { (void)sig; quit_requested = 1; }

static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "vkvr-bridge: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

#define XR_CHECK(call)                                                        \
    do {                                                                      \
        XrResult r_ = (call);                                                 \
        if (XR_FAILED(r_))                                                    \
            die("%s failed (%d)", #call, (int)r_);                            \
    } while (0)
#define VK_CHECK(call)                                                        \
    do {                                                                      \
        VkResult r_ = (call);                                                 \
        if (r_ != VK_SUCCESS)                                                 \
            die("%s failed (%d)", #call, (int)r_);                            \
    } while (0)

static XrInstance instance;
static XrSystemId system_id;
static XrSession session;
static XrSpace local_space, view_space;
static VkInstance vk_instance;
static VkPhysicalDevice vk_physdev;
static VkDevice vk_device;
static VkQueue vk_queue;
static uint32_t vk_queue_family;
static VkCommandPool cmd_pool;
static VkCommandBuffer cmd;
static VkFence fence;
static PFN_vkGetMemoryFdKHR p_vkGetMemoryFdKHR;
#define EXT_MEMORY_EXTENSION VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME
#define EXT_MEMORY_HANDLE_TYPE VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT
static int session_running;

/* ---- game connection state ---- */
static int listen_fd = -1, client_fd = -1;
static int shm_fd = -1;
#define CLIENT_ON() (client_fd >= 0)
static struct vkvr_shm *shm;
static int headless;               /* VKVR_HEADLESS=1: no OpenXR, see below */
static uint32_t game_w, game_h;   /* frame image: both eyes + HUD */
static uint32_t eye_w, eye_h, hud_w, hud_h;
static XrSwapchain hud_swapchain = XR_NULL_HANDLE;
static uint32_t hud_count;
static XrSwapchainImageVulkan2KHR hud_images[MAX_IMAGES];
static float hud_dist = 1.4f, hud_width = 1.6f;
static int hud_shown;              /* the frame being shown has a HUD */

/* controller actions */
static XrActionSet action_set;
static XrAction act_move, act_turn, act_aim[2], act_haptic[2];
static XrSpace aim_space[2];
static uint32_t cur_buttons;
static XrPosef head_pose, hand_pose[2];   /* LOCAL, at the display time */
static int head_ok, hand_ok[2];
static float stick_move, stick_turn;      /* stick deflection, for the vignette */

/* Comfort vignette (VKVR_VIGNETTE=0..1, default off): the edges of the
 * view darken while the sticks move you, which many find eases motion
 * sickness.  One image holds VIGNETTE_LEVELS strengths stacked; the layer
 * shows the one for the current strength. */
#define VIGNETTE_SIZE 256
#define VIGNETTE_LEVELS 8
#define VIGNETTE_QUAD_M 6.0f      /* quad width at 1 m: +-71 degrees */
static float vignette_max;        /* VKVR_VIGNETTE */
static float vignette_level;      /* current, eased */
static XrSwapchain vignette_swapchain = XR_NULL_HANDLE;
static XrSwapchainImageVulkan2KHR vignette_images[MAX_IMAGES];
static uint32_t vignette_count;

/* Menus: while the game shows its mouse cursor the HUD panel stays where it
 * was (in the room, upright), so it can be pointed at; the right hand's
 * laser hit goes to the game as the mouse position (vkvr_cursor.c) and a
 * dot shows it. */
#define CURSOR_SIZE 32
#define CURSOR_DOT_M 0.025f
static int menu_locked;
static XrPosef menu_pose;         /* the panel, LOCAL */
static int cursor_shown;
static XrPosef cursor_pose;       /* the dot, LOCAL */
static XrSwapchain cursor_swapchain = XR_NULL_HANDLE;
static XrSwapchainImageVulkan2KHR cursor_images[MAX_IMAGES];
static uint32_t cursor_count;

/* Left wrist: looked at like a watch (back of the wrist towards you) it
 * shows the chat, the inside of the wrist health and armour.  The game
 * draws both panels (game/vkvr_hud.c); they are uploaded when they change. */
typedef struct {
    XrSwapchain sc;
    uint32_t count, w, h, seq;
    XrSwapchainImageVulkan2KHR img[MAX_IMAGES];
} wrist_t;
static wrist_t chat_panel, vitals_panel, label_panel;

/* weapon wheel */
/* one atlas image: a cell per weapon, each shown as its own floating quad */
#define ATLAS_COLS 4
#define CELL_W 224
#define CELL_H 96
#define ATLAS_W (ATLAS_COLS * CELL_W)
#define ATLAS_H (((VKVR_WHEEL_MAX + ATLAS_COLS - 1) / ATLAS_COLS) * CELL_H)
/* the image holds the cells twice: plain on top, highlighted below, so
 * hovering only moves a quad's rect and never redraws or uploads */
#define ATLAS_IMG_H (2 * ATLAS_H)
_Static_assert(ATLAS_W <= VKVR_ATLAS_MAX_W && ATLAS_IMG_H <= VKVR_ATLAS_MAX_H,
               "wheel atlas larger than the shared copy");

/* the floating quads of this frame, for the game's vrview window */
static struct vkvr_mirror_quad mirror[VKVR_MIRROR_MAX];
static uint32_t mirror_n;

static void mirror_add(uint32_t src, const XrCompositionLayerQuad *q)
{
    struct vkvr_mirror_quad *m;
    if (mirror_n >= VKVR_MIRROR_MAX)
        return;
    m = &mirror[mirror_n++];
    m->src = src;
    m->x = q->subImage.imageRect.offset.x;
    m->y = q->subImage.imageRect.offset.y;
    m->w = q->subImage.imageRect.extent.width;
    m->h = q->subImage.imageRect.extent.height;
    m->q[0] = q->pose.orientation.x, m->q[1] = q->pose.orientation.y;
    m->q[2] = q->pose.orientation.z, m->q[3] = q->pose.orientation.w;
    m->p[0] = q->pose.position.x, m->p[1] = q->pose.position.y, m->p[2] = q->pose.position.z;
    m->size_w = q->size.width;
    m->size_h = q->size.height;
}

static void mirror_publish(void)
{
    __atomic_add_fetch(&shm->mirror_seq, 1, __ATOMIC_ACQ_REL);
    shm->mirror_count = mirror_n;
    memcpy(shm->mirror, mirror, sizeof(mirror[0]) * mirror_n);
    __atomic_add_fetch(&shm->mirror_seq, 1, __ATOMIC_ACQ_REL);
}
#define ITEM_W_M 0.11f
static uint32_t max_layers = 16;
static XrSwapchain wheel_swapchain = XR_NULL_HANDLE;
static uint32_t wheel_count;
static XrSwapchainImageVulkan2KHR wheel_images[MAX_IMAGES];
static VkBuffer wheel_buf;
static VkDeviceMemory wheel_mem;
static uint32_t *wheel_px;
static int wheel_open, wheel_was_held, wheel_sel = -1, wheel_drawn = -2;
static XrPosef wheel_pose;
static int wheel_hand = 1;        /* the hand picking from the open ring */
/* The backpack: either hand reaches over either shoulder, takes hold with
 * its grip and pulls it to the front: Sven Co-op's inventory opens. */
static int pack_hand = -1;        /* hand holding the backpack, or -1 */
static int pack_out;              /* ...pulled round to the front */
static uint32_t raw_buttons;      /* the controllers, before the backpack */
static const uint32_t grip_bit[2] = {VKVR_BTN_FLASHLIGHT, VKVR_BTN_WHEEL};
/* the weapon list the atlas was last drawn from */
static struct vkvr_icon wheel_icons[VKVR_WHEEL_MAX > VKVR_SLOTS ? VKVR_WHEEL_MAX : VKVR_SLOTS];
static uint32_t wheel_n, wheel_list, wheel_seq_seen;
static int wheel_entries(void) { return wheel_n ? (int)wheel_n : VKVR_SLOTS; }

/* Copy the game's weapon list (seqlock) to draw the atlas from. */
static void wheel_snapshot(void)
{
    uint32_t seq, n;
    do {
        seq = __atomic_load_n(&shm->wheel_seq, __ATOMIC_ACQUIRE);
        n = shm->wheel_count;
        if (n > VKVR_WHEEL_MAX)
            n = 0;
        memcpy(wheel_icons, shm->wheel_icon, sizeof(struct vkvr_icon) * n);
    } while ((seq & 1) || seq != __atomic_load_n(&shm->wheel_seq, __ATOMIC_ACQUIRE));
    wheel_n = n;
    wheel_list = n ? seq : 0;
    wheel_seq_seen = seq;
    if (!n) /* numbered slots */
        memset(wheel_icons, 0, sizeof(wheel_icons));
}
static struct { const char *name; uint32_t bit; XrAction a; } btn[] = {
    {"attack", VKVR_BTN_ATTACK, 0},
    {"attack2", VKVR_BTN_ATTACK2, 0},
    {"jump", VKVR_BTN_JUMP, 0},
    {"duck", VKVR_BTN_DUCK, 0},
    {"use", VKVR_BTN_USE, 0},
    {"reload", VKVR_BTN_RELOAD, 0},
    {"flashlight", VKVR_BTN_FLASHLIGHT, 0},
    {"recenter", VKVR_BTN_RECENTER, 0},
    {"weapon_wheel", VKVR_BTN_WHEEL, 0},
};
#define NBTN (sizeof(btn) / sizeof(btn[0]))
static VkImage frame_img[VKVR_IMAGES];
static VkDeviceMemory frame_mem[VKVR_IMAGES];
static XrSwapchain swapchain = XR_NULL_HANDLE;
static uint32_t swap_count;
static XrSwapchainImageVulkan2KHR swap_images[MAX_IMAGES];
static VkFormat swap_format;
static int have_frame; /* at least one frame published since connect */

/* ---------------------------------------------------------------- OpenXR */

static void create_instance(void)
{
    const char *exts[] = {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME};
    XrInstanceCreateInfo ci = {XR_TYPE_INSTANCE_CREATE_INFO};
    XrSystemGetInfo sgi = {XR_TYPE_SYSTEM_GET_INFO};
    XrInstanceProperties ip = {XR_TYPE_INSTANCE_PROPERTIES};
    XrSystemProperties sp = {XR_TYPE_SYSTEM_PROPERTIES};

    strcpy(ci.applicationInfo.applicationName, "vkvr-bridge");
    ci.applicationInfo.applicationVersion = 2;
    strcpy(ci.applicationInfo.engineName, "vkskeleton");
    ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    ci.enabledExtensionCount = 1;
    ci.enabledExtensionNames = exts;
    if (XR_FAILED(xrCreateInstance(&ci, &instance)))
        die("xrCreateInstance failed: is an OpenXR runtime active (SteamVR "
            "set as the OpenXR runtime / WiVRn server running)? On Linux, "
            "XR_RUNTIME_JSON selects one explicitly.");
    xrGetInstanceProperties(instance, &ip);
    printf("runtime: %s\n", ip.runtimeName);
    sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (XR_FAILED(xrGetSystem(instance, &sgi, &system_id)))
        die("no headset found (is it connected and seen by SteamVR / WiVRn?)");
    xrGetSystemProperties(instance, system_id, &sp);
    max_layers = sp.graphicsProperties.maxLayerCount;
    printf("system: %s (max %u layers)\n", sp.systemName, max_layers);
}

static void load_export_fn(void)
{
    p_vkGetMemoryFdKHR =
        (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(vk_device, "vkGetMemoryFdKHR");
    if (!p_vkGetMemoryFdKHR)
        die("vkGetMemoryFdKHR unavailable");
}

static void create_vulkan(void)
{
    static const char *dev_exts[] = {EXT_MEMORY_EXTENSION};
    PFN_xrGetVulkanGraphicsRequirements2KHR get_reqs;
    PFN_xrCreateVulkanInstanceKHR create_vk_instance;
    PFN_xrGetVulkanGraphicsDevice2KHR get_vk_device;
    PFN_xrCreateVulkanDeviceKHR create_vk_device;
    XrGraphicsRequirementsVulkan2KHR reqs = {
        XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    VkInstanceCreateInfo vici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    XrVulkanInstanceCreateInfoKHR xvici = {XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    XrVulkanGraphicsDeviceGetInfoKHR gdgi = {
        XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    XrVulkanDeviceCreateInfoKHR xdci = {XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
    VkQueueFamilyProperties qf[16];
    uint32_t nqf = 16, i;
    VkResult vr;
    VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandBufferAllocateInfo cbai = {
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};

    XR_CHECK(xrGetInstanceProcAddr(instance, "xrGetVulkanGraphicsRequirements2KHR",
                                   (PFN_xrVoidFunction *)&get_reqs));
    XR_CHECK(xrGetInstanceProcAddr(instance, "xrCreateVulkanInstanceKHR",
                                   (PFN_xrVoidFunction *)&create_vk_instance));
    XR_CHECK(xrGetInstanceProcAddr(instance, "xrGetVulkanGraphicsDevice2KHR",
                                   (PFN_xrVoidFunction *)&get_vk_device));
    XR_CHECK(xrGetInstanceProcAddr(instance, "xrCreateVulkanDeviceKHR",
                                   (PFN_xrVoidFunction *)&create_vk_device));
    XR_CHECK(get_reqs(instance, system_id, &reqs));

    app.pApplicationName = "vkvr-bridge";
    app.apiVersion = VK_API_VERSION_1_1;
    vici.pApplicationInfo = &app;
    xvici.systemId = system_id;
    xvici.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    xvici.vulkanCreateInfo = &vici;
    XR_CHECK(create_vk_instance(instance, &xvici, &vk_instance, &vr));
    if (vr != VK_SUCCESS)
        die("vkCreateInstance (via OpenXR) failed (%d)", (int)vr);
    gdgi.systemId = system_id;
    gdgi.vulkanInstance = vk_instance;
    if (XR_FAILED(get_vk_device(instance, &gdgi, &vk_physdev)) || !vk_physdev) {
        /* SteamVR finds the GPU through the headset's EDID and fails with
         * its "null" test driver (no display).  Use the discrete GPU then. */
        VkPhysicalDevice devs[8];
        VkPhysicalDeviceProperties props;
        uint32_t ndev = 8, k;
        VK_CHECK(vkEnumeratePhysicalDevices(vk_instance, &ndev, devs));
        if (!ndev)
            die("the runtime named no Vulkan device and there is none");
        vk_physdev = devs[0];
        for (k = 0; k < ndev; k++) {
            vkGetPhysicalDeviceProperties(devs[k], &props);
            if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                vk_physdev = devs[k];
                break;
            }
        }
        vkGetPhysicalDeviceProperties(vk_physdev, &props);
        printf("warning: the runtime did not name a Vulkan device; using %s\n",
               props.deviceName);
    }

    vkGetPhysicalDeviceQueueFamilyProperties(vk_physdev, &nqf, qf);
    vk_queue_family = ~0u;
    for (i = 0; i < nqf; i++)
        if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            vk_queue_family = i;
            break;
        }
    if (vk_queue_family == ~0u)
        die("no graphics queue");
    qci.queueFamilyIndex = vk_queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dev_exts;
    xdci.systemId = system_id;
    xdci.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    xdci.vulkanPhysicalDevice = vk_physdev;
    xdci.vulkanCreateInfo = &dci;
    XR_CHECK(create_vk_device(instance, &xdci, &vk_device, &vr));
    if (vr != VK_SUCCESS)
        die("vkCreateDevice (via OpenXR) failed (%d)", (int)vr);
    vkGetDeviceQueue(vk_device, vk_queue_family, 0, &vk_queue);
    load_export_fn();

    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = vk_queue_family;
    VK_CHECK(vkCreateCommandPool(vk_device, &cpci, NULL, &cmd_pool));
    cbai.commandPool = cmd_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VK_CHECK(vkAllocateCommandBuffers(vk_device, &cbai, &cmd));
    VK_CHECK(vkCreateFence(vk_device, &fci, NULL, &fence));
}

static XrAction make_action(const char *name, XrActionType type)
{
    XrActionCreateInfo ci = {XR_TYPE_ACTION_CREATE_INFO};
    XrAction a;
    strcpy(ci.actionName, name);
    strcpy(ci.localizedActionName, name);
    ci.actionType = type;
    XR_CHECK(xrCreateAction(action_set, &ci, &a));
    return a;
}

static XrPath path(const char *str)
{
    XrPath p;
    XR_CHECK(xrStringToPath(instance, str, &p));
    return p;
}

/* Touch controller bindings: left stick moves, right stick turns, see btn[]. */
/* Suggested bindings per controller.  Touch is the reference layout (see
 * README); SteamVR users mostly have Index or Vive wands, which get their
 * own bindings instead of relying on the runtime's remapping.  Actions are
 * named: "move", "turn", the btn[] names, "left_aim", "right_aim". */
struct xr_bind { const char *action, *path; };
#define L_ "/user/hand/left/input/"
#define R_ "/user/hand/right/input/"
#define AIMS {"left_aim", L_ "aim/pose"}, {"right_aim", R_ "aim/pose"}, \
    {"left_haptic", "/user/hand/left/output/haptic"}, \
    {"right_haptic", "/user/hand/right/output/haptic"}
static const struct xr_bind bind_touch[] = {
    {"move", L_ "thumbstick"}, {"turn", R_ "thumbstick"},
    {"attack", R_ "trigger/value"}, {"attack2", L_ "trigger/value"},
    {"jump", R_ "a/click"}, {"duck", R_ "b/click"},
    {"use", L_ "x/click"}, {"reload", L_ "y/click"},
    {"flashlight", L_ "squeeze/value"}, {"recenter", R_ "thumbstick/click"},
    {"weapon_wheel", R_ "squeeze/value"}, AIMS,
};
static const struct xr_bind bind_index[] = {
    {"move", L_ "thumbstick"}, {"turn", R_ "thumbstick"},
    {"attack", R_ "trigger/value"}, {"attack2", L_ "trigger/value"},
    {"jump", R_ "a/click"}, {"duck", R_ "b/click"},
    {"use", L_ "a/click"}, {"reload", L_ "b/click"},
    {"flashlight", L_ "squeeze/value"}, {"recenter", R_ "thumbstick/click"},
    {"weapon_wheel", R_ "squeeze/value"}, AIMS,
};
static const struct xr_bind bind_vive[] = { /* trackpads instead of sticks */
    {"move", L_ "trackpad"}, {"turn", R_ "trackpad"},
    {"attack", R_ "trigger/value"}, {"attack2", L_ "trigger/value"},
    {"jump", R_ "trackpad/click"}, {"duck", R_ "menu/click"},
    {"use", L_ "trackpad/click"}, {"reload", L_ "menu/click"},
    {"flashlight", L_ "squeeze/click"}, {"weapon_wheel", R_ "squeeze/click"},
    AIMS,
};
static const struct xr_bind bind_wmr[] = {
    {"move", L_ "thumbstick"}, {"turn", R_ "thumbstick"},
    {"attack", R_ "trigger/value"}, {"attack2", L_ "trigger/value"},
    {"jump", R_ "trackpad/click"}, {"duck", R_ "menu/click"},
    {"use", L_ "trackpad/click"}, {"reload", L_ "menu/click"},
    {"flashlight", L_ "squeeze/click"}, {"recenter", R_ "thumbstick/click"},
    {"weapon_wheel", R_ "squeeze/click"}, AIMS,
};
static const struct xr_bind bind_simple[] = {
    {"attack", R_ "select/click"}, {"attack2", L_ "select/click"},
    {"use", L_ "menu/click"}, {"weapon_wheel", R_ "menu/click"}, AIMS,
};
#undef L_
#undef R_
#undef AIMS
static const struct {
    const char *profile;
    const struct xr_bind *b;
    uint32_t n;
} xr_profiles[] = {
#define P_(name, tab) {"/interaction_profiles/" name, tab, sizeof(tab) / sizeof(tab[0])}
    P_("oculus/touch_controller", bind_touch),
    P_("valve/index_controller", bind_index),
    P_("htc/vive_controller", bind_vive),
    P_("microsoft/motion_controller", bind_wmr),
    P_("khr/simple_controller", bind_simple),
#undef P_
};

static XrAction action_by_name(const char *name)
{
    uint32_t i;
    if (!strcmp(name, "move")) return act_move;
    if (!strcmp(name, "turn")) return act_turn;
    if (!strcmp(name, "left_aim")) return act_aim[0];
    if (!strcmp(name, "right_aim")) return act_aim[1];
    if (!strcmp(name, "left_haptic")) return act_haptic[0];
    if (!strcmp(name, "right_haptic")) return act_haptic[1];
    for (i = 0; i < NBTN; i++)
        if (!strcmp(name, btn[i].name))
            return btn[i].a;
    die("unknown action %s", name);
    return XR_NULL_HANDLE;
}

static void create_actions(void)
{
    XrActionSetCreateInfo asci = {XR_TYPE_ACTION_SET_CREATE_INFO};
    XrSessionActionSetsAttachInfo ai = {XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    uint32_t i, k, accepted = 0;

    strcpy(asci.actionSetName, "gameplay");
    strcpy(asci.localizedActionSetName, "Gameplay");
    XR_CHECK(xrCreateActionSet(instance, &asci, &action_set));
    act_move = make_action("move", XR_ACTION_TYPE_VECTOR2F_INPUT);
    act_turn = make_action("turn", XR_ACTION_TYPE_VECTOR2F_INPUT);
    for (i = 0; i < NBTN; i++)
        btn[i].a = make_action(btn[i].name, XR_ACTION_TYPE_BOOLEAN_INPUT);
    act_aim[0] = make_action("left_aim", XR_ACTION_TYPE_POSE_INPUT);
    act_aim[1] = make_action("right_aim", XR_ACTION_TYPE_POSE_INPUT);
    act_haptic[0] = make_action("left_haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT);
    act_haptic[1] = make_action("right_haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT);

    for (k = 0; k < sizeof(xr_profiles) / sizeof(xr_profiles[0]); k++) {
        XrInteractionProfileSuggestedBinding sb = {
            XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        XrActionSuggestedBinding b[32];
        XrResult r;
        uint32_t n = xr_profiles[k].n;
        for (i = 0; i < n && i < 32; i++) {
            b[i].action = action_by_name(xr_profiles[k].b[i].action);
            b[i].binding = path(xr_profiles[k].b[i].path);
        }
        sb.interactionProfile = path(xr_profiles[k].profile);
        sb.countSuggestedBindings = n;
        sb.suggestedBindings = b;
        r = xrSuggestInteractionProfileBindings(instance, &sb);
        if (XR_SUCCEEDED(r))
            accepted++;
        else
            printf("bindings for %s not accepted (%d)\n", xr_profiles[k].profile, (int)r);
    }
    if (!accepted)
        die("the runtime accepted no controller bindings");
    ai.countActionSets = 1;
    ai.actionSets = &action_set;
    XR_CHECK(xrAttachSessionActionSets(session, &ai));
    for (i = 0; i < 2; i++) {
        XrActionSpaceCreateInfo sci = {XR_TYPE_ACTION_SPACE_CREATE_INFO};
        sci.action = act_aim[i];
        sci.poseInActionSpace.orientation.w = 1.0f;
        XR_CHECK(xrCreateActionSpace(session, &sci, &aim_space[i]));
    }
}

/* Buzz a controller (0 left, 1 right). */
static void buzz(int hand, float amplitude, float seconds)
{
    XrHapticActionInfo hi = {XR_TYPE_HAPTIC_ACTION_INFO};
    XrHapticVibration v = {XR_TYPE_HAPTIC_VIBRATION};

    if (headless || !session_running || act_haptic[hand] == XR_NULL_HANDLE)
        return;
    hi.action = act_haptic[hand];
    v.amplitude = fminf(1.0f, fmaxf(0.0f, amplitude));
    v.duration = (XrDuration)(fmaxf(seconds, 0.005f) * 1e9f);
    v.frequency = XR_FREQUENCY_UNSPECIFIED;
    xrApplyHapticFeedback(session, &hi, (const XrHapticBaseHeader *)&v);
}

/* Buzzes the game asked for (shots, damage, two-handed grip). */
static void haptics_update(void)
{
    static uint32_t seen[2];
    int i;
    if (!shm)
        return;
    for (i = 0; i < 2; i++) {
        uint32_t seq = __atomic_load_n(&shm->haptic[i].seq, __ATOMIC_ACQUIRE);
        if (seq != seen[i]) {
            seen[i] = seq;
            buzz(i, shm->haptic[i].amplitude, shm->haptic[i].seconds);
        }
    }
}

/* Is the hand over the shoulder: close to the head and behind it (more
 * than 110 degrees from where the head faces), not down at the hip?
 * Reaching there and gripping takes the melee weapon off your back. */
/* The head lamp's spot on top of the head (game/vkvr_gestures.c
 * gest_at_head, same numbers): never the backpack. */
static int lamp_spot(XrPosef head, XrVector3f hand)
{
    float dx = hand.x - head.position.x, dy = hand.y - head.position.y;
    float dz = hand.z - head.position.z;

    return dy > 0.03f && dy < 0.35f && dx * dx + dz * dz < 0.18f * 0.18f;
}

/* How far the hand is ahead of the head, along its facing on the floor. */
static float ahead_of(XrPosef head, XrVector3f hand)
{
    XrQuaternionf q = head.orientation;
    float fx = -(2.0f * (q.x * q.z + q.w * q.y)); /* forward (-Z) on the floor */
    float fz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
    float fl = sqrtf(fx * fx + fz * fz);

    if (fl < 1e-3f)
        return 0.0f;
    return ((hand.x - head.position.x) * fx + (hand.z - head.position.z) * fz) / fl;
}

/* Behind either shoulder, where a backpack's top is. */
static int over_shoulder(XrPosef head, XrVector3f hand)
{
    float dx = hand.x - head.position.x, dy = hand.y - head.position.y;
    float dz = hand.z - head.position.z, hl = sqrtf(dx * dx + dz * dz);

    if (dx * dx + dy * dy + dz * dz > 0.45f * 0.45f || dy < -0.25f || hl < 0.05f ||
        lamp_spot(head, hand))
        return 0;
    return ahead_of(head, hand) / hl < -0.34f;
}

/* The right hip, where the crowbar hangs: 35-95 cm below the eyes (standing
 * or sitting), to the right of the head's middle, not far ahead of it. */
static int at_hip(XrPosef head, XrVector3f hand)
{
    XrQuaternionf q = head.orientation;
    float fx = -(2.0f * (q.x * q.z + q.w * q.y)), fz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
    float fl = sqrtf(fx * fx + fz * fz);
    float dx = hand.x - head.position.x, dy = hand.y - head.position.y;
    float dz = hand.z - head.position.z, right, ahead;

    if (fl < 1e-3f || dy > -0.35f || dy < -0.95f)
        return 0;
    ahead = (dx * fx + dz * fz) / fl;
    right = (dx * -fz + dz * fx) / fl; /* forward turned 90 degrees clockwise */
    return right > 0.08f && right < 0.45f && ahead > -0.30f && ahead < 0.20f;
}

#define PACK_OPEN_M 0.05f /* pulled this far in front of the head: open */

static void wheel_open_at(int h, XrPosef head)
{
    wheel_open = 1;
    wheel_hand = h;
    wheel_pose.position = hand_pose[h].position;
    wheel_pose.orientation = head.orientation;
    wheel_sel = -1;
}

/* The backpack: a grip pressed with that hand behind a shoulder takes hold
 * (a buzz says when a hand is there); pulled round to the front, it is out:
 * VKVR_BTN_PACK until the grip lets go (the game opens or closes Sven
 * Co-op's inventory on it).  Let go before that: nothing.  A grip holding
 * the backpack does not reach the game. */
static uint32_t backpack_buttons(uint32_t buttons, XrPosef head)
{
    static uint32_t prev;
    static int was_in[2], was_hip, melee;
    uint32_t pressed = buttons & ~prev;
    int h, hip = hand_ok[1] && at_hip(head, hand_pose[1].position);

    prev = buttons;
    /* the crowbar on the right hip: grip there draws it (VKVR_BTN_MELEE
     * while held; the game puts the gun back on release) */
    if (hip && !was_hip && !(buttons & VKVR_BTN_WHEEL))
        buzz(1, 0.2f, 0.02f);
    was_hip = hip;
    if ((pressed & VKVR_BTN_WHEEL) && hip && !wheel_open && pack_hand < 0)
        melee = 1;
    if (!(buttons & VKVR_BTN_WHEEL))
        melee = 0;
    if (melee)
        return (buttons & ~VKVR_BTN_WHEEL) | VKVR_BTN_MELEE;
    for (h = 0; h < 2; h++) {
        int in = hand_ok[h] && over_shoulder(head, hand_pose[h].position);
        if (in && !was_in[h] && !(buttons & grip_bit[h]))
            buzz(h, 0.35f, 0.03f);
        was_in[h] = in;
        if ((pressed & grip_bit[h]) && in && !wheel_open && pack_hand < 0) {
            pack_hand = h;
            buzz(h, 0.5f, 0.04f);
        }
    }
    if (pack_hand >= 0) {
        if (!(buttons & grip_bit[pack_hand])) {
            pack_hand = -1;
            pack_out = 0;
        } else if (!pack_out && hand_ok[pack_hand] &&
                   ahead_of(head, hand_pose[pack_hand].position) > PACK_OPEN_M) {
            pack_out = 1;
            buzz(pack_hand, 0.4f, 0.05f);
        }
    }
    if (pack_hand >= 0)
        buttons &= ~grip_bit[pack_hand];
    if (pack_out)
        buttons |= VKVR_BTN_PACK;
    return buttons;
}

/* The menu pointer: a white dot with a dark rim, premultiplied RGBA. */
static void cursor_draw(uint32_t *px)
{
    int x, y;

    for (y = 0; y < CURSOR_SIZE; y++)
        for (x = 0; x < CURSOR_SIZE; x++) {
            float u = (x + 0.5f) / CURSOR_SIZE * 2.0f - 1.0f;
            float v = (y + 0.5f) / CURSOR_SIZE * 2.0f - 1.0f;
            float r = sqrtf(u * u + v * v);
            float a = fminf(1.0f, fmaxf(0.0f, (1.0f - r) * CURSOR_SIZE * 0.5f)); /* edge */
            float c = r < 0.6f ? 1.0f : 0.1f;                                    /* rim */
            uint32_t g = (uint32_t)(c * a * 255.0f + 0.5f), al = (uint32_t)(a * 255.0f + 0.5f);
            px[y * CURSOR_SIZE + x] = g | g << 8 | g << 16 | al << 24;
        }
}

/* The vignette image: VIGNETTE_LEVELS squares stacked, black, alpha rising
 * from clear (inside ~30 degrees) to the level's strength (beyond ~55). */
static void vignette_draw(uint32_t *px)
{
    const float half = VIGNETTE_QUAD_M * 0.5f;
    const float r0 = tanf(30.0f * (float)M_PI / 180.0f);
    const float r1 = tanf(55.0f * (float)M_PI / 180.0f);
    int l, x, y;

    for (l = 0; l < VIGNETTE_LEVELS; l++) {
        float strength = (float)(l + 1) / VIGNETTE_LEVELS;
        for (y = 0; y < VIGNETTE_SIZE; y++)
            for (x = 0; x < VIGNETTE_SIZE; x++) {
                float u = ((x + 0.5f) / VIGNETTE_SIZE * 2.0f - 1.0f) * half;
                float v = ((y + 0.5f) / VIGNETTE_SIZE * 2.0f - 1.0f) * half;
                float t = (sqrtf(u * u + v * v) - r0) / (r1 - r0), a;
                t = fminf(1.0f, fmaxf(0.0f, t));
                a = t * t * (3.0f - 2.0f * t) * strength; /* smoothstep */
                /* premultiplied black: only alpha (byte 3, RGBA) */
                px[(size_t)(l * VIGNETTE_SIZE + y) * VIGNETTE_SIZE + x] =
                    (uint32_t)(a * 255.0f + 0.5f) << 24;
            }
    }
}

/* Per-eye render size: the runtime's recommendation, scaled. */
static void choose_eye_size(void)
{
    XrViewConfigurationView v[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW},
                                    {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    uint32_t n = 0;
    const char *e = getenv("VKVR_RES_SCALE");
    float scale = e ? strtof(e, NULL) : 1.0f;

    XR_CHECK(xrEnumerateViewConfigurationViews(
        instance, system_id, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, v));
    if (n != 2)
        die("expected 2 views, runtime has %u", n);
    if (!(scale >= 0.25f && scale <= 2.0f))
        scale = 1.0f;
    eye_w = (uint32_t)(v[0].recommendedImageRectWidth * scale) & ~1u;
    eye_h = (uint32_t)(v[0].recommendedImageRectHeight * scale) & ~1u;
    if (eye_w > v[0].maxImageRectWidth) eye_w = v[0].maxImageRectWidth;
    if (eye_h > v[0].maxImageRectHeight) eye_h = v[0].maxImageRectHeight;
    if (2 * eye_w > 8192) eye_w = 4096;
    if (eye_h > 8192) eye_h = 8192;
    printf("eye size %ux%u (recommended %ux%u, scale %.2f)\n", eye_w, eye_h,
           v[0].recommendedImageRectWidth, v[0].recommendedImageRectHeight,
           (double)scale);
}

static void create_session(void)
{
    XrGraphicsBindingVulkan2KHR binding = {XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
    XrSessionCreateInfo sci = {XR_TYPE_SESSION_CREATE_INFO};
    XrReferenceSpaceCreateInfo rsci = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO};

    binding.instance = vk_instance;
    binding.physicalDevice = vk_physdev;
    binding.device = vk_device;
    binding.queueFamilyIndex = vk_queue_family;
    sci.next = &binding;
    sci.systemId = system_id;
    XR_CHECK(xrCreateSession(instance, &sci, &session));
    rsci.poseInReferenceSpace.orientation.w = 1.0f;
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    XR_CHECK(xrCreateReferenceSpace(session, &rsci, &local_space));
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XR_CHECK(xrCreateReferenceSpace(session, &rsci, &view_space));
}

/* ------------------------------------------------------- game connection */

static uint32_t find_memory(uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties mp;
    uint32_t i;
    vkGetPhysicalDeviceMemoryProperties(vk_physdev, &mp);
    for (i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
            return i;
    die("no suitable memory type");
    return 0;
}

static void open_socket(void)
{
    struct sockaddr_un addr;
    socklen_t len = vkvr_socket_addr(&addr);

    listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listen_fd < 0)
        die("socket: %s", strerror(errno));
    if (bind(listen_fd, (struct sockaddr *)&addr, len) < 0 ||
        listen(listen_fd, 1) < 0)
        die("bind/listen @%s: %s (another vkvr-bridge running?)",
            addr.sun_path + 1, strerror(errno));
    printf("waiting for the game on @%s\n", addr.sun_path + 1);
}

static void disconnect_game(void)
{
    uint32_t i;

    if (client_fd >= 0) {
        close(client_fd);
        client_fd = -1;
        printf("game disconnected\n");
    }
    vkDeviceWaitIdle(vk_device);
    if (swapchain != XR_NULL_HANDLE) {
        xrDestroySwapchain(swapchain);
        swapchain = XR_NULL_HANDLE;
    }
    if (hud_swapchain != XR_NULL_HANDLE) {
        xrDestroySwapchain(hud_swapchain);
        hud_swapchain = XR_NULL_HANDLE;
    }
    if (chat_panel.sc != XR_NULL_HANDLE)
        xrDestroySwapchain(chat_panel.sc);
    if (vitals_panel.sc != XR_NULL_HANDLE)
        xrDestroySwapchain(vitals_panel.sc);
    if (label_panel.sc != XR_NULL_HANDLE)
        xrDestroySwapchain(label_panel.sc);
    memset(&chat_panel, 0, sizeof(chat_panel));
    memset(&vitals_panel, 0, sizeof(vitals_panel));
    memset(&label_panel, 0, sizeof(label_panel));
    if (wheel_swapchain != XR_NULL_HANDLE) {
        xrDestroySwapchain(wheel_swapchain);
        wheel_swapchain = XR_NULL_HANDLE;
    }
    if (vignette_swapchain != XR_NULL_HANDLE) {
        xrDestroySwapchain(vignette_swapchain);
        vignette_swapchain = XR_NULL_HANDLE;
    }
    if (cursor_swapchain != XR_NULL_HANDLE) {
        xrDestroySwapchain(cursor_swapchain);
        cursor_swapchain = XR_NULL_HANDLE;
    }
    menu_locked = cursor_shown = 0;
    wheel_open = 0;
    wheel_drawn = -2;
    hud_shown = 0;
    for (i = 0; i < VKVR_IMAGES; i++) {
        if (frame_img[i])
            vkDestroyImage(vk_device, frame_img[i], NULL);
        if (frame_mem[i])
            vkFreeMemory(vk_device, frame_mem[i], NULL);
        frame_img[i] = VK_NULL_HANDLE;
        frame_mem[i] = VK_NULL_HANDLE;
    }
    if (shm)
        munmap(shm, sizeof(*shm));
    if (shm_fd >= 0)
        close(shm_fd);
    shm_fd = -1;
    shm = NULL;
    have_frame = 0;
}

static void image_upload(XrSwapchain sc, XrSwapchainImageVulkan2KHR *imgs,
                         uint32_t w, uint32_t h);

/* Swapchain holding both eyes; R8G8B8A8 so vkCmdCopyImage can copy
 * the game's bytes unchanged (the game writes gamma-encoded values). */
static int create_game_swapchain(void)
{
    static const VkFormat pref[] = {VK_FORMAT_R8G8B8A8_SRGB,
                                    VK_FORMAT_R8G8B8A8_UNORM};
    XrSwapchainCreateInfo sci = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
    int64_t fmts[64];
    uint32_t n = 0, i, k;

    swap_format = VK_FORMAT_UNDEFINED;
    XR_CHECK(xrEnumerateSwapchainFormats(session, 64, &n, fmts));
    for (k = 0; k < 2 && swap_format == VK_FORMAT_UNDEFINED; k++)
        for (i = 0; i < n; i++)
            if (fmts[i] == pref[k])
                swap_format = pref[k];
    if (swap_format == VK_FORMAT_UNDEFINED) {
        /* shortcut: only R8G8B8A8 swapchains (raw copy); add a blit path if a
         * runtime offers only BGRA */
        fprintf(stderr, "vkvr-bridge: runtime offers no R8G8B8A8 swapchain\n");
        return 0;
    }
    sci.usageFlags = XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT |
                     XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    sci.format = swap_format;
    sci.sampleCount = 1;
    sci.width = 2 * eye_w;
    sci.height = eye_h;
    sci.faceCount = 1;
    sci.arraySize = 1;
    sci.mipCount = 1;
    XR_CHECK(xrCreateSwapchain(session, &sci, &swapchain));
    for (i = 0; i < MAX_IMAGES; i++)
        swap_images[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
    XR_CHECK(xrEnumerateSwapchainImages(swapchain, MAX_IMAGES, &swap_count,
                                        (XrSwapchainImageBaseHeader *)swap_images));
    sci.width = hud_w;
    sci.height = hud_h;
    XR_CHECK(xrCreateSwapchain(session, &sci, &hud_swapchain));
    for (i = 0; i < MAX_IMAGES; i++)
        hud_images[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
    XR_CHECK(xrEnumerateSwapchainImages(hud_swapchain, MAX_IMAGES, &hud_count,
                                        (XrSwapchainImageBaseHeader *)hud_images));
    for (k = 0; k < 3; k++) {
        wrist_t *c = k == 2 ? &label_panel : k ? &vitals_panel : &chat_panel;
        sci.width = VKVR_PANEL_W;
        sci.height = VKVR_PANEL_H;
        XR_CHECK(xrCreateSwapchain(session, &sci, &c->sc));
        for (i = 0; i < MAX_IMAGES; i++)
            c->img[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
        XR_CHECK(xrEnumerateSwapchainImages(c->sc, MAX_IMAGES, &c->count,
                                            (XrSwapchainImageBaseHeader *)c->img));
    }
    sci.width = ATLAS_W;
    sci.height = ATLAS_IMG_H;
    XR_CHECK(xrCreateSwapchain(session, &sci, &wheel_swapchain));
    for (i = 0; i < MAX_IMAGES; i++)
        wheel_images[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
    XR_CHECK(xrEnumerateSwapchainImages(wheel_swapchain, MAX_IMAGES, &wheel_count,
                                        (XrSwapchainImageBaseHeader *)wheel_images));
    if (vignette_max > 0.0f) {
        sci.width = VIGNETTE_SIZE;
        sci.height = VIGNETTE_SIZE * VIGNETTE_LEVELS;
        XR_CHECK(xrCreateSwapchain(session, &sci, &vignette_swapchain));
        for (i = 0; i < MAX_IMAGES; i++)
            vignette_images[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
        XR_CHECK(xrEnumerateSwapchainImages(vignette_swapchain, MAX_IMAGES, &vignette_count,
                                            (XrSwapchainImageBaseHeader *)vignette_images));
        vignette_draw(wheel_px);
        image_upload(vignette_swapchain, vignette_images, VIGNETTE_SIZE,
                     VIGNETTE_SIZE * VIGNETTE_LEVELS);
        wheel_drawn = -2; /* wheel_px was borrowed: redraw the wheel */
    }
    sci.width = sci.height = CURSOR_SIZE;
    XR_CHECK(xrCreateSwapchain(session, &sci, &cursor_swapchain));
    for (i = 0; i < MAX_IMAGES; i++)
        cursor_images[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
    XR_CHECK(xrEnumerateSwapchainImages(cursor_swapchain, MAX_IMAGES, &cursor_count,
                                        (XrSwapchainImageBaseHeader *)cursor_images));
    cursor_draw(wheel_px);
    image_upload(cursor_swapchain, cursor_images, CURSOR_SIZE, CURSOR_SIZE);
    wheel_drawn = -2;
    return 1;
}

static int headless_prepare(void);

/* A number setting from the environment: `def` when unset or out of range */
static float env_float(const char *name, float def, float lo, float hi)
{
    const char *v = getenv(name);
    char *end;
    float f;

    if (!v || !*v)
        return def;
    f = strtof(v, &end);
    return end != v && f >= lo && f <= hi ? f : def;
}

/* Create the shm and the frame images, export them and send vkvr_setup
 * with the handles as SCM_RIGHTS fds. */
static int send_setup(void)
{
    struct vkvr_setup su = {0};
    VkPhysicalDeviceIDProperties idp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 pp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    uint32_t i;
    int ok;
    int fds[1 + VKVR_IMAGES];
    char cbuf[CMSG_SPACE(sizeof(fds))];
    struct iovec iov = {&su, sizeof(su)};
    struct msghdr msg = {0};
    struct cmsghdr *cm;

    shm_fd = memfd_create("vkvr-shm", MFD_CLOEXEC);
    if (shm_fd < 0 || ftruncate(shm_fd, sizeof(*shm)) < 0)
        return 0;
    shm = mmap(NULL, sizeof(*shm), PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (shm == MAP_FAILED) {
        shm = NULL;
        return 0;
    }
    fds[0] = shm_fd;
    memset(shm, 0, sizeof(*shm));
    shm->magic = VKVR_MAGIC;
    shm->version = VKVR_VERSION;
    shm->in_use = VKVR_NONE;
    shm->smooth_turn = getenv("VKVR_SMOOTH_TURN") && *getenv("VKVR_SMOOTH_TURN") == '1';
    shm->snap_angle = 45.0f;
    shm->turn_speed = 120.0f;
    if (getenv("VKVR_SNAP_ANGLE") && strtof(getenv("VKVR_SNAP_ANGLE"), NULL) >= 5.0f)
        shm->snap_angle = fminf(180.0f, strtof(getenv("VKVR_SNAP_ANGLE"), NULL));
    if (getenv("VKVR_TURN_SPEED") && strtof(getenv("VKVR_TURN_SPEED"), NULL) >= 10.0f)
        shm->turn_speed = fminf(720.0f, strtof(getenv("VKVR_TURN_SPEED"), NULL));
    /* body gestures (Lambda1VR's ideas): real crouching, reaching out
     * with the left hand to use, crouch-jump, swinging melee weapons */
    shm->crouch_drop = env_float("VKVR_CROUCH", 0.30f, 0.0f, 1.5f);
    shm->height = env_float("VKVR_HEIGHT", 0.0f, -1.5f, 1.5f);
    shm->use_reach = env_float("VKVR_USE_REACH", 0.45f, 0.0f, 1.5f);
    shm->swing_speed = env_float("VKVR_SWING", 2.5f, 0.0f, 20.0f);
    shm->crouch_jump = env_float("VKVR_CROUCH_JUMP", 1.0f, 0.0f, 1.0f) >= 0.5f;
    shm->vm_offset[0] = 4.0f; /* right, up, back (GL eye space), game units */
    shm->vm_offset[1] = -6.0f;
    shm->vm_offset[2] = -10.0f;
    if (getenv("VKVR_VM_OFFSET"))
        sscanf(getenv("VKVR_VM_OFFSET"), "%f,%f,%f", &shm->vm_offset[0],
               &shm->vm_offset[1], &shm->vm_offset[2]);
    shm->latest = VKVR_NONE;

    for (i = 0; i < VKVR_IMAGES; i++) {
        VkExternalMemoryImageCreateInfo emi = {
            VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
        VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        VkMemoryRequirements mr;
        VkExportMemoryAllocateInfo emai = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
        VkMemoryDedicatedAllocateInfo dai = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};

        emi.handleTypes = EXT_MEMORY_HANDLE_TYPE;
        ici.pNext = &emi;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent.width = game_w;
        ici.extent.height = game_h;
        ici.extent.depth = 1;
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VK_CHECK(vkCreateImage(vk_device, &ici, NULL, &frame_img[i]));
        vkGetImageMemoryRequirements(vk_device, frame_img[i], &mr);
        emai.handleTypes = EXT_MEMORY_HANDLE_TYPE;
        dai.image = frame_img[i];
        emai.pNext = &dai;
        mai.pNext = &emai;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex =
            find_memory(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VK_CHECK(vkAllocateMemory(vk_device, &mai, NULL, &frame_mem[i]));
        VK_CHECK(vkBindImageMemory(vk_device, frame_img[i], frame_mem[i], 0));
        {
            VkMemoryGetFdInfoKHR gfi = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
            gfi.memory = frame_mem[i];
            gfi.handleType = EXT_MEMORY_HANDLE_TYPE;
            VK_CHECK(p_vkGetMemoryFdKHR(vk_device, &gfi, &fds[1 + i]));
        }
        su.mem_size[i] = (uint32_t)mr.size;
        su.mem_type_index[i] = mai.memoryTypeIndex;
    }

    pp.pNext = &idp;
    vkGetPhysicalDeviceProperties2(vk_physdev, &pp);
    su.magic = VKVR_MAGIC;
    su.version = VKVR_VERSION;
    su.width = game_w;
    su.height = game_h;
    su.eye_w = eye_w;
    su.eye_h = eye_h;
    su.hud_w = hud_w;
    su.hud_h = hud_h;
    su.format = VK_FORMAT_R8G8B8A8_UNORM;
    su.image_count = VKVR_IMAGES;
    memcpy(su.device_uuid, idp.deviceUUID, 16);

    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cbuf;
    msg.msg_controllen = sizeof(cbuf);
    cm = CMSG_FIRSTHDR(&msg);
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(sizeof(fds));
    memcpy(CMSG_DATA(cm), fds, sizeof(fds));
    ok = sendmsg(client_fd, &msg, MSG_NOSIGNAL) == (ssize_t)sizeof(su);
    for (i = 1; i < 1 + VKVR_IMAGES; i++)
        close(fds[i]); /* the game holds its own copies now */
    return ok;
}

/* Receive the game's hello once a client is connected (up to 2 s). */
static int read_hello(struct vkvr_hello *hello)
{
    struct timeval tv = {2, 0};
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return recv(client_fd, hello, sizeof(*hello), MSG_WAITALL) == (ssize_t)sizeof(*hello);
}

/* Accept the game (non-blocking) and finish the handshake. */
static void poll_game(void)
{
    struct vkvr_hello hello;

    if (!CLIENT_ON()) {
        int fd = accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0)
            return;
        client_fd = fd;
        /* the hello is sent right after connect */
        if (!read_hello(&hello) || hello.magic != VKVR_MAGIC ||
            hello.version != VKVR_VERSION || !hello.width || !hello.height ||
            hello.width > 8192 || hello.height > 8192) {
            fprintf(stderr, "vkvr-bridge: bad hello from game\n");
            disconnect_game();
            return;
        }
        hud_w = hello.width;
        hud_h = hello.height;
        game_w = 2 * eye_w > hud_w ? 2 * eye_w : hud_w;
        game_h = eye_h + hud_h;
        if (game_w > 8192 || game_h > 8192) {
            fprintf(stderr, "vkvr-bridge: frame %ux%u too large; lower "
                    "VKVR_RES_SCALE or the game resolution\n", game_w, game_h);
            disconnect_game();
            return;
        }
        if (!(headless ? headless_prepare() : create_game_swapchain()) ||
            !send_setup()) {
            disconnect_game();
            return;
        }
        fcntl(client_fd, F_SETFL, O_NONBLOCK);
        printf("game connected (pid %u): eyes %ux%u, HUD %ux%u\n", hello.pid,
               2 * eye_w, eye_h, hud_w, hud_h);
        fflush(stdout);
        return;
    }
    {
        char c;
        ssize_t n = recv(client_fd, &c, 1, MSG_DONTWAIT);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK))
            disconnect_game();
    }
}

static void write_pose(XrTime time)
{
    XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
    XrViewLocateInfo vli = {XR_TYPE_VIEW_LOCATE_INFO};
    XrViewState vs = {XR_TYPE_VIEW_STATE};
    XrView v[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    uint32_t n = 0;
    int e;

    if (!shm || XR_FAILED(xrLocateSpace(view_space, local_space, time, &loc)) ||
        !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))
        return;
    /* eye poses relative to the head */
    vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    vli.displayTime = time;
    vli.space = view_space;
    if (XR_FAILED(xrLocateViews(session, &vli, &vs, 2, &n, v)) || n != 2)
        return;
    {
        XrActiveActionSet as = {action_set, XR_NULL_PATH};
        XrActionsSyncInfo si = {XR_TYPE_ACTIONS_SYNC_INFO};
        XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO};
        XrActionStateVector2f v2 = {XR_TYPE_ACTION_STATE_VECTOR2F};
        XrActionStateBoolean bs = {XR_TYPE_ACTION_STATE_BOOLEAN};
        uint32_t i, buttons = 0;
        float mv[2] = {0, 0}, tn[2] = {0, 0};

        si.countActiveActionSets = 1;
        si.activeActionSets = &as;
        if (xrSyncActions(session, &si) == XR_SUCCESS) { /* not when unfocused */
            gi.action = act_move;
            if (XR_SUCCEEDED(xrGetActionStateVector2f(session, &gi, &v2)) && v2.isActive)
                mv[0] = v2.currentState.x, mv[1] = v2.currentState.y;
            gi.action = act_turn;
            if (XR_SUCCEEDED(xrGetActionStateVector2f(session, &gi, &v2)) && v2.isActive)
                tn[0] = v2.currentState.x, tn[1] = v2.currentState.y;
            for (i = 0; i < NBTN; i++) {
                gi.action = btn[i].a;
                if (XR_SUCCEEDED(xrGetActionStateBoolean(session, &gi, &bs)) &&
                    bs.isActive && bs.currentState)
                    buttons |= btn[i].bit;
            }
        }
        __atomic_add_fetch(&shm->pose_seq, 1, __ATOMIC_ACQ_REL);
        memcpy(shm->move, mv, sizeof(mv));
        memcpy(shm->turn, tn, sizeof(tn));
        stick_move = sqrtf(mv[0] * mv[0] + mv[1] * mv[1]);
        stick_turn = shm->smooth_turn ? fabsf(tn[0]) : 0.0f;
        for (i = 0; i < 2; i++) {
            XrSpaceLocation hl = {XR_TYPE_SPACE_LOCATION};
            hand_ok[i] = XR_SUCCEEDED(xrLocateSpace(aim_space[i], local_space, time, &hl)) &&
                         (hl.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) &&
                         (hl.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT);
            if (hand_ok[i])
                hand_pose[i] = hl.pose;
            shm->hand_valid[i] = (uint32_t)hand_ok[i];
            shm->hand_q[i][0] = hl.pose.orientation.x;
            shm->hand_q[i][1] = hl.pose.orientation.y;
            shm->hand_q[i][2] = hl.pose.orientation.z;
            shm->hand_q[i][3] = hl.pose.orientation.w;
            shm->hand_p[i][0] = hl.pose.position.x;
            shm->hand_p[i][1] = hl.pose.position.y;
            shm->hand_p[i][2] = hl.pose.position.z;
        }
        raw_buttons = buttons;
        buttons = backpack_buttons(buttons, loc.pose);
        shm->buttons = buttons;
        cur_buttons = buttons;
    }
    head_pose = loc.pose;
    head_ok = 1;
    for (e = 0; e < 2; e++) {
        shm->eye_q[e][0] = v[e].pose.orientation.x;
        shm->eye_q[e][1] = v[e].pose.orientation.y;
        shm->eye_q[e][2] = v[e].pose.orientation.z;
        shm->eye_q[e][3] = v[e].pose.orientation.w;
        shm->eye_p[e][0] = v[e].pose.position.x;
        shm->eye_p[e][1] = v[e].pose.position.y;
        shm->eye_p[e][2] = v[e].pose.position.z;
        shm->eye_tan[e][0] = tanf(v[e].fov.angleLeft);
        shm->eye_tan[e][1] = tanf(v[e].fov.angleRight);
        shm->eye_tan[e][2] = tanf(v[e].fov.angleDown);
        shm->eye_tan[e][3] = tanf(v[e].fov.angleUp);
    }
    shm->pose_q[0] = loc.pose.orientation.x;
    shm->pose_q[1] = loc.pose.orientation.y;
    shm->pose_q[2] = loc.pose.orientation.z;
    shm->pose_q[3] = loc.pose.orientation.w;
    shm->pose_p[0] = loc.pose.position.x;
    shm->pose_p[1] = loc.pose.position.y;
    shm->pose_p[2] = loc.pose.position.z;
    shm->pose_valid = 1;
    __atomic_add_fetch(&shm->pose_seq, 1, __ATOMIC_ACQ_REL);
}

static void barrier(VkImage img, VkImageLayout from, VkImageLayout to,
                    uint32_t src_family, uint32_t dst_family,
                    VkAccessFlags sa, VkAccessFlags da,
                    VkPipelineStageFlags ss, VkPipelineStageFlags ds)
{
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = from;
    b.newLayout = to;
    b.srcAccessMask = sa;
    b.dstAccessMask = da;
    b.srcQueueFamilyIndex = src_family;
    b.dstQueueFamilyIndex = dst_family;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cmd, ss, ds, 0, 0, NULL, 0, NULL, 1, &b);
}

/* Copy the game's newest frame into the swapchain.  Returns 1 and fills the
 * pose/fov the frame was rendered with if there is a frame to show. */
static int copy_latest_frame(XrPosef pose[2], XrFovf fov[2])
{
    XrSwapchainImageAcquireInfo ai = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    VkImageCopy region = {0};
    uint32_t latest, seq, idx;
    float q[4], p[3], eq[2][4], ep[2][3], tan[2][4];
    uint32_t has_hud = 0, hidx = 0;
    int e;

    if (!shm || swapchain == XR_NULL_HANDLE)
        return 0;
    /* claim the newest image: set in_use, then confirm it is still newest */
    do {
        latest = __atomic_load_n(&shm->latest, __ATOMIC_ACQUIRE);
        if (latest >= VKVR_IMAGES)
            return have_frame;
        __atomic_store_n(&shm->in_use, latest, __ATOMIC_RELEASE);
    } while (__atomic_load_n(&shm->latest, __ATOMIC_ACQUIRE) != latest);
    do {
        seq = __atomic_load_n(&shm->frame_seq, __ATOMIC_ACQUIRE);
        memcpy(q, shm->frame_q, sizeof(q));
        memcpy(p, shm->frame_p, sizeof(p));
        memcpy(eq, shm->frame_eye_q, sizeof(eq));
        memcpy(ep, shm->frame_eye_p, sizeof(ep));
        memcpy(tan, shm->frame_eye_tan, sizeof(tan));
        has_hud = shm->frame_has_hud;
    } while ((seq & 1) || seq != __atomic_load_n(&shm->frame_seq, __ATOMIC_ACQUIRE));

    XR_CHECK(xrAcquireSwapchainImage(swapchain, &ai, &idx));
    wi.timeout = XR_INFINITE_DURATION;
    XR_CHECK(xrWaitSwapchainImage(swapchain, &wi));
    if (has_hud) {
        XR_CHECK(xrAcquireSwapchainImage(hud_swapchain, &ai, &hidx));
        XR_CHECK(xrWaitSwapchainImage(hud_swapchain, &wi));
    }
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkResetCommandBuffer(cmd, 0));
    VK_CHECK(vkBeginCommandBuffer(cmd, &bi));
    /* acquire the game's image from the external (game) side */
    barrier(frame_img[latest], VK_IMAGE_LAYOUT_GENERAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_EXTERNAL,
            vk_queue_family, 0, VK_ACCESS_TRANSFER_READ_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    barrier(swap_images[idx].image, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.srcSubresource.layerCount = 1;
    region.dstSubresource = region.srcSubresource;
    region.extent.width = 2 * eye_w;
    region.extent.height = eye_h;
    region.extent.depth = 1;
    vkCmdCopyImage(cmd, frame_img[latest], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   swap_images[idx].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &region);
    barrier(swap_images[idx].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    if (has_hud) {
        barrier(hud_images[hidx].image, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
                VK_QUEUE_FAMILY_IGNORED, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        region.srcOffset.y = (int32_t)eye_h;
        region.extent.width = hud_w;
        region.extent.height = hud_h;
        vkCmdCopyImage(cmd, frame_img[latest], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       hud_images[hidx].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1, &region);
        barrier(hud_images[hidx].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
                VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    }
    VK_CHECK(vkEndCommandBuffer(cmd));
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VK_CHECK(vkResetFences(vk_device, 1, &fence));
    VK_CHECK(vkQueueSubmit(vk_queue, 1, &si, fence));
    VK_CHECK(vkWaitForFences(vk_device, 1, &fence, VK_TRUE, UINT64_MAX));
    __atomic_store_n(&shm->in_use, VKVR_NONE, __ATOMIC_RELEASE);
    XR_CHECK(xrReleaseSwapchainImage(swapchain, &ri));
    if (has_hud) {
        XR_CHECK(xrReleaseSwapchainImage(hud_swapchain, &ri));
    }
    hud_shown = (int)has_hud;

    /* eye pose = head pose * eye pose relative to the head */
    for (e = 0; e < 2; e++) {
        const float *b = eq[e], *v = ep[e];
        float t[3], r[3];
        pose[e].orientation.x = q[3]*b[0] + q[0]*b[3] + q[1]*b[2] - q[2]*b[1];
        pose[e].orientation.y = q[3]*b[1] - q[0]*b[2] + q[1]*b[3] + q[2]*b[0];
        pose[e].orientation.z = q[3]*b[2] + q[0]*b[1] - q[1]*b[0] + q[2]*b[3];
        pose[e].orientation.w = q[3]*b[3] - q[0]*b[0] - q[1]*b[1] - q[2]*b[2];
        /* rotate v by q: v + 2w(u x v) + 2u x (u x v) */
        t[0] = 2.0f * (q[1]*v[2] - q[2]*v[1]);
        t[1] = 2.0f * (q[2]*v[0] - q[0]*v[2]);
        t[2] = 2.0f * (q[0]*v[1] - q[1]*v[0]);
        r[0] = v[0] + q[3]*t[0] + (q[1]*t[2] - q[2]*t[1]);
        r[1] = v[1] + q[3]*t[1] + (q[2]*t[0] - q[0]*t[2]);
        r[2] = v[2] + q[3]*t[2] + (q[0]*t[1] - q[1]*t[0]);
        pose[e].position.x = p[0] + r[0];
        pose[e].position.y = p[1] + r[1];
        pose[e].position.z = p[2] + r[2];
        fov[e].angleLeft = atanf(tan[e][0]);
        fov[e].angleRight = atanf(tan[e][1]);
        fov[e].angleDown = atanf(tan[e][2]);
        fov[e].angleUp = atanf(tan[e][3]);
    }
    have_frame = 1;
    return 1;
}

/* ------------------------------------------- hands: wrist HUD, wheel */

static XrPosef pose_mul(XrPosef a, XrPosef b)
{
    const XrQuaternionf q = a.orientation, c = b.orientation;
    const XrVector3f v = b.position;
    float t[3];
    XrPosef r;
    r.orientation.x = q.w*c.x + q.x*c.w + q.y*c.z - q.z*c.y;
    r.orientation.y = q.w*c.y - q.x*c.z + q.y*c.w + q.z*c.x;
    r.orientation.z = q.w*c.z + q.x*c.y - q.y*c.x + q.z*c.w;
    r.orientation.w = q.w*c.w - q.x*c.x - q.y*c.y - q.z*c.z;
    t[0] = 2.0f * (q.y*v.z - q.z*v.y);
    t[1] = 2.0f * (q.z*v.x - q.x*v.z);
    t[2] = 2.0f * (q.x*v.y - q.y*v.x);
    r.position.x = a.position.x + v.x + q.w*t[0] + (q.y*t[2] - q.z*t[1]);
    r.position.y = a.position.y + v.y + q.w*t[1] + (q.z*t[0] - q.x*t[2]);
    r.position.z = a.position.z + v.z + q.w*t[2] + (q.x*t[1] - q.y*t[0]);
    return r;
}

static XrPosef pose_inv(XrPosef a)
{
    XrPosef r = {{-a.orientation.x, -a.orientation.y, -a.orientation.z, a.orientation.w}, {0, 0, 0}};
    XrPosef t = {{0, 0, 0, 1}, {-a.position.x, -a.position.y, -a.position.z}};
    r.position = pose_mul(r, t).position;
    return r;
}

/* Where an aim pose's ray (its -Z) meets a w x h panel (facing +Z, centred
 * on its pose): 0..1 from the top left, and the dot's pose just in front.
 * 0 if it misses or points away. */
static int panel_hit(XrPosef panel, float w, float h, XrPosef hand, float uv[2], XrPosef *dot)
{
    XrPosef rel = pose_mul(pose_inv(panel), hand);
    XrPosef dir = {rel.orientation, {0, 0, 0}}, fwd = {{0, 0, 0, 1}, {0, 0, -1}};
    XrVector3f o = rel.position, d = pose_mul(dir, fwd).position;
    float t, x, y;

    if (d.z > -1e-4f || o.z <= 0.0f)
        return 0;
    t = -o.z / d.z;
    x = o.x + t * d.x;
    y = o.y + t * d.y;
    if (fabsf(x) > w * 0.5f || fabsf(y) > h * 0.5f)
        return 0;
    uv[0] = x / w + 0.5f;
    uv[1] = 0.5f - y / h;
    if (dot) {
        XrPosef at = {{0, 0, 0, 1}, {x, y, 0.005f}};
        *dot = pose_mul(panel, at);
    }
    return 1;
}

/* The panel in front of the head, upright, turned only by the head's yaw. */
static XrPosef panel_ahead(XrPosef head, float dist)
{
    XrPosef p = {{0, 0, 0, 1}, head.position};
    XrPosef rot = {head.orientation, {0, 0, 0}}, fwd = {{0, 0, 0, 1}, {0, 0, -1}};
    XrVector3f f = pose_mul(rot, fwd).position;
    float yaw = atan2f(-f.x, -f.z);

    p.orientation.y = sinf(yaw * 0.5f);
    p.orientation.w = cosf(yaw * 0.5f);
    p.position.x -= sinf(yaw) * dist;
    p.position.z -= cosf(yaw) * dist;
    return p;
}

/* Menus: lock the panel while the game's cursor is up, and point at it. */
static void menu_update(void)
{
    float uv[2];

    cursor_shown = 0;
    if (!shm || !head_ok || !__atomic_load_n(&shm->cursor_mode, __ATOMIC_ACQUIRE)) {
        menu_locked = 0;
        if (shm)
            __atomic_store_n(&shm->cursor_valid, 0u, __ATOMIC_RELEASE);
        return;
    }
    if (!menu_locked) {
        menu_pose = panel_ahead(head_pose, hud_dist);
        menu_locked = 1;
        printf("menu: panel held in place for pointing\n");
    }
    cursor_shown = hand_ok[1] && hud_w && hud_h &&
                   panel_hit(menu_pose, hud_width, hud_width * (float)hud_h / (float)hud_w,
                             hand_pose[1], uv, &cursor_pose);
    if (cursor_shown)
        memcpy(shm->cursor, uv, sizeof(uv));
    __atomic_store_n(&shm->cursor_valid, (uint32_t)cursor_shown, __ATOMIC_RELEASE);
}

/* Where item k of n floats, in the wheel's frame (x right, y up, metres):
 * rings around the hand, inner first (7, then 14, then the rest), each
 * starting at the top, clockwise. Neighbours are > ITEM_W_M apart. */
static void wheel_item_pos(int k, int n, float *x, float *y)
{
    static const int cap[] = {7, 14};
    static const float radius[] = {0.14f, 0.27f, 0.40f};
    int ring = 0, in_ring = n;
    float a;

    while (ring < 2 && k >= cap[ring])
        k -= cap[ring], n -= cap[ring], ring++;
    in_ring = ring < 2 && n > cap[ring] ? cap[ring] : n;
    a = k * 2.0f * (float)M_PI / in_ring;
    *x = radius[ring] * sinf(a);
    *y = radius[ring] * cosf(a);
}

/* The item nearest to the hand (wheel frame), or -1 if none is close. */
static int wheel_pick(float hx, float hy, int n)
{
    int k, best = -1;
    float bd = 0.07f * 0.07f;
    for (k = 0; k < n; k++) {
        float x, y, d;
        wheel_item_pos(k, n, &x, &y);
        d = (hx - x) * (hx - x) + (hy - y) * (hy - y);
        if (d < bd)
            bd = d, best = k;
    }
    return best;
}

/* 3x5 digits 0..9, rows top-down, 3 bits each (MSB left) */
static const uint8_t digit_font[10][5] = {
    {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7},
    {5, 5, 7, 1, 1}, {7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 1, 1},
    {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7}};

/* src over dst, both premultiplied RGBA bytes */
static void blend_px(uint8_t *d, const uint8_t *s)
{
    int k;
    for (k = 0; k < 4; k++) {
        int v = s[k] + d[k] * (255 - s[3]) / 255;
        d[k] = (uint8_t)(v > 255 ? 255 : v);
    }
}

static uint8_t *atlas_px(int x, int y) { return (uint8_t *)&wheel_px[y * ATLAS_W + x]; }

static void draw_number(int n, int cx, int cy, int sc)
{
    static const uint8_t white[4] = {255, 255, 255, 255};
    char buf[4];
    int len = snprintf(buf, sizeof(buf), "%d", n), i, x, y;
    int x0 = cx - (len * 4 - 1) * sc / 2, y0 = cy - 5 * sc / 2;

    for (i = 0; i < len; i++)
        for (y = 0; y < 5 * sc; y++)
            for (x = 0; x < 3 * sc; x++)
                if (digit_font[buf[i] - '0'][y / sc] & (4 >> (x / sc)))
                    blend_px(atlas_px(x0 + i * 4 * sc + x, y0 + y), white);
}

/* Atlas cell k: a backing plate (orange when highlighted, in the lower
 * half) with the weapon's HUD icon, or its number when it has none. */
static void draw_cell(int k, int hi)
{
    const struct vkvr_icon *ic = &wheel_icons[k];
    int cx0 = (k % ATLAS_COLS) * CELL_W, cy0 = (k / ATLAS_COLS) * CELL_H + (hi ? ATLAS_H : 0);
    uint32_t plate = hi ? 0xe61e8ce6u : 0xbf1a1a1au; /* orange / dark, RGBA LE */
    int x, y, w, h;
    float sc;

    for (y = 0; y < CELL_H; y++)
        for (x = 0; x < CELL_W; x++) {
            /* rounded corners: radius 12 px, 3 px transparent margin */
            int dx = x < 15 ? 15 - x : x > CELL_W - 16 ? x - (CELL_W - 16) : 0;
            int dy = y < 15 ? 15 - y : y > CELL_H - 16 ? y - (CELL_H - 16) : 0;
            int in = x >= 3 && y >= 3 && x < CELL_W - 3 && y < CELL_H - 3 &&
                     dx * dx + dy * dy <= 12 * 12;
            wheel_px[(cy0 + y) * ATLAS_W + cx0 + x] = in ? plate : 0;
        }
    if (!ic->w || !ic->h) {
        draw_number(k + 1, cx0 + CELL_W / 2, cy0 + CELL_H / 2, 10);
        return;
    }
    sc = fminf((CELL_W - 24.0f) / ic->w, (CELL_H - 20.0f) / ic->h);
    w = (int)(ic->w * sc);
    h = (int)(ic->h * sc);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            blend_px(atlas_px(cx0 + (CELL_W - w) / 2 + x, cy0 + (CELL_H - h) / 2 + y),
                     ic->rgba + ((int)(y / sc) * ic->w + (int)(x / sc)) * 4);
}

static void wheel_draw(void)
{
    int k, n = wheel_entries();
    for (k = 0; k < n; k++) {
        draw_cell(k, 0);
        draw_cell(k, 1);
    }
}

static void submit_and_wait(void)
{
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    VK_CHECK(vkEndCommandBuffer(cmd));
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VK_CHECK(vkResetFences(vk_device, 1, &fence));
    VK_CHECK(vkQueueSubmit(vk_queue, 1, &si, fence));
    VK_CHECK(vkWaitForFences(vk_device, 1, &fence, VK_TRUE, UINT64_MAX));
}

/* Upload wheel_px (tightly packed w x h) into the next image of `sc`. */
static void image_upload(XrSwapchain sc, XrSwapchainImageVulkan2KHR *imgs,
                         uint32_t w, uint32_t h)
{
    XrSwapchainImageAcquireInfo ai = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkBufferImageCopy bic = {0};
    uint32_t idx;

    XR_CHECK(xrAcquireSwapchainImage(sc, &ai, &idx));
    wi.timeout = XR_INFINITE_DURATION;
    XR_CHECK(xrWaitSwapchainImage(sc, &wi));
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkResetCommandBuffer(cmd, 0));
    VK_CHECK(vkBeginCommandBuffer(cmd, &bi));
    barrier(imgs[idx].image, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bic.imageSubresource.layerCount = 1;
    bic.imageExtent.width = w;
    bic.imageExtent.height = h;
    bic.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(cmd, wheel_buf, imgs[idx].image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
    barrier(imgs[idx].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    submit_and_wait();
    XR_CHECK(xrReleaseSwapchainImage(sc, &ri));
}

/* A wrist panel the game redrew: copy it (seqlock) and upload. */
static void panel_update(wrist_t *w, const struct vkvr_panel *p)
{
    uint32_t seq, pw, ph;
    if (w->sc == XR_NULL_HANDLE || __atomic_load_n(&p->seq, __ATOMIC_ACQUIRE) == w->seq)
        return;
    do {
        seq = __atomic_load_n(&p->seq, __ATOMIC_ACQUIRE);
        pw = p->w;
        ph = p->h;
        if (pw > VKVR_PANEL_W || ph > VKVR_PANEL_H)
            pw = ph = 0;
        memcpy(wheel_px, p->rgba, (size_t)pw * ph * 4);
    } while ((seq & 1) || seq != __atomic_load_n(&p->seq, __ATOMIC_ACQUIRE));
    w->seq = seq;
    w->w = pw;
    w->h = ph;
    if (pw && ph)
        image_upload(w->sc, w->img, pw, ph);
}

/* Alyx-style weapon select: hold the right grip and your weapons' HUD icons float in a ring around the
 * hand, facing you; move the hand onto one and release to pick it (release
 * in the middle: nothing). */
static void wheel_update(void)
{
    int front = (cur_buttons & VKVR_BTN_WHEEL) != 0, held;

    if (!shm || wheel_swapchain == XR_NULL_HANDLE) {
        wheel_open = 0;
        return;
    }
    if (front && !wheel_open && !wheel_was_held && hand_ok[1] && head_ok)
        wheel_open_at(1, head_pose);
    wheel_was_held = front;
    held = (raw_buttons & grip_bit[wheel_hand]) != 0;
    if (!wheel_open) {
        /* redraw while closed, when the weapons change, so opening is free */
        if (wheel_drawn == -2 ||
            __atomic_load_n(&shm->wheel_seq, __ATOMIC_ACQUIRE) != wheel_seq_seen) {
            wheel_snapshot();
            wheel_draw();
            image_upload(wheel_swapchain, wheel_images, ATLAS_W, ATLAS_IMG_H);
            wheel_drawn = 0;
            __atomic_add_fetch(&shm->atlas_seq, 1, __ATOMIC_ACQ_REL); /* for vrview */
            shm->atlas_w = ATLAS_W;
            shm->atlas_h = ATLAS_IMG_H;
            memcpy(shm->atlas, wheel_px, (size_t)ATLAS_W * ATLAS_IMG_H * 4);
            __atomic_add_fetch(&shm->atlas_seq, 1, __ATOMIC_ACQ_REL);
        }
        return;
    }
    if (hand_ok[wheel_hand]) {
        const XrVector3f hp = hand_pose[wheel_hand].position;
        XrPosef inv = {{-wheel_pose.orientation.x, -wheel_pose.orientation.y,
                        -wheel_pose.orientation.z, wheel_pose.orientation.w},
                       {0, 0, 0}};
        XrPosef d = {{0, 0, 0, 1},
                     {hp.x - wheel_pose.position.x, hp.y - wheel_pose.position.y,
                      hp.z - wheel_pose.position.z}};
        XrVector3f l = pose_mul(inv, d).position; /* in the wheel's frame */
        int sel = wheel_pick(l.x, l.y, wheel_entries());
        if (sel >= 0 && sel != wheel_sel)
            buzz(wheel_hand, 0.15f, 0.015f); /* a tick as the hand moves onto a weapon */
        wheel_sel = sel;
    }
    if (!held) {
        if (wheel_sel >= 0) {
            shm->select_index = (uint32_t)wheel_sel;
            shm->select_list = wheel_list;
            __atomic_add_fetch(&shm->select_seq, 1, __ATOMIC_RELEASE);
        }
        wheel_open = 0;
    }
}

static void create_wheel_buffer(void)
{
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryRequirements mr;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};

    bci.size = ATLAS_W * ATLAS_IMG_H * 4;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VK_CHECK(vkCreateBuffer(vk_device, &bci, NULL, &wheel_buf));
    vkGetBufferMemoryRequirements(vk_device, wheel_buf, &mr);
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_memory(mr.memoryTypeBits,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK_CHECK(vkAllocateMemory(vk_device, &mai, NULL, &wheel_mem));
    VK_CHECK(vkBindBufferMemory(vk_device, wheel_buf, wheel_mem, 0));
    VK_CHECK(vkMapMemory(vk_device, wheel_mem, 0, VK_WHOLE_SIZE, 0, (void **)&wheel_px));
}

/* ----------------------------------------------------------- main loop */

static int poll_events(void)
{
    XrEventDataBuffer ev = {XR_TYPE_EVENT_DATA_BUFFER};

    while (xrPollEvent(instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const XrEventDataSessionStateChanged *sc =
                (const XrEventDataSessionStateChanged *)&ev;
            printf("session state: %d\n", (int)sc->state);
            fflush(stdout);
            if (sc->state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi = {XR_TYPE_SESSION_BEGIN_INFO};
                bi.primaryViewConfigurationType =
                    XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                XR_CHECK(xrBeginSession(session, &bi));
                session_running = 1;
                printf("session running\n");
            } else if (sc->state == XR_SESSION_STATE_STOPPING) {
                XR_CHECK(xrEndSession(session));
                session_running = 0;
            } else if (sc->state == XR_SESSION_STATE_EXITING ||
                       sc->state == XR_SESSION_STATE_LOSS_PENDING) {
                return 0;
            }
        } else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            return 0;
        }
        ev.type = XR_TYPE_EVENT_DATA_BUFFER;
    }
    return 1;
}

static void frame(void)
{
    XrFrameWaitInfo fwi = {XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs = {XR_TYPE_FRAME_STATE};
    XrFrameBeginInfo fbi = {XR_TYPE_FRAME_BEGIN_INFO};
    XrFrameEndInfo fei = {XR_TYPE_FRAME_END_INFO};
    XrCompositionLayerProjectionView pv[2] = {
        {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
        {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    XrCompositionLayerProjection layer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerQuad quad = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad wrist = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad label = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad vignette = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad dot = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad items[VKVR_WHEEL_MAX];
    const XrCompositionLayerBaseHeader *layers[6 + VKVR_WHEEL_MAX];
    XrPosef pose[2];
    XrFovf fov[2];
    int e;

    XR_CHECK(xrWaitFrame(session, &fwi, &fs));
    XR_CHECK(xrBeginFrame(session, &fbi));
    fei.displayTime = fs.predictedDisplayTime;
    fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    write_pose(fs.predictedDisplayTime);
    menu_update();
    haptics_update();
    wheel_update();
    if (shm) {
        panel_update(&vitals_panel, &shm->vitals);
        panel_update(&chat_panel, &shm->chat);
        panel_update(&label_panel, &shm->label);
    }
    if (fs.shouldRender && copy_latest_frame(pose, fov)) {
        for (e = 0; e < 2; e++) {
            pv[e].pose = pose[e];
            pv[e].fov = fov[e];
            pv[e].subImage.swapchain = swapchain;
            pv[e].subImage.imageRect.offset.x = (int32_t)(e * eye_w);
            pv[e].subImage.imageRect.extent.width = (int32_t)eye_w;
            pv[e].subImage.imageRect.extent.height = (int32_t)eye_h;
        }
        layer.space = local_space;
        layer.viewCount = 2;
        layer.views = pv;
        layers[0] = (const XrCompositionLayerBaseHeader *)&layer;
        fei.layerCount = 1;
        mirror_n = 0;
        if (vignette_swapchain != XR_NULL_HANDLE) {
            /* eased towards the sticks' deflection (~0.15 s) */
            float m = fmaxf(stick_move > 0.15f ? stick_move : 0.0f,
                            stick_turn > 0.15f ? stick_turn : 0.0f);
            int lvl;
            vignette_level += (fminf(m, 1.0f) * vignette_max - vignette_level) * 0.1f;
            lvl = (int)(vignette_level * VIGNETTE_LEVELS + 0.5f);
            if (lvl > VIGNETTE_LEVELS)
                lvl = VIGNETTE_LEVELS;
            if (lvl > 0) {
                vignette.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                vignette.space = view_space;
                vignette.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                vignette.subImage.swapchain = vignette_swapchain;
                vignette.subImage.imageRect.offset.y = (lvl - 1) * VIGNETTE_SIZE;
                vignette.subImage.imageRect.extent.width = VIGNETTE_SIZE;
                vignette.subImage.imageRect.extent.height = VIGNETTE_SIZE;
                vignette.pose.orientation.w = 1.0f;
                vignette.pose.position.z = -1.0f;
                vignette.size.width = vignette.size.height = VIGNETTE_QUAD_M;
                layers[fei.layerCount++] = (const XrCompositionLayerBaseHeader *)&vignette;
            }
        }
        if (hud_shown) {
            /* head-locked panel; premultiplied alpha over the world */
            quad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            quad.space = view_space;
            quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            quad.subImage.swapchain = hud_swapchain;
            quad.subImage.imageRect.extent.width = (int32_t)hud_w;
            quad.subImage.imageRect.extent.height = (int32_t)hud_h;
            quad.pose.orientation.w = 1.0f;
            quad.pose.position.z = -hud_dist;
            if (menu_locked) { /* a menu: stays put in the room */
                quad.space = local_space;
                quad.pose = menu_pose;
            }
            quad.size.width = hud_width;
            quad.size.height = hud_width * (float)hud_h / (float)hud_w;
            layers[fei.layerCount++] = (const XrCompositionLayerBaseHeader *)&quad;
            if (cursor_shown && cursor_swapchain != XR_NULL_HANDLE) {
                dot.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                dot.space = local_space;
                dot.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                dot.subImage.swapchain = cursor_swapchain;
                dot.subImage.imageRect.extent.width = CURSOR_SIZE;
                dot.subImage.imageRect.extent.height = CURSOR_SIZE;
                dot.pose = cursor_pose;
                dot.size.width = dot.size.height = CURSOR_DOT_M;
                layers[fei.layerCount++] = (const XrCompositionLayerBaseHeader *)&dot;
            }
            if (hand_ok[0] && head_ok) {
                /* Which side of the left wrist faces the eyes?  Aim pose: -X
                 * is the back of the hand, +X the palm side.  The panel lies
                 * on that side, its top towards the fingers (-Z). */
                static const XrPosef dorsal = {{-0.5f, -0.5f, 0.5f, 0.5f}, {-0.045f, 0.0f, 0.12f}};
                static const XrPosef volar = {{-0.5f, 0.5f, -0.5f, 0.5f}, {0.045f, 0.0f, 0.12f}};
                XrQuaternionf hq = hand_pose[0].orientation;
                XrPosef inv = {{-hq.x, -hq.y, -hq.z, hq.w}, {0, 0, 0}};
                XrPosef d = {{0, 0, 0, 1},
                             {head_pose.position.x - hand_pose[0].position.x,
                              head_pose.position.y - hand_pose[0].position.y,
                              head_pose.position.z - hand_pose[0].position.z}};
                XrVector3f l = pose_mul(inv, d).position; /* head, hand frame */
                float len = sqrtf(l.x * l.x + l.y * l.y + l.z * l.z);
                const wrist_t *c = NULL;
                const XrPosef *off = NULL;
                if (len > 0.01f && l.x / len < -0.35f)
                    c = &chat_panel, off = &dorsal;
                else if (len > 0.01f && l.x / len > 0.35f)
                    c = &vitals_panel, off = &volar;
                if (c && c->w && c->h) {
                    wrist = quad;
                    wrist.space = local_space;
                    wrist.subImage.swapchain = c->sc;
                    wrist.subImage.imageRect.extent.width = (int32_t)c->w;
                    wrist.subImage.imageRect.extent.height = (int32_t)c->h;
                    wrist.pose = pose_mul(hand_pose[0], *off);
                    wrist.size.width = c == &chat_panel ? 0.20f : 0.14f;
                    wrist.size.height = wrist.size.width * (float)c->h / (float)c->w;
                    layers[fei.layerCount++] = (const XrCompositionLayerBaseHeader *)&wrist;
                    mirror_add(c == &chat_panel ? VKVR_SRC_CHAT : VKVR_SRC_VITALS, &wrist);
                }
            }
        }
        if (shm && shm->label_on && label_panel.w && label_panel.h && head_ok) {
            /* name/health of what you aim at, beside it, turned to face you */
            XrVector3f at = {shm->label_pos[0], shm->label_pos[1], shm->label_pos[2]};
            float dx = head_pose.position.x - at.x, dz = head_pose.position.z - at.z;
            float dist = sqrtf(dx * dx + dz * dz), yaw = atan2f(dx, dz);
            label.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            label.space = local_space;
            label.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            label.subImage.swapchain = label_panel.sc;
            label.subImage.imageRect.extent.width = (int32_t)label_panel.w;
            label.subImage.imageRect.extent.height = (int32_t)label_panel.h;
            label.pose.orientation.y = sinf(yaw * 0.5f); /* quad's +Z towards the head */
            label.pose.orientation.w = cosf(yaw * 0.5f);
            label.pose.position = at;
            /* readable far away: grows with distance */
            label.size.width = 4.0f * fmaxf(0.35f, dist * 0.12f) * (float)label_panel.w / VKVR_PANEL_W;
            label.size.height = label.size.width * (float)label_panel.h / (float)label_panel.w;
            /* its left edge at the anchor, so it sits beside the player
             * instead of over them (quad's +X: (cos yaw, 0, -sin yaw)) */
            label.pose.position.x += cosf(yaw) * label.size.width * 0.5f;
            label.pose.position.z -= sinf(yaw) * label.size.width * 0.5f;
            layers[fei.layerCount++] = (const XrCompositionLayerBaseHeader *)&label;
            mirror_add(VKVR_SRC_LABEL, &label);
        }
        if (wheel_open && wheel_drawn != -2) {
            /* each weapon floats on its own: a gentle bob, the one under the
             * hand grows and comes towards you */
            float t = (float)(fs.predictedDisplayTime % 100000000000LL) * 1e-9f;
            int k, n = wheel_entries();
            for (k = 0; k < n && fei.layerCount < max_layers &&
                        fei.layerCount < 5 + VKVR_WHEEL_MAX; k++) {
                XrCompositionLayerQuad *q = &items[k];
                float x, y, big = k == wheel_sel ? 1.3f : 1.0f;
                XrPosef off = {{0, 0, 0, 1}, {0, 0, 0}};
                wheel_item_pos(k, n, &x, &y);
                off.position.x = x;
                off.position.y = y + 0.004f * sinf(t * 2.0f + k * 0.9f);
                off.position.z = k == wheel_sel ? 0.03f : 0.0f;
                memset(q, 0, sizeof(*q));
                q->type = XR_TYPE_COMPOSITION_LAYER_QUAD;
                q->layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                q->space = local_space;
                q->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                q->subImage.swapchain = wheel_swapchain;
                q->subImage.imageRect.offset.x = (k % ATLAS_COLS) * CELL_W;
                q->subImage.imageRect.offset.y =
                    (k / ATLAS_COLS) * CELL_H + (k == wheel_sel ? ATLAS_H : 0);
                q->subImage.imageRect.extent.width = CELL_W;
                q->subImage.imageRect.extent.height = CELL_H;
                q->pose = pose_mul(wheel_pose, off);
                q->size.width = ITEM_W_M * big;
                q->size.height = ITEM_W_M * big * CELL_H / CELL_W;
                layers[fei.layerCount++] = (const XrCompositionLayerBaseHeader *)q;
                mirror_add(VKVR_SRC_ATLAS, q);
            }
        }
        fei.layers = layers;
        if (shm)
            mirror_publish();
    }
    XR_CHECK(xrEndFrame(session, &fei));
}

/* ------------------------------------------------------------- headless
 * VKVR_HEADLESS=1 (or --headless): no OpenXR.  A plain Vulkan device on the
 * same GPU, a fake headset (both eyes 90 degrees, 64 mm apart, optionally
 * turning: VKVR_HEADLESS_SPIN degrees/s), and every VKVR_HEADLESS_SAVE
 * seconds (default 5) the newest game frame is saved as a PPM in
 * VKVR_HEADLESS_DIR (default: the temp directory).  Tests the whole game <->
 * bridge path (handshake, shared images, poses, stereo replay, HUD) without
 * a headset. */

static VkBuffer hl_buf;
static VkDeviceMemory hl_mem;
static uint8_t *hl_px;
static uint32_t hl_saved;

static void create_vulkan_headless(void)
{
    static const char *dev_exts[] = {EXT_MEMORY_EXTENSION};
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VkPhysicalDevice devs[8];
    uint32_t ndev = 8, i, best = 0;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    VkQueueFamilyProperties qf[16];
    uint32_t nqf = 16;
    VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkPhysicalDeviceProperties props;

    app.pApplicationName = "vkvr-bridge (headless)";
    app.apiVersion = VK_API_VERSION_1_1;
    ici.pApplicationInfo = &app;
    VK_CHECK(vkCreateInstance(&ici, NULL, &vk_instance));
    VK_CHECK(vkEnumeratePhysicalDevices(vk_instance, &ndev, devs));
    if (!ndev)
        die("no Vulkan device");
    /* the game renders on the first device that can present; on a
     * one-GPU machine that is this one (the game checks the UUID) */
    for (i = 0; i < ndev; i++) {
        vkGetPhysicalDeviceProperties(devs[i], &props);
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            best = i;
            break;
        }
    }
    vk_physdev = devs[best];
    vkGetPhysicalDeviceProperties(vk_physdev, &props);
    printf("headless: GPU %s\n", props.deviceName);
    vkGetPhysicalDeviceQueueFamilyProperties(vk_physdev, &nqf, qf);
    vk_queue_family = ~0u;
    for (i = 0; i < nqf; i++)
        if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            vk_queue_family = i;
            break;
        }
    if (vk_queue_family == ~0u)
        die("no graphics queue");
    qci.queueFamilyIndex = vk_queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dev_exts;
    VK_CHECK(vkCreateDevice(vk_physdev, &dci, NULL, &vk_device));
    vkGetDeviceQueue(vk_device, vk_queue_family, 0, &vk_queue);
    load_export_fn();
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = vk_queue_family;
    VK_CHECK(vkCreateCommandPool(vk_device, &cpci, NULL, &cmd_pool));
    cbai.commandPool = cmd_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VK_CHECK(vkAllocateCommandBuffers(vk_device, &cbai, &cmd));
    VK_CHECK(vkCreateFence(vk_device, &fci, NULL, &fence));
}

/* Host-visible copy of one whole frame image (eyes + HUD). */
static int headless_prepare(void)
{
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryRequirements mr;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};

    if (hl_buf) {
        vkDestroyBuffer(vk_device, hl_buf, NULL);
        vkFreeMemory(vk_device, hl_mem, NULL);
        hl_buf = VK_NULL_HANDLE;
    }
    bci.size = (VkDeviceSize)game_w * game_h * 4;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VK_CHECK(vkCreateBuffer(vk_device, &bci, NULL, &hl_buf));
    vkGetBufferMemoryRequirements(vk_device, hl_buf, &mr);
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_memory(mr.memoryTypeBits,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK_CHECK(vkAllocateMemory(vk_device, &mai, NULL, &hl_mem));
    VK_CHECK(vkBindBufferMemory(vk_device, hl_buf, hl_mem, 0));
    VK_CHECK(vkMapMemory(vk_device, hl_mem, 0, VK_WHOLE_SIZE, 0, (void **)&hl_px));
    return 1;
}

/* The fake headset: head at the LOCAL origin, turning about +Y. */
static void headless_pose(double t)
{
    static float spin = -1.0f;
    float yaw;
    int e;

    if (!shm)
        return;
    if (spin < 0.0f) {
        const char *v = getenv("VKVR_HEADLESS_SPIN");
        spin = v ? strtof(v, NULL) : 0.0f;
        if (!(spin >= 0.0f))
            spin = 0.0f;
    }
    yaw = (float)(spin * t * M_PI / 180.0);
    __atomic_add_fetch(&shm->pose_seq, 1, __ATOMIC_ACQ_REL);
    memset(shm->move, 0, sizeof(shm->move));
    memset(shm->turn, 0, sizeof(shm->turn));
    shm->buttons = 0;
    shm->hand_valid[0] = shm->hand_valid[1] = 0;
    {
        /* VKVR_HEADLESS_HANDS: fake controllers pointing ahead, right hand
         * at the hip; 1: left hand out to the left, 2: left hand on a
         * rifle's foregrip.  VKVR_HEADLESS_BUTTONS: VKVR_BTN_* bits held
         * ("bits@seconds": held every other period, for presses). */
        const char *hs = getenv("VKVR_HEADLESS_HANDS"), *bs = getenv("VKVR_HEADLESS_BUTTONS");
        int mode = hs ? atoi(hs) : 0, i;
        static const float pos[3][2][3] = {
            {{0}},
            {{-0.20f, -0.22f, -0.38f}, {0.16f, -0.25f, -0.35f}},
            {{0.10f, -0.17f, -0.62f}, {0.16f, -0.25f, -0.35f}},
        };
        if (mode >= 1 && mode <= 2)
            for (i = 0; i < 2; i++) {
                memcpy(shm->hand_p[i], pos[mode][i], sizeof(shm->hand_p[i]));
                shm->hand_q[i][0] = shm->hand_q[i][1] = shm->hand_q[i][2] = 0.0f;
                shm->hand_q[i][3] = 1.0f;
                shm->hand_valid[i] = 1;
            }
        if (bs) { /* "bits" held, or "bits@seconds": held every other period */
            char *at;
            uint32_t bits = (uint32_t)strtoul(bs, &at, 0);
            double per = *at == '@' ? strtod(at + 1, NULL) : 0.0;
            if (per <= 0.0 || (long)(t / per) % 2)
                shm->buttons = bits;
        }
    }
    for (e = 0; e < 2; e++) {
        shm->eye_q[e][0] = shm->eye_q[e][1] = shm->eye_q[e][2] = 0.0f;
        shm->eye_q[e][3] = 1.0f;
        shm->eye_p[e][0] = e ? 0.032f : -0.032f;
        shm->eye_p[e][1] = shm->eye_p[e][2] = 0.0f;
        shm->eye_tan[e][0] = -1.0f; /* left, right, down, up: 90 degrees */
        shm->eye_tan[e][1] = 1.0f;
        shm->eye_tan[e][2] = -1.0f;
        shm->eye_tan[e][3] = 1.0f;
    }
    shm->pose_q[0] = shm->pose_q[2] = 0.0f;
    shm->pose_q[1] = sinf(yaw * 0.5f);
    shm->pose_q[3] = cosf(yaw * 0.5f);
    shm->pose_p[0] = shm->pose_p[1] = shm->pose_p[2] = 0.0f;
    shm->pose_valid = 1;
    __atomic_add_fetch(&shm->pose_seq, 1, __ATOMIC_ACQ_REL);
    /* the same poses for the bridge's own use (menu pointing) */
    head_pose.orientation.x = shm->pose_q[0], head_pose.orientation.y = shm->pose_q[1];
    head_pose.orientation.z = shm->pose_q[2], head_pose.orientation.w = shm->pose_q[3];
    head_pose.position.x = head_pose.position.y = head_pose.position.z = 0.0f;
    head_ok = 1;
    for (e = 0; e < 2; e++) {
        hand_ok[e] = (int)shm->hand_valid[e];
        hand_pose[e].orientation.x = shm->hand_q[e][0], hand_pose[e].orientation.y = shm->hand_q[e][1];
        hand_pose[e].orientation.z = shm->hand_q[e][2], hand_pose[e].orientation.w = shm->hand_q[e][3];
        hand_pose[e].position.x = shm->hand_p[e][0], hand_pose[e].position.y = shm->hand_p[e][1];
        hand_pose[e].position.z = shm->hand_p[e][2];
    }
}

/* Copy the newest published frame into hl_px (same claim protocol as
 * copy_latest_frame).  Returns 1 if there was one. */
static int headless_copy(void)
{
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    VkBufferImageCopy region = {0};
    uint32_t latest;

    if (!shm || !hl_buf)
        return 0;
    do {
        latest = __atomic_load_n(&shm->latest, __ATOMIC_ACQUIRE);
        if (latest >= VKVR_IMAGES)
            return 0;
        __atomic_store_n(&shm->in_use, latest, __ATOMIC_RELEASE);
    } while (__atomic_load_n(&shm->latest, __ATOMIC_ACQUIRE) != latest);

    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkResetCommandBuffer(cmd, 0));
    VK_CHECK(vkBeginCommandBuffer(cmd, &bi));
    barrier(frame_img[latest], VK_IMAGE_LAYOUT_GENERAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_EXTERNAL,
            vk_queue_family, 0, VK_ACCESS_TRANSFER_READ_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = game_w;
    region.imageExtent.height = game_h;
    region.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(cmd, frame_img[latest], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           hl_buf, 1, &region);
    VK_CHECK(vkEndCommandBuffer(cmd));
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VK_CHECK(vkResetFences(vk_device, 1, &fence));
    VK_CHECK(vkQueueSubmit(vk_queue, 1, &si, fence));
    VK_CHECK(vkWaitForFences(vk_device, 1, &fence, VK_TRUE, UINT64_MAX));
    __atomic_store_n(&shm->in_use, VKVR_NONE, __ATOMIC_RELEASE);
    return 1;
}

static void headless_save(void)
{
    char path[1024];
    const char *dir = getenv("VKVR_HEADLESS_DIR");
    FILE *f;
    uint32_t i, n = game_w * game_h;
    if (!dir || !*dir)
        dir = getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    snprintf(path, sizeof(path), "%s/vkvr-headless-%u.ppm", dir, hl_saved++);
    if (!(f = fopen(path, "wb"))) {
        fprintf(stderr, "vkvr-bridge: cannot write %s\n", path);
        return;
    }
    if (cursor_shown && shm) { /* the menu pointer: a red cross on the HUD */
        int cx = (int)(shm->cursor[0] * hud_w), cy = (int)(shm->cursor[1] * hud_h), k;
        for (k = -10; k <= 10; k++) {
            int pts[2][2] = {{cx + k, cy}, {cx, cy + k}}, j;
            for (j = 0; j < 2; j++)
                if (pts[j][0] >= 0 && pts[j][0] < (int)hud_w && pts[j][1] >= 0 && pts[j][1] < (int)hud_h)
                    memcpy(hl_px + 4 * ((size_t)(eye_h + pts[j][1]) * game_w + pts[j][0]),
                           "\xff\0\0\xff", 4);
        }
    }
    fprintf(f, "P6\n%u %u\n255\n", game_w, game_h);
    for (i = 0; i < n; i++)
        fwrite(hl_px + 4 * (size_t)i, 1, 3, f); /* RGBA -> RGB */
    fclose(f);
    printf("headless: saved %s (eyes %ux%u at the top, HUD %ux%u below)\n", path,
           2 * eye_w, eye_h, hud_w, hud_h);
    fflush(stdout);
}

static void headless_main(void)
{
    const char *e = getenv("VKVR_HEADLESS_EYE"), *sv = getenv("VKVR_HEADLESS_SAVE");
    double t0 = vkvr_now_s(), next_save, next_stat, every = sv ? strtod(sv, NULL) : 5.0;
    uint32_t frames0 = 0, copied = 0;

    eye_w = eye_h = 1024;
    if (e)
        sscanf(e, "%ux%u", &eye_w, &eye_h);
    eye_w &= ~1u;
    if (eye_w < 64 || eye_h < 64 || eye_w > 4096 || eye_h > 8192)
        eye_w = eye_h = 1024;
    if (!(every > 0.0))
        every = 5.0;
    next_save = t0 + every;
    next_stat = t0 + 10.0;
    printf("headless: no OpenXR; fake headset, eyes %ux%u, 90 degree FOV\n",
           eye_w, eye_h);
    create_vulkan_headless();
    open_socket();
    fflush(stdout);
    while (!quit_requested) {
        double t = vkvr_now_s();
        poll_game();
        headless_pose(t - t0);
        menu_update();
        if (headless_copy())
            copied++;
        if (shm && copied && t >= next_save) {
            headless_save();
            next_save = t + every;
        }
        if (shm && t >= next_stat) {
            printf("headless: %u frames from the game in 10 s, %u copied\n",
                   shm->frame_count - frames0, copied);
            fflush(stdout);
            frames0 = shm->frame_count;
            copied = 0;
            next_stat = t + 10.0;
        }
        vkvr_sleep_ms(11); /* ~90 Hz, like a headset */
    }
    disconnect_game();
}

int main(int argc, char **argv)
{
    int i;
    const char *h = getenv("VKVR_HEADLESS");

    headless = h && *h && strcmp(h, "0");
    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--headless"))
            headless = 1;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    if (headless) {
        headless_main();
        printf("exited\n");
        return 0;
    }
    create_instance();
    create_vulkan();
    create_session();
    create_actions();
    create_wheel_buffer();
    choose_eye_size();
    {
        const char *d = getenv("VKVR_HUD_DIST"), *w = getenv("VKVR_HUD_WIDTH");
        if (d && strtof(d, NULL) > 0.2f) hud_dist = strtof(d, NULL);
        if (w && strtof(w, NULL) > 0.1f) hud_width = strtof(w, NULL);
    }
    if (getenv("VKVR_VIGNETTE"))
        vignette_max = fminf(1.0f, fmaxf(0.0f, strtof(getenv("VKVR_VIGNETTE"), NULL)));
    open_socket();
    fflush(stdout);

    while (poll_events()) {
        if (quit_requested && session_running) {
            xrRequestExitSession(session);
            quit_requested = 0;
        }
        poll_game();
        if (session_running) {
            frame();
        } else {
            vkvr_sleep_ms(10);
        }
    }
    disconnect_game();
    close(listen_fd);
    xrDestroySession(session);
    xrDestroyInstance(instance);
    printf("exited\n");
    return 0;
}
