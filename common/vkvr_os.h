/*
 * Platform helpers shared by vkvr-bridge and the game module.
 *
 * Linux:   abstract Unix socket, fds passed with SCM_RIGHTS, memfd shm.
 * Windows: named pipe, NT handles duplicated into the game process,
 *          CreateFileMapping shm.  The same code runs on native Windows and
 *          under Proton, where both processes must share one Wine prefix (so
 *          the game starts the bridge itself; see vkvr_game.c).
 */
#pragma once
#include <stdint.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#define VKVR_PIPE_NAME "\\\\.\\pipe\\vkvr"

static inline double vkvr_now_s(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)freq.QuadPart;
}

static inline void vkvr_sleep_ms(unsigned ms) { Sleep(ms); }

#else /* Linux */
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
#endif
