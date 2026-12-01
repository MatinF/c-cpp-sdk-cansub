/* SPDX-License-Identifier: MIT */

/***********************************************************************************************************************
 * Includes.
 **********************************************************************************************************************/
/* Standard includes. */
#include <limits.h>
#include <process.h>
#include <string.h>

/* Project includes. */
#include "os.h"

#include <mstcpip.h>

/***********************************************************************************************************************
 * Private definitions.
 **********************************************************************************************************************/

/* Dead peer detection: First probe after 5 s idle, then every 2 s (Windows sends 10 probes, so ~25 s). */
#define GLUE_KEEPALIVE_IDLE_MS  5000
#define GLUE_KEEPALIVE_INTVL_MS 2000
#define GLUE_KEEPALIVE_CNT      3

/***********************************************************************************************************************
 * Private function declarations.
 **********************************************************************************************************************/

static unsigned __stdcall trampoline(void *arg);
static SOCKET open_socket(int type, int protocol);

/***********************************************************************************************************************
 * Public function definitions.
 **********************************************************************************************************************/

int glue_lock_init(glue_lock *lock)
{
    InitializeSRWLock(lock);
    return 0;
}

void glue_lock_destroy(glue_lock *lock)
{
    /* SRW locks need no cleanup. */
    (void)lock;
}

void glue_lock_acquire(glue_lock *lock)
{
    AcquireSRWLockExclusive(lock);
}

void glue_lock_release(glue_lock *lock)
{
    ReleaseSRWLockExclusive(lock);
}

int glue_cond_init(glue_cond *cond)
{
    InitializeConditionVariable(cond);
    return 0;
}

void glue_cond_destroy(glue_cond *cond)
{
    /* Condition variables need no cleanup. */
    (void)cond;
}

void glue_cond_broadcast(glue_cond *cond)
{
    WakeAllConditionVariable(cond);
}

int glue_cond_wait(glue_cond *cond, glue_lock *lock, uint64_t deadline)
{
    uint64_t const now = glue_now();
    if (now >= deadline)
    {
        return 1;
    }

    /* Round up, so the deadline has passed on a timeout. Stay below INFINITE. */
    uint64_t ms = (deadline - now + 999999ull) / 1000000ull;
    if (ms >= INFINITE)
    {
        ms = INFINITE - 1;
    }

    return SleepConditionVariableSRW(cond, lock, (DWORD)ms, 0) ? 0 : 1;
}

int glue_thread_create(glue_thread *thread, void (*start_routine)(void *), void *arg)
{
    thread->fn = start_routine;
    thread->arg = arg;
    thread->handle = (HANDLE)_beginthreadex(NULL, 0, trampoline, thread, 0, NULL);

    return (thread->handle != NULL) ? 0 : -1;
}

void glue_thread_join(glue_thread *thread)
{
    (void)WaitForSingleObject(thread->handle, INFINITE);
    (void)CloseHandle(thread->handle);
    thread->handle = NULL;
}

uint64_t glue_now(void)
{
    LARGE_INTEGER frequency;
    LARGE_INTEGER counter;
    (void)QueryPerformanceFrequency(&frequency);
    (void)QueryPerformanceCounter(&counter);

    uint64_t const f = (uint64_t)frequency.QuadPart;
    uint64_t const c = (uint64_t)counter.QuadPart;

    /* Split to avoid overflowing c * 1e9. */
    return (c / f) * 1000000000ull + ((c % f) * 1000000000ull) / f;
}

bool glue_sleep_until(uint64_t deadline)
{
    uint64_t now = glue_now();
    while (now < deadline)
    {
        Sleep((DWORD)((deadline - now + 999999ull) / 1000000ull));
        now = glue_now();
    }

    return true;
}

glue_io glue_net_init(void)
{
    WSADATA data;
    return (WSAStartup(MAKEWORD(2, 2), &data) == 0) ? GLUE_IO_OK : GLUE_IO_ERROR;
}

void glue_net_deinit(void)
{
    (void)WSACleanup();
}

glue_io glue_resolve(char const *host, struct sockaddr_in *out)
{
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICSERV;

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

glue_socket glue_socket_open(void)
{
    glue_socket const s = open_socket(SOCK_STREAM, IPPROTO_TCP);
    if (s == GLUE_SOCKET_INVALID)
    {
        return GLUE_SOCKET_INVALID;
    }

    u_long non_blocking = 1;
    BOOL const enable = TRUE;
    struct tcp_keepalive keepalive = {
        .onoff = 1,
        .keepalivetime = GLUE_KEEPALIVE_IDLE_MS,
        .keepaliveinterval = GLUE_KEEPALIVE_INTVL_MS,
    };
    DWORD returned = 0;

    if ((ioctlsocket(s, FIONBIO, &non_blocking) != 0) ||
        (setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char const *)&enable, sizeof(enable)) != 0))
    {
        (void)closesocket(s);
        return GLUE_SOCKET_INVALID;
    }

    /* Best effort: Without it, a lost device is only detected by the OS defaults (about 2 h). */
    if (WSAIoctl(s, SIO_KEEPALIVE_VALS, &keepalive, sizeof(keepalive), NULL, 0, &returned, NULL, NULL) != 0)
    {
        (void)setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (char const *)&enable, sizeof(enable));
    }

#if defined(TCP_KEEPCNT)
    /* Windows 10 1703 and later. Older systems keep their fixed probe count. */
    DWORD const count = GLUE_KEEPALIVE_CNT;
    (void)setsockopt(s, IPPROTO_TCP, TCP_KEEPCNT, (char const *)&count, sizeof(count));
#endif

    return s;
}

void glue_socket_close(glue_socket s)
{
    (void)closesocket(s);
}

glue_io glue_socket_connect(glue_socket s, struct sockaddr_in const *addr)
{
    if (connect(s, (struct sockaddr const *)addr, sizeof(*addr)) == 0)
    {
        return GLUE_IO_OK;
    }

    return (WSAGetLastError() == WSAEWOULDBLOCK) ? GLUE_IO_AGAIN : GLUE_IO_ERROR;
}

glue_io glue_socket_connect_result(glue_socket s)
{
    int error = 0;
    int len = sizeof(error);

    if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&error, &len) != 0)
    {
        return GLUE_IO_ERROR;
    }

    return (error == 0) ? GLUE_IO_OK : GLUE_IO_ERROR;
}

glue_io glue_socket_send(glue_socket s, void const *buf, size_t len, size_t *moved)
{
    int const size = (len > INT_MAX) ? INT_MAX : (int)len;
    int const sent = send(s, (char const *)buf, size, 0);
    if (sent == SOCKET_ERROR)
    {
        return (WSAGetLastError() == WSAEWOULDBLOCK) ? GLUE_IO_AGAIN : GLUE_IO_ERROR;
    }

    *moved = (size_t)sent;
    return GLUE_IO_OK;
}

glue_io glue_socket_recv(glue_socket s, void *buf, size_t len, size_t *moved)
{
    int const size = (len > INT_MAX) ? INT_MAX : (int)len;
    int const received = recv(s, (char *)buf, size, 0);
    if (received == SOCKET_ERROR)
    {
        return (WSAGetLastError() == WSAEWOULDBLOCK) ? GLUE_IO_AGAIN : GLUE_IO_ERROR;
    }
    if (received == 0)
    {
        return GLUE_IO_CLOSED;
    }

    *moved = (size_t)received;
    return GLUE_IO_OK;
}

int glue_poll(glue_pollfd *fds, size_t count, int timeout_ms)
{
    int const result = WSAPoll(fds, (ULONG)count, timeout_ms);
    return (result == SOCKET_ERROR) ? -1 : result;
}

glue_io glue_wakeup_init(glue_wakeup *w)
{
    /* Windows has no eventfd that WSAPoll() accepts, so connect two TCP sockets over the loopback. A listener on an
     * ephemeral port is only open until the pair is connected. */
    glue_io result = GLUE_IO_ERROR;
    struct sockaddr_in addr;
    int len = sizeof(addr);
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    SOCKET const listener = open_socket(SOCK_STREAM, IPPROTO_TCP);
    w->read = GLUE_SOCKET_INVALID;
    w->write = open_socket(SOCK_STREAM, IPPROTO_TCP);

    do
    {
        if ((listener == GLUE_SOCKET_INVALID) || (w->write == GLUE_SOCKET_INVALID))
        {
            break;
        }

        if ((bind(listener, (struct sockaddr const *)&addr, sizeof(addr)) != 0) ||
            (getsockname(listener, (struct sockaddr *)&addr, &len) != 0) || (listen(listener, 1) != 0) ||
            (connect(w->write, (struct sockaddr const *)&addr, sizeof(addr)) != 0))
        {
            break;
        }

        /* Only accept our own write socket, not another local process that connected in the meantime. */
        struct sockaddr_in local;
        struct sockaddr_in peer;
        int local_len = sizeof(local);
        int peer_len = sizeof(peer);
        w->read = accept(listener, (struct sockaddr *)&peer, &peer_len);
        if ((w->read == GLUE_SOCKET_INVALID) || (getsockname(w->write, (struct sockaddr *)&local, &local_len) != 0) ||
            (peer.sin_port != local.sin_port) || (peer.sin_addr.s_addr != local.sin_addr.s_addr))
        {
            break;
        }

        u_long non_blocking = 1;
        BOOL const enable = TRUE;
        if ((ioctlsocket(w->read, FIONBIO, &non_blocking) != 0) ||
            (ioctlsocket(w->write, FIONBIO, &non_blocking) != 0) ||
            (setsockopt(w->write, IPPROTO_TCP, TCP_NODELAY, (char const *)&enable, sizeof(enable)) != 0))
        {
            break;
        }

        result = GLUE_IO_OK;
    } while (0);

    if (listener != GLUE_SOCKET_INVALID)
    {
        (void)closesocket(listener);
    }
    if (result != GLUE_IO_OK)
    {
        glue_wakeup_destroy(w);
    }

    return result;
}

glue_socket glue_wakeup_handle(glue_wakeup const *w)
{
    return w->read;
}

void glue_wakeup_destroy(glue_wakeup *w)
{
    if (w->read != GLUE_SOCKET_INVALID)
    {
        (void)closesocket(w->read);
    }
    if (w->write != GLUE_SOCKET_INVALID)
    {
        (void)closesocket(w->write);
    }
    w->read = GLUE_SOCKET_INVALID;
    w->write = GLUE_SOCKET_INVALID;
}

void glue_wakeup_signal(glue_wakeup const *w)
{
    /* A full buffer already holds a pending wake-up, so a failed send is harmless. */
    char const byte = 1;
    (void)send(w->write, &byte, 1, 0);
}

void glue_wakeup_drain(glue_wakeup const *w)
{
    char buffer[64];
    while (recv(w->read, buffer, sizeof(buffer), 0) > 0)
    {
    }
}

/***********************************************************************************************************************
 * Private function definitions.
 **********************************************************************************************************************/

/** A socket not inherited by child processes the host starts. Windows 7 without KB2533623 lacks the flag. */
static SOCKET open_socket(int type, int protocol)
{
    SOCKET s = WSASocketW(AF_INET, type, protocol, NULL, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if ((s == INVALID_SOCKET) && (WSAGetLastError() == WSAEINVAL))
    {
        s = WSASocketW(AF_INET, type, protocol, NULL, 0, 0);
    }
    return s;
}

static unsigned __stdcall trampoline(void *arg)
{
    glue_thread const *const thread = arg;
    thread->fn(thread->arg);
    return 0;
}
