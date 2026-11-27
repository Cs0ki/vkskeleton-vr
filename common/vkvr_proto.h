/*
 * Protocol between vkvr-bridge (64-bit, OpenXR) and the game module
 * (32-bit, inside vkskeleton-vr.so).  Only 32-bit fields, so the layout is
 * identical in both builds.
 *
 * 1. The game connects to the abstract Unix socket "vkvr-<uid>" (see
 *    vkvr_socket_addr) and sends vkvr_hello.
 * 2. The bridge answers with vkvr_setup plus file descriptors (SCM_RIGHTS):
 *    [0] shared memory (struct vkvr_shm), [1..VKVR_IMAGES] exportable
 *    VkDeviceMemory (OPAQUE_FD, dedicated) for the frame images.
 * 3. Bridge -> game: the current head pose and each eye's pose relative to
 *    the head plus its field of view (pose_seq seqlock).
 *    Game -> bridge: the newest finished frame image (both eyes side by
 *    side at the top, left eye at x = 0; the HUD below them at y = eye_h),
 *    and the head pose, eye poses and fields of view it was rendered with
 *    (frame_seq seqlock).  The bridge also publishes controller input.  The bridge
 *    marks the image it is copying in `in_use`; the game never writes the
 *    published (`latest`) or in-use image.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* Abstract socket (no file): Steam's container gives the game a private
 * /run/user/<uid>, so a socket file there is invisible to it, but abstract
 * sockets live in the network namespace, which the container shares. */
static inline socklen_t vkvr_socket_addr(struct sockaddr_un *a)
{
    int n;
    memset(a, 0, sizeof(*a));
    a->sun_family = AF_UNIX;
    n = snprintf(a->sun_path + 1, sizeof(a->sun_path) - 1, "vkvr-%u",
                 (unsigned)getuid());
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
}
#define VKVR_MAGIC 0x52564b56u /* "VKVR" */
#define VKVR_VERSION 10u
#define VKVR_IMAGES 3u
#define VKVR_NONE 0xffffffffu

#define VKVR_BTN_ATTACK     (1u << 0)
#define VKVR_BTN_ATTACK2    (1u << 1)
#define VKVR_BTN_JUMP       (1u << 2)
#define VKVR_BTN_DUCK       (1u << 3)
#define VKVR_BTN_USE        (1u << 4)
#define VKVR_BTN_RELOAD     (1u << 5)
#define VKVR_BTN_FLASHLIGHT (1u << 6)
#define VKVR_BTN_RECENTER   (1u << 7)
#define VKVR_BTN_WHEEL      (1u << 8)   /* weapon wheel (handled by the bridge) */

#define VKVR_SLOTS 7        /* wheel without a weapon list: slot1..7 */
#define VKVR_WHEEL_MAX 32   /* weapons on the wheel (up to 3 rings) */
#define VKVR_ICON_W 192     /* weapon icon (HUD sprite) size limit */
#define VKVR_ICON_H 64

/* Wrist panel image drawn by the game, RGB premultiplied (seq seqlock) */
#define VKVR_PANEL_W 640
#define VKVR_PANEL_H 160
struct vkvr_panel {
    uint32_t seq, w, h;
    uint8_t rgba[VKVR_PANEL_W * VKVR_PANEL_H * 4];
};

/* A floating quad the bridge showed: image `src` (VKVR_SRC_*), its pixel
 * rect, pose in LOCAL space (x,y,z,w quaternion; metres), size (metres). */
#define VKVR_SRC_ATLAS 1
#define VKVR_SRC_CHAT 2
#define VKVR_SRC_VITALS 3
#define VKVR_SRC_LABEL 4
#define VKVR_MIRROR_MAX 40
#define VKVR_ATLAS_MAX_W 896
#define VKVR_ATLAS_MAX_H 1536
struct vkvr_mirror_quad {
    uint32_t src;
    int32_t x, y, w, h;
    float q[4], p[3];
    float size_w, size_h;
};

/* A wheel entry's icon: RGB premultiplied, A = coverage (0 = additive). */
struct vkvr_icon {
    uint32_t w, h;
    uint8_t rgba[VKVR_ICON_W * VKVR_ICON_H * 4];
};

struct vkvr_hello {
    uint32_t magic, version;
    uint32_t width, height;     /* game window size = HUD size */
};

struct vkvr_setup {
    uint32_t magic, version;
    uint32_t width, height;     /* frame image: eyes, HUD below */
    uint32_t eye_w, eye_h;      /* one eye */
    uint32_t hud_w, hud_h;
    uint32_t format;            /* VkFormat of the frame images */
    uint32_t image_count;       /* VKVR_IMAGES */
    uint32_t mem_size[VKVR_IMAGES];
    uint32_t mem_type_index[VKVR_IMAGES];
    uint8_t device_uuid[16];    /* must match the game's physical device */
};

struct vkvr_shm {
    uint32_t magic, version;
    /* bridge -> game */
    uint32_t pose_seq;          /* odd while being written */
    uint32_t pose_valid;
    float pose_q[4];            /* head orientation x,y,z,w (OpenXR LOCAL) */
    float pose_p[3];            /* head position, metres */
    float eye_q[2][4];          /* eye poses relative to the head (VIEW space) */
    float eye_p[2][3];
    float eye_tan[2][4];        /* left, right, down, up tangents per eye */
    float move[2], turn[2];     /* thumbsticks, -1..1 (x right, y forward) */
    uint32_t buttons;           /* VKVR_BTN_* held */
    float hand_q[2][4];         /* controller aim poses (LOCAL), 0 left 1 right */
    float hand_p[2][3];
    uint32_t hand_valid[2];
    uint32_t select_seq;        /* bumped when the weapon wheel picks */
    uint32_t select_index;      /* wheel entry (or slot - 1 without a list) */
    uint32_t select_list;       /* wheel_seq of the list it was picked from */
    /* settings (the game gets no environment) */
    uint32_t smooth_turn;
    float vm_offset[3];         /* viewmodel grip in eye space, game units */
    uint32_t in_use;            /* image the bridge is copying, or VKVR_NONE */
    /* game -> bridge */
    uint32_t frame_seq;         /* odd while being written */
    uint32_t latest;            /* newest finished image, or VKVR_NONE */
    uint32_t frame_count;
    float frame_q[4];           /* head pose the frame was rendered with */
    float frame_p[3];
    float frame_eye_q[2][4];    /* eye poses / fov it was rendered with */
    float frame_eye_p[2][3];
    float frame_eye_tan[2][4];
    uint32_t frame_has_hud;
    /* the player's weapons for the wheel (wheel_seq seqlock) */
    uint32_t wheel_seq;
    uint32_t wheel_count;       /* 0: no weapon list, use slot1..7 */
    struct vkvr_icon wheel_icon[VKVR_WHEEL_MAX];
    /* left wrist: health/armour (inside of the wrist), chat (like a watch) */
    struct vkvr_panel vitals, chat;
    /* who/what you aim at (the game's status text): name, health; floats
     * at label_pos (LOCAL space, metres) while label_on */
    struct vkvr_panel label;
    float label_pos[3];
    uint32_t label_on;
    /* for the game's vrview window: the weapon wheel image the bridge drew,
     * and the floating quads it showed this frame (mirror_seq seqlock) */
    uint32_t atlas_seq, atlas_w, atlas_h;
    uint8_t atlas[VKVR_ATLAS_MAX_W * VKVR_ATLAS_MAX_H * 4];
    uint32_t mirror_seq, mirror_count;
    struct vkvr_mirror_quad mirror[VKVR_MIRROR_MAX];
};
