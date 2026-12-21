/*
 * Platform helpers shared by vkvr-bridge and the game module.
 *
 * Abstract Unix socket, fds passed with SCM_RIGHTS, memfd shm.
 */
#pragma once
#include <stdint.h>

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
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

static inline double vkvr_now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static inline void vkvr_sleep_ms(unsigned ms)
{
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}
