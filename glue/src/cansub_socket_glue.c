/* SPDX-License-Identifier: MIT */

/***********************************************************************************************************************
 * Includes.
 **********************************************************************************************************************/
/* Standard includes. */
#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

/* Third-party includes. */

/* Project includes. */
#include "../../../src/thirdparty/mbedtls-4.2.0/tf-psa-crypto/drivers/builtin/src/bignum_core.h"
#include "cansub/cansub_socket_glue.h"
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

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define GLUE_STREAM_COUNT   (MAX(CANSUB_STREAM_DATA, CANSUB_STREAM_CONTROL) + 1)
#define EVENT_INDEX         GLUE_STREAM_COUNT

/** Alignment that suits any fundamental type, the same as the alignment of malloc() results. */
#define GLUE_MAX_ALIGN      _Alignof(max_align_t)

/** Round size up to the next multiple of align. align must be a power of two. */
#define GLUE_ALIGN_UP(size, align)  (((size) + ((align) - 1)) & ~((size_t)(align) - 1))

/** Maximum number of channels supported in a single glue context. As we use an uint32_t to indicate ready channels via
 * bits, we can at most have 32 channels. */
#define GLUE_MAX_CHANNELS   32

/***********************************************************************************************************************
 * Private type definitions.
 **********************************************************************************************************************/

typedef struct glue_transport
{
    glue_socket socket;
    bool want_write;
    bool want_read;
    bool want_close;
    bool connecting;
} glue_transport;

/** All the settings related to a single channel. */
typedef struct glue_channel
{
    /** CANsub API context. */
    cansub_ctx *ctx;

    /** Socket storage, indexed as the stream arrays in CANsub API. */
    glue_transport sockets[GLUE_STREAM_COUNT];

    /** The remote address stays constant per channel. */
    struct sockaddr_in remote_addr;

    /** Storage of last ready state. */
    cansub_state state;

    /** Storage of last requested ready set. */
    cansub_ready ready;
} glue_channel;


struct cansub_socket_glue_ctx
{
    /** Lock for serializing access to the CANsub API contexts. Shared across all channels. */
    glue_lock lock;
    bool lock_initialized;

    /** IO thread. Shared across all channels. */
    glue_thread io_thread;
    bool io_thread_initialized;

    /** Condition variable for signaling/waiting. Shared across all channels. */
    glue_cond cond;
    bool cond_initialized;

    /** Signal handle compatible with poll. */
    glue_wakeup wakeup;
    bool wakeup_initialized;

    /** Poll handles. */
    glue_pollfd *poll_fds;

    /** Channels. */
    glue_channel *channels;

    /** Number of channels. */
    size_t num_channels;

    /* Can only be accessed under lock */
    bool stop_requested;
    cansub_ready *masks;
};

typedef struct cansub_socket_glue_ctx glue_ctx;

/***********************************************************************************************************************
* Private variable definitions.
***********************************************************************************************************************/

/***********************************************************************************************************************
 * Private function declarations.
 **********************************************************************************************************************/

static void thread_run(void *arg);
static bool pump_transports(glue_ctx *glue);

static void glue_configure_poll(glue_ctx *glue);

/**
 * Mark a stream as closed.
 *
 * @param glue Glue context handle.
 * @param stream CANsub API stream handle.
 */
static void glue_transport_end(glue_ctx *glue, cansub_stream stream);

static void glue_handle_poll(glue_ctx *glue);
static void glue_handle_poll_for_transport(glue_ctx *glue, size_t index);

static uint32_t update_ready_flags(cansub_socket_glue_ctx *glue);
static uint32_t wait_multiple_locked(cansub_socket_glue_ctx *glue, uint64_t deadline);

/***********************************************************************************************************************
* Public function definitions.
***********************************************************************************************************************/

glue_ctx *cansub_socket_glue_create(cansub_context_options const *options)
{
    /* Simply defer to the multichannel variant. */
    return cansub_socket_glue_create_multiple(options, 1);
}

cansub_socket_glue_ctx *cansub_socket_glue_create_multiple(cansub_context_options const *options, size_t num_configs)
{
    glue_ctx *result = NULL;
    glue_ctx *glue = NULL;
    cansub_result status = CANSUB_RESULT_ERROR;

    do
    {
        if (options == NULL || num_configs == 0 || num_configs > GLUE_MAX_CHANNELS)
        {
            break;
        }

        /* We need multiple allocations:
         * - The main context.
         * - num_config * channels.
         * - The poll_fds array (num_config * 2 transports + 1 event).
         * - The masks (num_configs * cansub_ready).
         *
         * To simplify things, we allocate a single block of memory for all of these and use offsets.
         */
        size_t const channels_offset = GLUE_ALIGN_UP(sizeof(glue_ctx), GLUE_MAX_ALIGN);
        size_t const poll_offset = GLUE_ALIGN_UP(channels_offset + num_configs * sizeof(glue_channel), GLUE_MAX_ALIGN);
        size_t const masks_offset = GLUE_ALIGN_UP(poll_offset + num_configs * sizeof(cansub_ready), GLUE_MAX_ALIGN);
        size_t const total_size = poll_offset + (1 + num_configs * GLUE_STREAM_COUNT) * sizeof(glue_pollfd);

        glue = calloc(1, total_size);
        if (glue == NULL)
        {
            break;
        }

        /* Update offsets. */
        glue->channels = (glue_channel *)((uint8_t *)glue + channels_offset);
        glue->poll_fds = (glue_pollfd *)((uint8_t *)glue + poll_offset);
        glue->masks = (uint32_t *)((uint8_t *)glue + masks_offset);

        status = cansub_library_init();
        if (status != CANSUB_RESULT_OK)
        {
            break;
        }

        for (size_t i = 0; i < num_configs; ++i)
        {
            glue_channel *const channel = glue->channels + i;
            cansub_context_options const *const channel_options = options + i;

            for (size_t j = 0; j < ARRAY_SIZE(channel->sockets); ++j)
            {
                channel->sockets[i].socket = GLUE_SOCKET_INVALID;
            }

            status = cansub_context_create(&channel->ctx, channel_options);
            if (status != CANSUB_RESULT_OK)
            {
                break;
            }

            if (glue_resolve(channel_options->host, &channel->remote_addr) != GLUE_IO_OK)
            {
                status = CANSUB_RESULT_ERROR;
                break;
            }
        }
        if (status != CANSUB_RESULT_OK)
        {
            /* We need a balanced release here. */
            cansub_library_deinit();
            break;
        }

        if (glue_lock_init(&glue->lock))
        {
            break;
        }
        glue->lock_initialized = true;

        if (glue_cond_init(&glue->cond))
        {
            break;
        }
        glue->cond_initialized = true;

        if (glue_wakeup_init(&glue->wakeup) != GLUE_IO_OK)
        {
            break;
        }
        glue->wakeup_initialized = true;

        /* Create the IO thread as the last item, as it starts immediately. */
        if (glue_thread_create(&glue->io_thread, thread_run, glue))
        {
            break;
        }
        glue->io_thread_initialized = true;

        result = glue;
        glue = NULL;
    } while (0);

    if (glue != NULL)
    {
        cansub_socket_glue_destroy(glue);
        result = NULL;
        glue = NULL;
    }

    return result;
}

void cansub_socket_glue_destroy(glue_ctx *glue)
{
    if (glue == NULL)
    {
        return;
    }

    /* Ensure we can acquire the lock. */
    if (glue->lock_initialized)
    {
        glue_lock_acquire(&glue->lock);
    }

    /* Stop the IO thread. */
    if (glue->io_thread_initialized)
    {
        if (glue->wakeup_initialized)
        {
            glue_wakeup_signal(&glue->wakeup);
        }

        /* Signal, release lock and join */
        glue->stop_requested = true;
        glue_lock_release(&glue->lock);
        glue_thread_join(&glue->io_thread);
        glue_lock_acquire(&glue->lock);
    }

    bool need_library_deinit = false;
    for (size_t i = 0; i < glue->num_channels; ++i)
    {
        if (glue->channels[i].ctx != NULL)
        {
            cansub_context_destroy(glue->channels[i].ctx);
            glue->channels[i].ctx = NULL;
            need_library_deinit = true;
        }

        for (size_t j = 0; j < ARRAY_SIZE(glue->channels[i].sockets); ++j)
        {
            if (glue->channels[i].sockets[i].socket != GLUE_SOCKET_INVALID)
            {
                glue_socket_close(glue->channels[i].sockets[i].socket);
            }
        }
    }

    if (need_library_deinit)
    {
        cansub_library_deinit();
    }

    if (glue->lock_initialized)
    {
        glue_lock_release(&glue->lock);
        glue_lock_destroy(&glue->lock);
    }

    if (glue->cond_initialized)
    {
        glue_cond_destroy(&glue->cond);
    }

    if (glue->wakeup_initialized)
    {
        glue_wakeup_destroy(&glue->wakeup);
    }

    free(glue);
    glue = NULL;
}

void cansub_glue_lock(cansub_socket_glue_ctx *glue)
{
    if (glue != NULL)
    {
        glue_lock_acquire(&glue->lock);
    }
}

void cansub_glue_unlock(cansub_socket_glue_ctx *glue)
{
    if (glue != NULL)
    {
        glue_lock_release(&glue->lock);
    }
}


cansub_ctx *cansub_socket_glue_context(cansub_socket_glue_ctx *glue)
{
    return cansub_socket_glue_context_at(glue, 0);
}

cansub_ctx *cansub_socket_glue_context_at(cansub_socket_glue_ctx *glue, size_t index)
{
    cansub_ctx *ctx = NULL;

    do
    {
        if (glue == NULL)
        {
            break;
        }

        if (index >= glue->num_channels)
        {
            break;
        }

        return glue->channels[index].ctx;
    } while (0);

    return ctx;
}

cansub_ready cansub_socket_glue_wait(glue_ctx *glue, cansub_ready mask, uint32_t timeout_ms)
{
    uint64_t const deadline = glue_now() + (uint64_t)timeout_ms * 1000000;

    /* Acquire the context for the wait duration */
    glue_lock_acquire(&glue->lock);

    glue->masks[0] = mask;
    memset(&glue->masks[1], 0, (glue->num_channels - 1) * sizeof(cansub_ready));

    uint32_t const result = wait_multiple_locked(glue, deadline);
    cansub_ready const ready = result & 0x00000001 ? glue->channels[0].ready : 0;
    memset(glue->masks, 0x00, glue->num_channels * sizeof(cansub_ready));

    glue_lock_release(&glue->lock);

    return ready;
}

uint32_t cansub_socket_glue_wait_multiple(cansub_socket_glue_ctx *glue, cansub_ready const *masks, uint32_t timeout_ms)
{
    uint64_t const deadline = glue_now() + (uint64_t)timeout_ms * 1000000;

    /* Acquire the context for the wait duration */
    glue_lock_acquire(&glue->lock);

    memcpy(glue->masks, masks, glue->num_channels * sizeof(cansub_ready));
    uint32_t const result = wait_multiple_locked(glue, deadline);
    memset(glue->masks, 0x00, glue->num_channels * sizeof(cansub_ready));

    glue_lock_release(&glue->lock);

    return result;
}

void cansub_socket_glue_end_transport(glue_ctx *glue, cansub_stream stream)
{
    /* TODO */
    (void)glue;
    (void)stream;
}

void cansub_socket_glue_end_transport_at(glue_ctx *glue, cansub_stream stream, size_t index)
{
    /* TODO */
    (void)glue;
    (void)stream;
    (void)index;
}

uint64_t cansub_socket_glue_now(void)
{
    return glue_now();
}

bool cansub_socket_glue_sleep_until(uint64_t deadline)
{
    return glue_sleep_until(deadline);
}

/***********************************************************************************************************************
* Private function definitions.
***********************************************************************************************************************/

static void thread_run(void *arg)
{
    glue_ctx *const glue = arg;
    cansub_ready ready;

    while (true)
    {
        /* Ensure exclusive access to the context */
        glue_lock_acquire(&glue->lock);

        /* Check if stop is requested. */
        if (glue->stop_requested)
        {
            glue_lock_release(&glue->lock);
            break;
        }

        /* Pump the transports. */
        bool pump_finished = !pump_transports(glue);

        /* Check if any watched flags changed */
        if (update_ready_flags(glue))
        {
            /* Signal condition */
            glue_cond_signal(&glue->cond);
        }

        /* Configure poll. */
        glue_configure_poll(glue);

        /* Release while polling */
        glue_lock_release(&glue->lock);

        /* Poll */
        int const active_handles = glue_poll(glue->poll_fds, ARRAY_SIZE(glue->poll_fds), pump_finished ? 1000 : 0);
        if (active_handles == 0)
        {
            /* Nothing to do */
            continue;
        }

        glue_lock_acquire(&glue->lock);

        /* Handle poll result */
        glue_handle_poll(glue);

        glue_lock_release(&glue->lock);
    }
}

static bool pump_transport(glue_ctx *glue, cansub_ready ready, cansub_stream stream)
{
    cansub_result status;
    glue_io io_status;
    uint8_t buffer[2048];
    bool result = false;

    glue_transport *transport = &glue->sockets[stream];

    if (ready & (CANSUB_READY_DATA_DRAIN | CANSUB_READY_DATA_TRANSPORT_CLOSE))
    {
        /* The drain and close branches are related, as we need to drain data before we close the socket. */
        {
            /* Try to drain as much data as possible now. */
            status = cansub_data_drain_peek(ctx->ctx, stream, buffer, sizeof(buffer));
            if (status > 0)
            {
                size_t bytes_sent = 0;
                io_status = glue_socket_send(transport->socket, buffer, status, &bytes_sent);
                if ((io_status == GLUE_IO_OK) && (bytes_sent > 0))
                {
                    status = cansub_data_drain_consume(glue->ctx, stream, bytes_sent);
                    if (status < 0)
                    {
                        assert(false);
                    }
                    result = true;
                }
                else if (io_status == GLUE_IO_AGAIN)
                {
                    transport->want_write = true;
                }
                else
                {
                    glue_transport_end(glue, stream);
                    result = true;
                }
            }
            else if (status == CANSUB_RESULT_CLOSED)
            {
                glue_transport_end(glue, stream);
                result = true;
            }
        }
    }
    if ((ready & CANSUB_READY_DATA_SINK) && (transport->socket != GLUE_SOCKET_INVALID))
    {
        do
        {
            /* Try to sink as much data as possible now. */
            status = cansub_data_sink_space(glue->ctx, stream);
            if (status == 0 || status == CANSUB_RESULT_CLOSED)
            {
                break;
            }
            else if (status < 0)
            {
                assert(false);
                break;
            }

            size_t bytes_received = 0;
            io_status = glue_socket_recv(transport->socket, buffer, MIN((size_t)status, sizeof(buffer)), &bytes_received);
            if ((io_status == GLUE_IO_OK) && (bytes_received > 0))
            {

            }
            else if (io_status == GLUE_IO_AGAIN)
            {
                /* No pending data, mark POLLIN, do not mark progress. */
                transport->want_read = true;
                break;
            }
            else
            {
                glue_transport_end(glue, stream);
                result = true;
                break;
            }

            status = cansub_data_sink(glue->ctx, stream, buffer, bytes_received);
            if (status != (cansub_result)bytes_received)
            {
                assert(false);
            }
            result = true;
        } while (0);
    }
    if ((ready & CANSUB_READY_DATA_TRANSPORT_OPEN) && (transport->socket == GLUE_SOCKET_INVALID))
    {
        do
        {
            /* Create the socket, switch to non-blocking mode and start the connection attempt. */
            transport->socket = glue_socket_open();
            if (transport->socket == GLUE_SOCKET_INVALID)
            {
                glue_transport_end(glue, stream);
                break;
            }

            io_status = glue_socket_connect(transport->socket, &glue->remote_addr);
            if (io_status == GLUE_IO_OK)
            {
                if (cansub_data_connected(glue->ctx, stream) != CANSUB_RESULT_OK)
                {
                    glue_transport_end(glue, stream);
                }
                break;
            }
            else if (io_status == GLUE_IO_ERROR)
            {
                glue_transport_end(glue, stream);
                break;
            }

            transport->connecting = true;
        } while (0);

        result = true;
    }

    return result;
}

static bool pump_transports(glue_ctx *glue)
{
    static const int run_limit = 10;
    int runs = 0;
    bool progressed = true;

    for (runs = 0; (runs < run_limit) && progressed; ++runs)
    {
        cansub_ready const ready = cansub_get_ready(glue->ctx);

        progressed = false;
        progressed |= pump_transport(glue, cansub_ready_stream(ready, CANSUB_STREAM_DATA), CANSUB_STREAM_DATA);
        progressed |= pump_transport(glue, cansub_ready_stream(ready, CANSUB_STREAM_CONTROL), CANSUB_STREAM_CONTROL);
    }

    return (runs == run_limit);
}

static void glue_configure_poll_for_transport(glue_ctx *glue, cansub_stream stream)
{
    if (glue->sockets[stream].socket != GLUE_SOCKET_INVALID)
    {
        glue->poll_fds[stream].fd = glue->sockets[stream].socket;
        glue->poll_fds[stream].revents = 0;
        glue->poll_fds[stream].events = POLLHUP | POLLERR;
        glue->poll_fds[stream].events |= glue->sockets[stream].want_write ? POLLOUT : 0;
        glue->poll_fds[stream].events |= glue->sockets[stream].connecting ? POLLOUT : 0;
        glue->poll_fds[stream].events |= glue->sockets[stream].want_read ? POLLIN : 0;

        glue->sockets[stream].want_read = 0;
        glue->sockets[stream].want_write = 0;
    }
    else
    {
        glue->poll_fds[stream].fd = GLUE_SOCKET_INVALID;
    }
}

static void glue_configure_poll(glue_ctx *glue)
{
    glue_configure_poll_for_transport(glue, CANSUB_STREAM_DATA);
    glue_configure_poll_for_transport(glue, CANSUB_STREAM_CONTROL);

    glue->poll_fds[EVENT_INDEX].fd = glue->wakeup;
    glue->poll_fds[EVENT_INDEX].revents = 0;
    glue->poll_fds[EVENT_INDEX].events = POLLIN;
}

static void glue_transport_end(glue_ctx *glue, cansub_stream stream)
{
    glue_transport *const transport = &glue->sockets[stream];

    if (transport->socket != GLUE_SOCKET_INVALID)
    {
        glue_socket_close(transport->socket);
    }

    memset(transport, 0, sizeof(*transport));
    transport->socket = GLUE_SOCKET_INVALID;

    /* Ignore the result, nothing we can do here. */
    (void)cansub_data_eof(glue->ctx, stream);
}

static void glue_handle_poll(glue_ctx *glue)
{
    for (size_t i = 0; i < ARRAY_SIZE(glue->poll_fds); ++i)
    {
        glue_pollfd *const pfd = &glue->poll_fds[i];

        if ((pfd->fd == GLUE_SOCKET_INVALID) || (pfd->revents == 0))
        {
            continue;
        }

        if (i == EVENT_INDEX)
        {
            glue_wakeup_drain(&glue->wakeup);
        }
        else
        {
            glue_handle_poll_for_transport(glue, i);
        }
    }
}

static void glue_handle_poll_for_transport(glue_ctx *glue, size_t index)
{
    glue_transport *const transport = &glue->sockets[index];
    glue_pollfd const *const pfd = &glue->poll_fds[index];
    cansub_stream const stream = (cansub_stream)index;

    if ((pfd->revents & POLLOUT) && (transport->connecting))
    {
        glue_io const status = glue_socket_connect_result(transport->socket);
        if (status == GLUE_IO_OK)
        {
            transport->connecting = false;
            if (cansub_data_connected(glue->ctx, stream) != CANSUB_RESULT_OK)
            {
                /* Could not allocate this socket or we are in the wrong state. Close it and let the library retry. */
                glue_transport_end(glue, stream);
            }
        }
        else if (status == GLUE_IO_AGAIN)
        {
            /* No change. */
        }
        else
        {
            /* Error occurred. */
            transport->connecting = false;
            glue_transport_end(glue, stream);
        }
    }
    else if (pfd->revents & (POLLHUP | POLLERR))
    {
        glue_transport_end(glue, stream);
    }
}

static uint32_t update_ready_flags(cansub_socket_glue_ctx *glue)
{
    uint32_t result = 0;

    for (size_t i = 0; i < glue->num_channels; ++i)
    {
        glue_channel *const channel = &glue->channels[i];
        channel->ready = cansub_get_ready(channel->ctx);
        channel->state = cansub_get_state(channel->ctx);

        if (glue->masks[i] & channel->ready)
        {
            result |= 0x1 << i;
        }
    }

    return result;
}

static uint32_t wait_multiple_locked(cansub_socket_glue_ctx *glue, uint64_t deadline)
{
    bool timed_out = false;
    uint32_t result = update_ready_flags(glue);

    while ((result == 0) && !timed_out)
    {
        timed_out = glue_cond_wait(&glue->cond, &glue->lock, deadline) != 0;
        result = update_ready_flags(glue);
    }

    return result;
}
