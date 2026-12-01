# Socket glue: Shared-lock design

This example shows how the transport handling of libcansub can move into a small helper, the socket glue. The glue owns the sockets and an I/O thread. The host keeps using the libcansub API directly for everything else: frames, requests, state and errors.

Both share one `cansub_ctx`. A lock serializes every call on it, as the header requires (`cansub_conventions`, threading).

## Goals

- Show a complete, correct transport implementation: connect, sink, drain, close, failure and timeouts.
- Keep the glue API small. The host should not need a wrapper for every libcansub function.
- Leave the libcansub API visible to the host, since the example is a reference for using it.

## Non-goals

- A full wrapper for hosts that cannot call libcansub themselves, e.g. LabVIEW or MATLAB. Such a wrapper can be built on top of this glue later, without changing it.
- IPv6. The device only speaks IPv4.
- JSON handling for REST bodies. That stays with the host.

## Responsibilities

| Area                                                       | Glue | Host |
|------------------------------------------------------------|------|------|
| `cansub_library_init()` and `cansub_library_deinit()`      | Yes  |      |
| Name resolution of `options->host`                         | Yes  |      |
| `cansub_context_create()` and `cansub_context_destroy()`   | Yes  |      |
| Sockets, `poll()` and the I/O thread                       | Yes  |      |
| SINK, DRAIN, TRANSPORT_OPEN and TRANSPORT_CLOSE flags      | Yes  |      |
| TCP connect timeout and TCP keep-alive                     | Yes  |      |
| API version check (`GET /api/version`)                     |      | Yes  |
| `cansub_open()`, `cansub_close()`, `cansub_close_force()`  |      | Yes  |
| CAN_RX, CAN_TX, CONTROL_RESPONSE and CONTROL_REQUEST flags |      | Yes  |
| Timeouts for opening, requests and closing                 |      | Yes  |
| State and error reporting (`cansub_get_state()`, `cansub_error()`) |  | Yes  |

The glue calls `cansub_library_init()` itself, because it creates the context and the call is reference counted.

## Public API

```c
/* Resolve the host, create the context and start the I/O thread. Returns NULL on failure. */
cansub_glue_ctx *cansub_glue_create(cansub_context_options const *options);

/* Stop the I/O thread, abandon any open transport and destroy the context. Close the context first for a
 * graceful shutdown. */
void cansub_glue_destroy(cansub_glue_ctx *glue);

/* Take the lock and return the context. Any cansub_* call except those listed below is allowed until the
 * matching release. */
cansub_ctx *cansub_glue_acquire(cansub_glue_ctx *glue);

/* Release the lock and wake the I/O thread, so it picks up any transport work the host's calls created. */
void cansub_glue_release(cansub_glue_ctx *glue);

/* Wait without holding the lock until (ready & mask) != 0, the context state changes or the timeout expires.
 * Returns the ready flags at wake-up. */
cansub_ready cansub_glue_wait(cansub_glue_ctx *glue, cansub_ready mask, uint32_t timeout_ms);

/* Ask the I/O thread to end the transport of a stream without draining, e.g. when a host timeout expires.
 * Call while holding the lock. The transport ends on the next round of the I/O thread. */
void cansub_glue_end_transport(cansub_glue_ctx *glue, cansub_stream stream);
```

### Calls the host must not make

These belong to the glue. Calling them from the host breaks the transport state:

- `cansub_data_connected()`, `cansub_data_drain()`, `cansub_data_drain_peek()`, `cansub_data_drain_consume()`, `cansub_data_sink()`, `cansub_data_sink_space()` and `cansub_data_eof()`.
- `cansub_context_destroy()`. Use `cansub_glue_destroy()`.

### Why `cansub_glue_wait()` takes a mask

CAN_TX and CONTROL_REQUEST report capacity, not work. They stay set whenever the library can accept a frame or a request. Without a mask, a host that has nothing to send would wake immediately on every call and spin. A host that only receives passes `CANSUB_READY_CAN_RX | CANSUB_READY_CONTROL_RESPONSE`, and adds CAN_TX only while it has frames waiting.

## Threading

There are two kinds of threads:

- **The I/O thread** owns the sockets and the eventfd. It is the only thread that touches them.
- **Host threads** call the glue API. Any number may exist, but calls on the context are serialized by the lock.

The lock protects the `cansub_ctx`, the transport state and the stop and end-transport requests. A condition variable signals `cansub_glue_wait()`.

### The I/O loop

```c
while (true)
{
    lock();
    if (stop requested)
        break;                          /* Unlock first. */
    end requested transports();
    pump_transports();                  /* Only the four transport flags, see "Progress". */
    if (watched flags set or state changed)
        cond_broadcast();
    timeout = configure_poll();         /* 0 if the pump hit its cap, else the time to the next deadline. */
    unlock();

    poll(timeout);                      /* Never while holding the lock. */

    lock();
    handle_revents();                   /* Finish connects, handle hangups and errors, read the eventfd. */
    check deadlines();
    unlock();
}
```

`cansub_glue_release()`, `cansub_glue_end_transport()` and `cansub_glue_destroy()` write to the eventfd, so `poll()` returns at once.

### Progress

`pump_transports()` repeats while a pass moves something, up to a fixed cap:

- `recv()` returned data and the library accepted it.
- `send()` wrote bytes and they were consumed.
- A transport was opened, answered or ended.

`EAGAIN` from `recv()` or `send()` and a pending connect count as no progress. Unchanged flags are not the stop condition, since a flag can stay set while data moves.

### Lock discipline for the host

The I/O thread cannot move data while a host thread holds the lock. Hosts should hold it for short batches only: Read the frames that are there, send what is queued, then release. Never block or wait for I/O while holding it.

## Transport handling

Each stream has one transport with this state:

| Field           | Meaning                                                          |
|-----------------|------------------------------------------------------------------|
| `fd`            | The socket, -1 when there is none.                               |
| `connecting`    | A non-blocking `connect()` is in progress.                       |
| `want_read`     | `recv()` returned `EAGAIN`, so poll for `POLLIN`.                |
| `want_write`    | `send()` returned `EAGAIN`, so poll for `POLLOUT`.               |
| `remote_closed` | `recv()` returned 0.                                             |
| `deadline`      | When the connect times out, 0 when no timer runs.                |

The poll events are rebuilt from this state before every `poll()`: `POLLIN` for `want_read`, `POLLOUT` for `want_write` or `connecting`.

### Flags

- **TRANSPORT_OPEN:** If no connect is in progress, create a socket, set the options below and start a non-blocking `connect()`. An immediate success calls `cansub_data_connected()`. `EINPROGRESS` sets `connecting` and starts the connect deadline. Any other failure ends the transport.
- **DRAIN or TRANSPORT_CLOSE:** Peek, `send()` with `MSG_NOSIGNAL` and consume the bytes written. When TRANSPORT_CLOSE is set and the peek returns `CANSUB_RESULT_CLOSED`, end the transport. When TRANSPORT_CLOSE is set and there is no socket, end the transport at once.
- **SINK:** While there is a socket, read at most the sink space into a buffer and sink it. `recv()` returning 0 sets `remote_closed`.

### Ending a transport

One function ends a transport on every path: failed connect, send or receive error, hangup, TRANSPORT_CLOSE, connect timeout and `cansub_glue_end_transport()`. It closes the socket, resets the transport state and calls `cansub_data_eof()`.

After a remote close on the data stream, the glue only ends the transport once CAN_RX is clear. Calling `cansub_data_eof()` earlier discards unread data, which may hold the remote's close. Since the host reads the frames, the glue checks CAN_RX on each round and ends the transport when it has cleared.

### After `poll()`

- **A connecting socket with any `revents`:** Read `SO_ERROR`. Zero calls `cansub_data_connected()`, anything else (or a failed `getsockopt()`) ends the transport. A failed `cansub_data_connected()` also ends it.
- **`POLLERR` or `POLLHUP` on a connected socket:** End the transport.
- **The eventfd:** Read it to reset the counter.

### Socket options

| Option                                  | Reason                                                                    |
|-----------------------------------------|---------------------------------------------------------------------------|
| `O_NONBLOCK`                            | The I/O thread never blocks on a socket.                                  |
| `SOCK_CLOEXEC`                          | Sockets do not leak into processes the host starts.                       |
| `TCP_NODELAY`                           | Small writes, e.g. single CAN frames, are not held back by Nagle.         |
| `SO_KEEPALIVE` with idle, interval, count | The device sends no WebSocket pings, so idle connections need TCP keep-alive to detect a lost link. |
| `MSG_NOSIGNAL` (Linux), `SO_NOSIGPIPE` (macOS) | A write to a closed connection must not raise `SIGPIPE`.            |

## Name resolution

`cansub_glue_create()` resolves `options->host` once with `getaddrinfo()`, limited to `AF_INET` and `SOCK_STREAM`, with port 443. Both streams and every reconnect use the stored address. The host is assumed to run an mDNS resolver, so `<device ID>-usb.local` and `<device ID>-eth.local` resolve directly.

## Timeouts

The header puts every timeout on the glue side of the API (`cansub_conventions_timeouts`). This design splits them:

- **Glue:** The TCP connect of each transport, from `connect()` until the socket reports the result. On expiry, the glue ends the transport.
- **Host:** Opening the data stream until `CANSUB_STATE_OPEN`, opening the control stream until `cansub_request_in_flight()` reports a request, each request and the close. On expiry, the host calls `cansub_glue_end_transport()` or `cansub_close_force()` as the header describes.

## Host usage

### Startup

1. `cansub_glue_create()` with the context options.
2. Under the lock, send `GET /api/version` with `cansub_request_send()`.
3. Wait for CONTROL_RESPONSE with `cansub_glue_wait()`, then pass the body to `cansub_api_version_check()` under the lock.
4. If the version is supported, call `cansub_open()` under the lock.
5. Wait until `cansub_get_state()` reports `CANSUB_STATE_OPEN`.

### Running

```c
cansub_ready const ready = cansub_glue_wait(glue, CANSUB_READY_CAN_RX, 100);
if (ready & CANSUB_READY_CAN_RX)
{
    cansub_ctx *const ctx = cansub_glue_acquire(glue);
    cansub_frame frame;
    while (cansub_frame_recv(ctx, &frame) == CANSUB_RESULT_OK)
    {
        /* Handle the frame. */
    }
    cansub_glue_release(glue);
}
```

### Shutdown

1. Under the lock, call `cansub_close()`.
2. Wait until `cansub_get_state()` reports `CANSUB_STATE_CLOSED`.
3. If the close does not complete in time, call `cansub_close_force()` and wait again.
4. If that also times out, call `cansub_glue_end_transport()` for both streams.
5. `cansub_glue_destroy()`.

## Platforms

The OS-specific code lives behind `cansub_glue_os.h`, with one source file per platform selected by CMake.

| Need       | Linux                        | macOS                        | Windows                                   |
|------------|------------------------------|------------------------------|-------------------------------------------|
| Lock, cond | `pthread_mutex_t`, `pthread_cond_t` | Same                  | `SRWLOCK`, `CONDITION_VARIABLE`           |
| Thread     | `pthread_create()`           | Same                         | `_beginthreadex()`                        |
| Poll       | `poll()`                     | `poll()`                     | `WSAPoll()`                               |
| Wake-up    | eventfd                      | `pipe()`                     | Loopback UDP socket                       |
| No SIGPIPE | `MSG_NOSIGNAL`               | `SO_NOSIGPIPE`               | Not needed                                |
| Startup    | Nothing                      | Nothing                      | `WSAStartup()` and `WSACleanup()`         |

Linux comes first. Windows and macOS follow once the Linux version is complete.

## Files

```
examples/socket_glue
├── CMakeLists.txt
├── include
│   └── cansub
│       └── cansub_glue.h           # Public glue API
└── src
    ├── context.c                   # Glue context, I/O loop and transport handling
    ├── cansub_glue_os.h            # OS abstraction: lock, cond, thread, wake-up, resolve
    ├── cansub_glue_os_pthreads.c   # Linux and macOS
    └── cansub_glue_os_win32.c      # Windows
```

A small demo program that connects, prints received frames for a few seconds and closes would show the host side end to end.

## Status

Done on Linux:

- Transport handling for both streams: connect, sink, drain, close, failure and hangups.
- The I/O thread with start, stop and join.
- Name resolution.

To do:

1. Move the context calls under the lock, and add `cansub_glue_acquire()`, `cansub_glue_release()` and `cansub_glue_wait()`. Remove `cansub_glue_close()`, as closing moves to the host.
2. Remove frame and request handling from the I/O thread.
3. Call `cansub_library_init()` and `cansub_library_deinit()` in create and destroy.
4. Handle the result of `cansub_data_connected()`.
5. Wait for CAN_RX to clear before ending the data stream after a remote close.
6. Add the connect deadline and `cansub_glue_end_transport()`.
7. Set the socket options above.
8. Add the demo program.
9. Port to Windows, then macOS.

## Open questions

- Fixed timeout and keep-alive values, or options passed to `cansub_glue_create()`?
- Should `cansub_glue_wait()` also report why it woke, e.g. a state change, instead of only the flags?
