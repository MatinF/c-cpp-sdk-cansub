/* SPDX-License-Identifier: MIT */

/* Linux: SOCK_NONBLOCK, SOCK_CLOEXEC, MSG_NOSIGNAL, TCP_USER_TIMEOUT and eventfd need the GNU declarations, which
 * strict C11 (-std=c11) hides. Must come before any include. */
#define _GNU_SOURCE

/***********************************************************************************************************************
 * Includes.
 **********************************************************************************************************************/
/* Standard includes. */
#include <assert.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <stdbool.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

/* Third-party includes. */
#include <pthread.h>

/* Project includes. */
#include "os.h"

/***********************************************************************************************************************
 * External declarations.
 **********************************************************************************************************************/

/***********************************************************************************************************************
 * Public variable definition.
 **********************************************************************************************************************/

/***********************************************************************************************************************
 * Private definitions.
 **********************************************************************************************************************/

/* Dead peer detection: First probe after 5 s idle, then every 2 s, give up after 3 lost probes (~11 s). */
#define GLUE_KEEPALIVE_IDLE_S   5
#define GLUE_KEEPALIVE_INTVL_S  2
#define GLUE_KEEPALIVE_CNT      3

/* Bound unacknowledged sent data to the same time as the keep-alive. */
#define GLUE_USER_TIMEOUT_MS    ((GLUE_KEEPALIVE_IDLE_S + GLUE_KEEPALIVE_INTVL_S * GLUE_KEEPALIVE_CNT) * 1000)

/***********************************************************************************************************************
 * Private type definitions.
 **********************************************************************************************************************/

/***********************************************************************************************************************
* Private variable definitions.
***********************************************************************************************************************/

/***********************************************************************************************************************
 * Private function declarations.
 **********************************************************************************************************************/

static void *trampoline(void *arg);
static bool set_int_option(glue_socket s, int level, int name, int value);

/***********************************************************************************************************************
* Public function definitions.
***********************************************************************************************************************/

int glue_lock_init(glue_lock *lock)
{
    assert(lock != NULL);
    return pthread_mutex_init(lock, NULL);
}

void glue_lock_destroy(glue_lock *lock)
{
    assert(lock != NULL);
    pthread_mutex_destroy(lock);
}

void glue_lock_acquire(glue_lock *lock)
{
    assert(lock != NULL);
    pthread_mutex_lock(lock);
}

void glue_lock_release(glue_lock *lock)
{
    assert(lock != NULL);
    pthread_mutex_unlock(lock);
}

int glue_cond_init(glue_cond *cond)
{
    pthread_condattr_t attr;
    int err = pthread_condattr_init(&attr);
    if (err == 0)
    {
        err = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        if (err == 0)
        {
            err = pthread_cond_init(cond, &attr);
        }
        (void)pthread_condattr_destroy(&attr);
    }
    return err;
}

void glue_cond_destroy(glue_cond *cond)
{
    (void)pthread_cond_destroy(cond);
}

void glue_cond_broadcast(glue_cond *cond)
{
    (void)pthread_cond_broadcast(cond);
}

int glue_cond_wait(glue_cond *cond, glue_lock *lock, uint64_t deadline)
{
    struct timespec ts;
    ts.tv_sec = (signed long)(deadline / 1000000000);
    ts.tv_nsec = (signed long)(deadline % 1000000000);

    return pthread_cond_timedwait(cond, lock, &ts);
}

int glue_thread_create(glue_thread *thread, void (*start_routine)(void *), void *arg)
{
    thread->arg = arg;
    thread->fn = start_routine;

    return pthread_create(&thread->handle, NULL, trampoline, thread);
}

void glue_thread_join(glue_thread *thread)
{
    (void)pthread_join(thread->handle, NULL);
}

uint64_t glue_now(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);

    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

bool glue_sleep_until(uint64_t deadline)
{
    struct timespec const ts = {
        .tv_sec = (time_t)(deadline / 1000000000ull),
        .tv_nsec = (long)(deadline % 1000000000ull),
    };

    return clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) != EINTR;
}

glue_io glue_resolve(char const *host, struct sockaddr_in *out)
{
    struct addrinfo const hints = {
        .ai_family   = AF_INET,
        .ai_socktype = SOCK_STREAM,
        .ai_flags    = AI_NUMERICSERV,
    };
    struct addrinfo *list = NULL;

    int const err = getaddrinfo(host, "443", &hints, &list);
    bool const found = (err == 0) && (list != NULL);
    if (found)
    {
        memcpy(out, list->ai_addr, sizeof(*out));
    }
    if (list != NULL)
    {
        freeaddrinfo(list);
    }
    return found ? GLUE_IO_OK : GLUE_IO_ERROR;
}

/***********************************************************************************************************************
* Public function definitions - Sockets.
***********************************************************************************************************************/

glue_io glue_net_init(void)
{
    return GLUE_IO_OK;
}

void glue_net_deinit(void)
{

}

glue_socket glue_socket_open(void)
{
    glue_socket result = GLUE_SOCKET_INVALID;
    glue_socket s = GLUE_SOCKET_INVALID;

    do
    {
        /* Non-blocking and close-on-exec are set atomically. */
        s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
        if (s == GLUE_SOCKET_INVALID)
        {
            break;
        }

        if (!set_int_option(s, IPPROTO_TCP, TCP_NODELAY, 1))
        {
            break;
        }

        /* Best effort, as on Windows: Without it, a lost device is only detected by the OS defaults (about 2 h). */
        (void)set_int_option(s, SOL_SOCKET, SO_KEEPALIVE, 1);
        (void)set_int_option(s, IPPROTO_TCP, TCP_KEEPIDLE, GLUE_KEEPALIVE_IDLE_S);
        (void)set_int_option(s, IPPROTO_TCP, TCP_KEEPINTVL, GLUE_KEEPALIVE_INTVL_S);
        (void)set_int_option(s, IPPROTO_TCP, TCP_KEEPCNT, GLUE_KEEPALIVE_CNT);
        (void)set_int_option(s, IPPROTO_TCP, TCP_USER_TIMEOUT, GLUE_USER_TIMEOUT_MS);

        result = s;
        s = GLUE_SOCKET_INVALID;
    } while (0);

    if (s != GLUE_SOCKET_INVALID)
    {
        glue_socket_close(s);
        s = GLUE_SOCKET_INVALID;
    }

    return result;
}

void glue_socket_close(glue_socket s)
{
    (void)close(s);
}

glue_io glue_socket_connect(glue_socket s, struct sockaddr_in const *addr)
{
    glue_io result = GLUE_IO_ERROR;

    if (connect(s, (struct sockaddr const *)addr, sizeof(*addr)) == 0)
    {
        result = GLUE_IO_OK;
    }
    else if (errno == EINPROGRESS)
    {
        result = GLUE_IO_AGAIN;
    }

    return result;
}

glue_io glue_socket_connect_result(glue_socket s)
{
    glue_io result = GLUE_IO_ERROR;
    int error = 0;
    socklen_t len = sizeof(error);

    if (getsockopt(s, SOL_SOCKET, SO_ERROR, &error, &len) == 0)
    {
        if (error == 0)
        {
            result = GLUE_IO_OK;
        }
        else if (error == EINPROGRESS)
        {
            result = GLUE_IO_AGAIN;
        }
    }

    return result;
}

glue_io glue_socket_send(glue_socket s, void const *buf, size_t len, size_t *moved)
{
    glue_io result = GLUE_IO_ERROR;

    ssize_t const bytes_sent = send(s, buf, len, MSG_NOSIGNAL);
    if (bytes_sent < 0)
    {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
        {
            result = GLUE_IO_AGAIN;
        }
    }
    else
    {
        *moved = (size_t)bytes_sent;
        result = GLUE_IO_OK;
    }

    return result;
}

glue_io glue_socket_recv(glue_socket s, void *buf, size_t len, size_t *moved)
{
    glue_io result = GLUE_IO_ERROR;

    ssize_t const bytes_received = recv(s, buf, len, 0);
    if (bytes_received < 0)
    {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
        {
            result = GLUE_IO_AGAIN;
        }
    }
    else if (bytes_received == 0)
    {
        result = GLUE_IO_CLOSED;
    }
    else
    {
        *moved = (size_t)bytes_received;
        result = GLUE_IO_OK;
    }

    return result;
}

int glue_poll(glue_pollfd *fds, size_t count, int timeout_ms)
{
    return poll(fds, (nfds_t)count, timeout_ms);
}

glue_io glue_wakeup_init(glue_wakeup *w)
{
    *w = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (*w < 0)
    {
        return GLUE_IO_ERROR;
    }

    return GLUE_IO_OK;
}

glue_socket glue_wakeup_handle(glue_wakeup const *w)
{
    return *w;
}

void glue_wakeup_destroy(glue_wakeup *w)
{
    close(*w);
    *w = -1;
}

void glue_wakeup_signal(glue_wakeup const *w)
{
    (void)eventfd_write(*w, 1);
}

void glue_wakeup_drain(glue_wakeup const *w)
{
    eventfd_t value;
    (void)eventfd_read(*w, &value);
}

/***********************************************************************************************************************
* Private function definitions.
***********************************************************************************************************************/

static void *trampoline(void *arg)
{
    glue_thread const *const thread = arg;
    thread->fn(thread->arg);
    return NULL;
}

static bool set_int_option(glue_socket s, int level, int name, int value)
{
    return setsockopt(s, level, name, &value, sizeof(value)) == 0;
}