/* SPDX-License-Identifier: MIT */

#ifndef CANSUB_LIBRARY_glue__OS_H
#define CANSUB_LIBRARY_glue__OS_H

#include <stdint.h>
#include <stddef.h>

#if defined(_WIN32)

typedef SOCKET glue_socket;
#define GLUE_SOCKET_INVALID INVALID_SOCKET

#else

#include <poll.h>
#include <pthread.h>
#include <netinet/in.h>
#include <sys/eventfd.h>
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

int glue_lock_init(glue_lock *lock);
void glue_lock_destroy(glue_lock *lock);
void glue_lock_acquire(glue_lock *lock);
void glue_lock_release(glue_lock *lock);

int glue_cond_init(glue_cond *cond);
void glue_cond_destroy(glue_cond *cond);
void glue_cond_signal(glue_cond *cond);
int glue_cond_wait(glue_cond *cond, glue_lock *lock, uint64_t deadline);

int glue_thread_create(glue_thread *thread, void (*start_routine)(void *), void *arg);
void glue_thread_join(glue_thread *thread);

int glue_resolve(char const *host, struct sockaddr_in *out);

uint64_t glue_now(void);
bool glue_sleep_until(uint64_t deadline);

/** Status enum for sockets */
typedef enum glue_io
{
    /** Done */
    GLUE_IO_OK,
    /** Would block */
    GLUE_IO_AGAIN,
    /** Closed */
    GLUE_IO_CLOSED,
    GLUE_IO_ERROR,
} glue_io;

/**
 * Run any startup code required for the OS sockets.
 * Can be called multiple times, but must be paired with a call to glue_net_deinit().
 *
 * @return Status of the operation.
 */
int glue_net_init(void);

/**
 * Run any shutdown code required for the OS sockets.
 */
void glue_net_deinit(void);

/**
 * Create a net TCP socket.
 *
 * Set the socket to non-blocking, TCP_NODELAY, SO_KEEPALIVE, and CLOEXEC/NOSIGPIPE.
 *
 * @return Created socket handle, or GLUE_SOCKET_INVALID on error.
 */
glue_socket glue_socket_open(void);

/**
 * Close a socket.
 *
 * @param s Socket handle.
 */
void glue_socket_close(glue_socket s);

/**
 * Start a connection attempt.
 *
 * @param s Socket handle.
 * @param addr Remote address.
 * @return Status of the connection attempt (async).
 */
glue_io glue_socket_connect(glue_socket s, struct sockaddr_in const *addr);

/**
 * Read out the status of a connection attempt.
 *
 * @param s Socket handle.
 * @return Connect attempt status.
 */
glue_io glue_socket_connect_result(glue_socket s);

/**
 * Send data over a socket.
 *
 * @param s Socket handle.
 * @param buf Buffer to send.
 * @param len Length of buffer.
 * @param moved How many bytes were sent. Only set on GLUE_IO_OK.
 * @return Status of the operation.
 */
glue_io glue_socket_send(glue_socket s, void const *buf, size_t len, size_t *moved);

/**
 * Receive data over a socket.
 *
 * @param s Socket handle.
 * @param buf Buffer to receive into.
 * @param len Available size of buffer.
 * @param moved How many bytes were received. Only set on GLUE_IO_OK.
 * @return Status of the operation.
 */
glue_io glue_socket_recv(glue_socket s, void *buf, size_t len, size_t *moved);

/* Wake-up object: eventfd on Linux, loopback UDP on Windows. */
glue_io glue_wakeup_init(glue_wakeup *w);
void glue_wakeup_destroy(glue_wakeup *w);
void glue_wakeup_signal(glue_wakeup const *w);
void glue_wakeup_drain(glue_wakeup const *w);

/* poll() / WSAPoll(). Returns the number of ready entries, 0 on timeout, -1 on error. */
int glue_poll(glue_pollfd *fds, size_t count, int timeout_ms);

#endif // CANSUB_LIBRARY_glue__OS_H
