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
 *    side, left eye at x = 0), and the head pose, eye poses and fields of
 *    view it was rendered with (frame_seq seqlock).  The bridge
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
#define VKVR_VERSION 2u
#define VKVR_IMAGES 3u
#define VKVR_NONE 0xffffffffu

struct vkvr_hello {
    uint32_t magic, version;
    uint32_t width, height;     /* game frame size */
};

struct vkvr_setup {
    uint32_t magic, version;
    uint32_t width, height;     /* frame image: two eyes side by side */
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
};
