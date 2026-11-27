/*
 * vkvr-bridge — milestone 1 (M1)
 *
 * 64-bit OpenXR client: creates a Vulkan-backed OpenXR session, shows a
 * per-eye test pattern in the headset and logs the head pose once a second.
 * Later milestones add the shared eye images and pose channel to the game.
 *
 *   ./build/vkvr-bridge            run until Ctrl-C (or the runtime exits)
 *
 * The pattern is a checkerboard tinted red (left eye) / blue (right eye) with
 * a white centre cross; it flashes once per second.  It is head-locked on
 * purpose in M1; head tracking is checked through the log.
 */
#define XR_USE_GRAPHICS_API_VULKAN
#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

typedef struct {
    XrSwapchain swapchain;
    uint32_t width, height;
    uint32_t image_count;
    XrSwapchainImageVulkan2KHR images[MAX_IMAGES];
} eye_t;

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
static VkBuffer staging[2];
static VkDeviceMemory staging_mem[2];
static eye_t eyes[2];
static VkFormat color_format;
static int session_running;

static uint32_t find_memory(uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties mp;
    uint32_t i;
    vkGetPhysicalDeviceMemoryProperties(vk_physdev, &mp);
    for (i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags & want) == want)
            return i;
    die("no suitable memory type");
    return 0;
}

static void create_instance(void)
{
    const char *exts[] = {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME};
    XrInstanceCreateInfo ci = {XR_TYPE_INSTANCE_CREATE_INFO};
    XrSystemGetInfo sgi = {XR_TYPE_SYSTEM_GET_INFO};
    XrInstanceProperties ip = {XR_TYPE_INSTANCE_PROPERTIES};
    XrSystemProperties sp = {XR_TYPE_SYSTEM_PROPERTIES};

    strcpy(ci.applicationInfo.applicationName, "vkvr-bridge");
    ci.applicationInfo.applicationVersion = 1;
    strcpy(ci.applicationInfo.engineName, "vkskeleton");
    ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    ci.enabledExtensionCount = 1;
    ci.enabledExtensionNames = exts;
    if (XR_FAILED(xrCreateInstance(&ci, &instance)))
        die("xrCreateInstance failed: is an OpenXR runtime active? "
            "(SteamVR: Settings -> Developer -> Set SteamVR as OpenXR runtime)");
    xrGetInstanceProperties(instance, &ip);
    printf("runtime: %s %u.%u.%u\n", ip.runtimeName,
           XR_VERSION_MAJOR(ip.runtimeVersion),
           XR_VERSION_MINOR(ip.runtimeVersion),
           XR_VERSION_PATCH(ip.runtimeVersion));

    sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (XR_FAILED(xrGetSystem(instance, &sgi, &system_id)))
        die("no headset found (is ALVR connected and SteamVR running?)");
    xrGetSystemProperties(instance, system_id, &sp);
    printf("system: %s\n", sp.systemName);
}

static void create_vulkan(void)
{
    PFN_xrGetVulkanGraphicsRequirements2KHR get_reqs;
    PFN_xrCreateVulkanInstanceKHR create_vk_instance;
    PFN_xrGetVulkanGraphicsDevice2KHR get_vk_device;
    PFN_xrCreateVulkanDeviceKHR create_vk_device;
    XrGraphicsRequirementsVulkan2KHR reqs = {
        XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    VkInstanceCreateInfo vici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    XrVulkanInstanceCreateInfoKHR xvici = {
        XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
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
    XR_CHECK(get_vk_device(instance, &gdgi, &vk_physdev));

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
    xdci.systemId = system_id;
    xdci.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    xdci.vulkanPhysicalDevice = vk_physdev;
    xdci.vulkanCreateInfo = &dci;
    XR_CHECK(create_vk_device(instance, &xdci, &vk_device, &vr));
    if (vr != VK_SUCCESS)
        die("vkCreateDevice (via OpenXR) failed (%d)", (int)vr);
    vkGetDeviceQueue(vk_device, vk_queue_family, 0, &vk_queue);

    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = vk_queue_family;
    VK_CHECK(vkCreateCommandPool(vk_device, &cpci, NULL, &cmd_pool));
    cbai.commandPool = cmd_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VK_CHECK(vkAllocateCommandBuffers(vk_device, &cbai, &cmd));
    VK_CHECK(vkCreateFence(vk_device, &fci, NULL, &fence));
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
    binding.queueIndex = 0;
    sci.next = &binding;
    sci.systemId = system_id;
    XR_CHECK(xrCreateSession(instance, &sci, &session));

    rsci.poseInReferenceSpace.orientation.w = 1.0f;
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    XR_CHECK(xrCreateReferenceSpace(session, &rsci, &local_space));
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XR_CHECK(xrCreateReferenceSpace(session, &rsci, &view_space));
}

/* Prefer an sRGB 8-bit format; the pattern bytes are written to match it. */
static void choose_format(void)
{
    static const VkFormat pref[] = {VK_FORMAT_R8G8B8A8_SRGB,
                                    VK_FORMAT_B8G8R8A8_SRGB,
                                    VK_FORMAT_R8G8B8A8_UNORM,
                                    VK_FORMAT_B8G8R8A8_UNORM};
    int64_t fmts[64];
    uint32_t n = 0, i, k;

    XR_CHECK(xrEnumerateSwapchainFormats(session, 64, &n, fmts));
    for (k = 0; k < sizeof(pref) / sizeof(pref[0]); k++)
        for (i = 0; i < n; i++)
            if (fmts[i] == pref[k]) {
                color_format = pref[k];
                printf("swapchain format: %d\n", (int)color_format);
                return;
            }
    die("no supported 8-bit RGBA swapchain format");
}

/* Fill a host-visible buffer with this eye's checkerboard. */
static void create_pattern(int e)
{
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryRequirements mr;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    uint32_t w = eyes[e].width, h = eyes[e].height, x, y;
    int bgr = color_format == VK_FORMAT_B8G8R8A8_SRGB ||
              color_format == VK_FORMAT_B8G8R8A8_UNORM;
    uint8_t *px;

    bci.size = (VkDeviceSize)w * h * 4;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VK_CHECK(vkCreateBuffer(vk_device, &bci, NULL, &staging[e]));
    vkGetBufferMemoryRequirements(vk_device, staging[e], &mr);
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex =
        find_memory(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                           VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK_CHECK(vkAllocateMemory(vk_device, &mai, NULL, &staging_mem[e]));
    VK_CHECK(vkBindBufferMemory(vk_device, staging[e], staging_mem[e], 0));
    VK_CHECK(vkMapMemory(vk_device, staging_mem[e], 0, bci.size, 0,
                         (void **)&px));
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            int check = ((x / 64) ^ (y / 64)) & 1;
            uint8_t v = check ? 220 : 60;
            uint8_t r = e == 0 ? v : (uint8_t)(v / 3);
            uint8_t g = (uint8_t)(v / 2);
            uint8_t b = e == 1 ? v : (uint8_t)(v / 3);
            uint8_t *p = px + ((size_t)y * w + x) * 4;
            /* centre cross so both eyes have a fixation point */
            if ((x > w / 2 - 3 && x < w / 2 + 3) || (y > h / 2 - 3 && y < h / 2 + 3))
                r = g = b = 255;
            p[0] = bgr ? b : r;
            p[1] = g;
            p[2] = bgr ? r : b;
            p[3] = 255;
        }
    }
    vkUnmapMemory(vk_device, staging_mem[e]);
}

static void create_swapchains(void)
{
    XrViewConfigurationView vcv[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW},
                                      {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    uint32_t n = 0, e, i;

    XR_CHECK(xrEnumerateViewConfigurationViews(
        instance, system_id, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n,
        vcv));
    if (n != 2)
        die("expected 2 views, got %u", n);
    choose_format();
    for (e = 0; e < 2; e++) {
        XrSwapchainCreateInfo sci = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
        eyes[e].width = vcv[e].recommendedImageRectWidth;
        eyes[e].height = vcv[e].recommendedImageRectHeight;
        sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT |
                         XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        sci.format = color_format;
        sci.sampleCount = 1;
        sci.width = eyes[e].width;
        sci.height = eyes[e].height;
        sci.faceCount = 1;
        sci.arraySize = 1;
        sci.mipCount = 1;
        XR_CHECK(xrCreateSwapchain(session, &sci, &eyes[e].swapchain));
        for (i = 0; i < MAX_IMAGES; i++)
            eyes[e].images[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
        XR_CHECK(xrEnumerateSwapchainImages(
            eyes[e].swapchain, MAX_IMAGES, &eyes[e].image_count,
            (XrSwapchainImageBaseHeader *)eyes[e].images));
        printf("eye %u: %ux%u, %u images\n", e, eyes[e].width, eyes[e].height,
               eyes[e].image_count);
        create_pattern((int)e);
    }
}

static void barrier(VkImage img, VkImageLayout from, VkImageLayout to,
                    VkAccessFlags sa, VkAccessFlags da,
                    VkPipelineStageFlags ss, VkPipelineStageFlags ds)
{
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = from;
    b.newLayout = to;
    b.srcAccessMask = sa;
    b.dstAccessMask = da;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cmd, ss, ds, 0, 0, NULL, 0, NULL, 1, &b);
}

/* Copy the eye's pattern into the acquired swapchain image; flash it once a
 * second so frame progress is visible. */
static void render_eye(int e, VkImage img, double t)
{
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkBufferImageCopy copy = {0};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    float pulse = (float)(0.5 + 0.5 * sin(t * 2.0 * M_PI));
    VkClearColorValue band = {{pulse, pulse, pulse, 1.0f}};
    VkImageSubresourceRange rng = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkResetCommandBuffer(cmd, 0));
    VK_CHECK(vkBeginCommandBuffer(cmd, &bi));
    barrier(img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT);
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent.width = eyes[e].width;
    copy.imageExtent.height = eyes[e].height;
    copy.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(cmd, staging[e], img,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    /* Once per second the whole image flashes (vkCmdClearColorImage clears
     * entire subresources), so frame progress is visible in the headset. */
    if (pulse > 0.95f)
        vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             &band, 1, &rng);
    barrier(img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    VK_CHECK(vkEndCommandBuffer(cmd));

    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VK_CHECK(vkResetFences(vk_device, 1, &fence));
    VK_CHECK(vkQueueSubmit(vk_queue, 1, &si, fence));
    VK_CHECK(vkWaitForFences(vk_device, 1, &fence, VK_TRUE, UINT64_MAX));
}

static void log_head_pose(XrTime time)
{
    XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
    XrQuaternionf q;
    double yaw, pitch, roll;

    if (XR_FAILED(xrLocateSpace(view_space, local_space, time, &loc)))
        return;
    if (!(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
        printf("head: not tracked\n");
        return;
    }
    q = loc.pose.orientation;
    /* OpenXR: -Z forward, +Y up.  Yaw about Y, pitch about X, roll about Z. */
    yaw = atan2(2.0 * (q.w * q.y + q.x * q.z), 1.0 - 2.0 * (q.x * q.x + q.y * q.y));
    pitch = asin(fmax(-1.0, fmin(1.0, 2.0 * (q.w * q.x - q.y * q.z))));
    roll = atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.x * q.x + q.z * q.z));
    printf("head: pos %+.3f %+.3f %+.3f m  yaw %+6.1f pitch %+6.1f roll %+6.1f%s\n",
           loc.pose.position.x, loc.pose.position.y, loc.pose.position.z,
           yaw * 180.0 / M_PI, pitch * 180.0 / M_PI, roll * 180.0 / M_PI,
           (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)
               ? "" : "  (position not tracked)");
    fflush(stdout);
}

/* Returns 0 when the application should exit. */
static int poll_events(void)
{
    XrEventDataBuffer ev = {XR_TYPE_EVENT_DATA_BUFFER};

    while (xrPollEvent(instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const XrEventDataSessionStateChanged *sc =
                (const XrEventDataSessionStateChanged *)&ev;
            printf("session state: %d\n", (int)sc->state);
            if (sc->state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi = {XR_TYPE_SESSION_BEGIN_INFO};
                bi.primaryViewConfigurationType =
                    XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                XR_CHECK(xrBeginSession(session, &bi));
                session_running = 1;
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
    XrViewLocateInfo vli = {XR_TYPE_VIEW_LOCATE_INFO};
    XrViewState vs = {XR_TYPE_VIEW_STATE};
    XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    XrCompositionLayerProjectionView pv[2] = {
        {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
        {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    XrCompositionLayerProjection layer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    const XrCompositionLayerBaseHeader *layers[1];
    static XrTime last_log;
    uint32_t nviews = 0, e;
    double t;

    XR_CHECK(xrWaitFrame(session, &fwi, &fs));
    XR_CHECK(xrBeginFrame(session, &fbi));
    fei.displayTime = fs.predictedDisplayTime;
    fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;

    if (fs.shouldRender) {
        vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        vli.displayTime = fs.predictedDisplayTime;
        vli.space = local_space;
        XR_CHECK(xrLocateViews(session, &vli, &vs, 2, &nviews, views));
        t = (double)fs.predictedDisplayTime * 1e-9;
        for (e = 0; e < 2; e++) {
            XrSwapchainImageAcquireInfo ai = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            uint32_t idx;
            XR_CHECK(xrAcquireSwapchainImage(eyes[e].swapchain, &ai, &idx));
            wi.timeout = XR_INFINITE_DURATION;
            XR_CHECK(xrWaitSwapchainImage(eyes[e].swapchain, &wi));
            render_eye((int)e, eyes[e].images[idx].image, t);
            XR_CHECK(xrReleaseSwapchainImage(eyes[e].swapchain, &ri));
            pv[e].pose = views[e].pose;
            pv[e].fov = views[e].fov;
            pv[e].subImage.swapchain = eyes[e].swapchain;
            pv[e].subImage.imageRect.extent.width = (int32_t)eyes[e].width;
            pv[e].subImage.imageRect.extent.height = (int32_t)eyes[e].height;
        }
        layer.space = local_space;
        layer.viewCount = 2;
        layer.views = pv;
        layers[0] = (const XrCompositionLayerBaseHeader *)&layer;
        fei.layerCount = 1;
        fei.layers = layers;
        if (fs.predictedDisplayTime - last_log >= 1000000000) {
            last_log = fs.predictedDisplayTime;
            log_head_pose(fs.predictedDisplayTime);
        }
    }
    XR_CHECK(xrEndFrame(session, &fei));
}

int main(void)
{
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    create_instance();
    create_vulkan();
    create_session();
    create_swapchains();
    printf("running; Ctrl-C to quit\n");
    fflush(stdout);

    while (poll_events()) {
        if (quit_requested && session_running) {
            xrRequestExitSession(session);
            quit_requested = 0;
        }
        if (session_running)
            frame();
        else {
            struct timespec ts = {0, 10 * 1000 * 1000};
            nanosleep(&ts, NULL);
        }
    }
    if (vk_device)
        vkDeviceWaitIdle(vk_device);
    xrDestroySession(session);
    xrDestroyInstance(instance);
    printf("exited\n");
    return 0;
}
