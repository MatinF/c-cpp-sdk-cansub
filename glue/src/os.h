/* SPDX-License-Identifier: MIT */

#ifndef CANSUB_LIBRARY_GLUE_OS_H
#define CANSUB_LIBRARY_GLUE_OS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)

/* WSAPoll() and the condition variables need Windows 7 or later. MinGW may default to an older target. */
#if !defined(_WIN32_WINNT) || (_WIN32_WINNT < 0x0601)
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

typedef SRWLOCK                                 glue_lock;
typedef CONDITION_VARIABLE                      glue_cond;
typedef SOCKET                                  glue_socket;
/** Wake-up: a connected loopback TCP pair. WSAPoll() does not return for a datagram that arrives during the call. */
typedef struct glue_wakeup
{
    SOCKET read;
    SOCKET write;
} glue_wakeup;
typedef WSAPOLLFD                               glue_pollfd;

#define GLUE_SOCKET_INVALID INVALID_SOCKET

typedef struct glue_thread
{
    HANDLE handle;
    void (*fn)(void *arg);
    void *arg;
} glue_thread;

#else

#include <poll.h>
#include <pthread.h>
#include <netinet/in.h>
#include <sys/socket.h>

typedef pthread_mutex_t                         glue_lock;
typedef pthread_cond_t                          glue_cond;
typedef int                                     glue_socket;
typedef int                                     glue_wakeup;
typedef struct pollfd                           glue_pollfd;

#define GLUE_SOCKET_INVALID (-1)

typedef struct glue_thread
{
    pthread_t handle;
    void (*fn)(void *arg);
    void *arg;
} glue_thread;

#endif

/** Status of a socket operation. */
typedef enum glue_io
{
    /** Done. */
    GLUE_IO_OK,
    /** Would block. */
    GLUE_IO_AGAIN,
    /** Closed by the remote. */
    GLUE_IO_CLOSED,
    /** Failed. */
    GLUE_IO_ERROR,
} glue_io;

/* Lock and condition variable. Times are in ns from glue_now(). */
int glue_lock_init(glue_lock *lock);
void glue_lock_destroy(glue_lock *lock);
void glue_lock_acquire(glue_lock *lock);
void glue_lock_release(glue_lock *lock);

int glue_cond_init(glue_cond *cond);
void glue_cond_destroy(glue_cond *cond);
void glue_cond_broadcast(glue_cond *cond);
/** Wait until signaled or the deadline passes. Returns 0 when signaled, non-zero on timeout. */
int glue_cond_wait(glue_cond *cond, glue_lock *lock, uint64_t deadline);

int glue_thread_create(glue_thread *thread, void (*start_routine)(void *), void *arg);
void glue_thread_join(glue_thread *thread);

uint64_t glue_now(void);
bool glue_sleep_until(uint64_t deadline);

/**
 * Run any startup code required for the OS sockets. Can be called multiple times, each paired with glue_net_deinit().
 *
 * @return GLUE_IO_OK on success.
 */
glue_io glue_net_init(void);

/** Balance one successful glue_net_init(). */
void glue_net_deinit(void);

/** Resolve an IPv4 host with port 443. Requires glue_net_init(). */
glue_io glue_resolve(char const *host, struct sockaddr_in *out);

/**
 * Create a TCP socket: non-blocking, TCP_NODELAY, TCP keep-alive, not inherited by child processes and without
 * SIGPIPE.
 *
 * @return Socket, or GLUE_SOCKET_INVALID on error.
 */
glue_socket glue_socket_open(void);
void glue_socket_close(glue_socket s);

/** Start a non-blocking connect. GLUE_IO_AGAIN means in progress. */
glue_io glue_socket_connect(glue_socket s, struct sockaddr_in const *addr);
/** Result of a connect after the socket reported an event. */
glue_io glue_socket_connect_result(glue_socket s);

/** Send or receive. moved is only set on GLUE_IO_OK. */
glue_io glue_socket_send(glue_socket s, void const *buf, size_t len, size_t *moved);
glue_io glue_socket_recv(glue_socket s, void *buf, size_t len, size_t *moved);

/* Wake-up object for poll: eventfd on Linux, a loopback TCP pair on Windows. */
glue_io glue_wakeup_init(glue_wakeup *w);
/** The socket or descriptor to poll for readable. */
glue_socket glue_wakeup_handle(glue_wakeup const *w);
void glue_wakeup_destroy(glue_wakeup *w);
void glue_wakeup_signal(glue_wakeup const *w);
void glue_wakeup_drain(glue_wakeup const *w);

/** poll() / WSAPoll(). Returns the number of ready entries, 0 on timeout, -1 on error. timeout_ms < 0 waits forever. */
int glue_poll(glue_pollfd *fds, size_t count, int timeout_ms);

#endif // CANSUB_LIBRARY_GLUE_OS_H
