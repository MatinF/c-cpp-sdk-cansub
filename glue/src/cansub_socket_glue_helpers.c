/* SPDX-License-Identifier: MIT */

/***********************************************************************************************************************
 * Includes.
 **********************************************************************************************************************/
/* Standard includes. */
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* Project includes. */
#include "cansub/cansub_socket_glue.h"
#include "glue_internal.h"

/***********************************************************************************************************************
 * Private definitions.
 **********************************************************************************************************************/

/** Interval between channel state checks while waiting for the channel to stop. */
#define HELPER_STATE_POLL_NS            (100ull * 1000000ull)

/** Defaults for fields left 0 in cansub_socket_glue_phy. */
#define HELPER_SAMPLE_POINT             8750u
#define HELPER_DATA_SAMPLE_POINT        8000u
#define HELPER_MIN_DATA_BITRATE         1000000u

/** Time left for an ended transport to finish, e.g. after both close stages timed out. */
#define HELPER_END_GRACE_NS             (200ull * 1000000ull)

/** Response bodies read by the helpers (version, channel state) are small. */
#define HELPER_BODY_SIZE                1024

/***********************************************************************************************************************
 * Private function declarations.
 **********************************************************************************************************************/

static uint64_t deadline_in(uint32_t timeout_ms);
static uint32_t ms_left(uint64_t deadline);
static void set_error(char *error, size_t error_size, char const *format, ...);
static char const *result_name(cansub_result result, char *buffer, size_t buffer_size);
static cansub_state state_of(cansub_socket_glue_ctx *glue, size_t index);
static void wait_change(cansub_socket_glue_ctx *glue, size_t index, cansub_ready mask, uint64_t deadline);
static bool wait_closed(cansub_socket_glue_ctx *glue, size_t index, uint64_t deadline);
static bool find_string_field(char const *json, char const *key, char *out, size_t out_size);

/***********************************************************************************************************************
 * Public function definitions.
 **********************************************************************************************************************/

cansub_result cansub_socket_glue_request(cansub_socket_glue_ctx *glue, size_t index, char const *method,
                                            char const *path, char const *body, void *buffer, size_t buffer_size,
                                            uint32_t *http_status, uint32_t timeout_ms)
{
    uint64_t const deadline = deadline_in(timeout_ms);
    cansub_result result = CANSUB_RESULT_INVALID_ARG;
    bool done = false;

    if (cansub_socket_glue_context(glue, index) == NULL)
    {
        return CANSUB_RESULT_INVALID_ARG;
    }

    /* One helper request at a time per context. The tag is unique, as the clock advances between them. */
    glue_helper_lock(glue, index);
    uint64_t const tag = cansub_socket_glue_now();

    CANSUB_SOCKET_GLUE_WITH(glue, index, api)
    {
        result = cansub_request_send(api, tag, method, path, (body != NULL) ? "application/json" : NULL, body,
                                     (body != NULL) ? strlen(body) : 0);
    }

    while ((result == CANSUB_RESULT_OK) && !done)
    {
        bool discarded = false;

        CANSUB_SOCKET_GLUE_WITH(glue, index, api)
        {
            uint64_t response_tag = 0;
            cansub_result const peeked = cansub_response_peek(api, &response_tag, NULL);
            if (peeked == CANSUB_RESULT_AGAIN)
            {
                break;
            }
            if (peeked == CANSUB_RESULT_CLOSED)
            {
                result = CANSUB_RESULT_CLOSED;
                done = true;
                break;
            }

            uint32_t status = 0;
            if (response_tag != tag)
            {
                /* The late response or failure of an earlier request that timed out: discard it. */
                (void)cansub_response_recv(api, NULL, NULL, NULL, 0);
                discarded = true;
                break;
            }

            result = cansub_response_recv(api, NULL, &status, buffer, buffer_size);
            if (http_status != NULL)
            {
                *http_status = status;
            }
            done = true;
        }

        if (done || discarded)
        {
            continue;
        }

        if (cansub_socket_glue_now() >= deadline)
        {
            /* Ending the control transport fails the request, see the CANsub header (timeouts). Once the I/O thread has
             * ended it, discard the failure, so the next request starts on a new transport. */
            glue_end_transport_wait(glue, index, CANSUB_STREAM_CONTROL, cansub_socket_glue_now() + HELPER_END_GRACE_NS);
            CANSUB_SOCKET_GLUE_WITH(glue, index, api)
            {
                cansub_result peeked;
                while (((peeked = cansub_response_peek(api, NULL, NULL)) != CANSUB_RESULT_AGAIN) &&
                       (peeked != CANSUB_RESULT_CLOSED))
                {
                    (void)cansub_response_recv(api, NULL, NULL, NULL, 0);
                }
            }
            result = CANSUB_RESULT_TIMEOUT;
            break;
        }

        wait_change(glue, index, CANSUB_READY_CONTROL_RESPONSE, deadline);
    }

    glue_helper_unlock(glue, index);
    return result;
}

cansub_result cansub_socket_glue_setup(cansub_socket_glue_ctx *glue, size_t index, cansub_socket_glue_phy const *phy,
                                          uint32_t timeout_ms, uint32_t *api_version, char *error, size_t error_size)
{
    uint64_t const deadline = deadline_in(timeout_ms);
    uint32_t const channel = glue_channel_number(glue, index);
    char body[HELPER_BODY_SIZE];
    char path[64];
    char name[48];
    uint32_t http_status = 0;
    cansub_result result;

    set_error(error, error_size, "");
    if (api_version != NULL)
    {
        *api_version = 0;
    }

    if ((channel == 0) || ((phy != NULL) && ((phy->struct_size != sizeof(*phy)) || (phy->bitrate == 0))))
    {
        set_error(error, error_size, "invalid argument");
        return CANSUB_RESULT_INVALID_ARG;
    }

    /* 1. The remote API version, always the first request. */
    result = cansub_socket_glue_request(glue, index, "GET", "/api/version", NULL, body, sizeof(body), &http_status,
                                           ms_left(deadline));
    if (result < 0)
    {
        set_error(error, error_size, "GET /api/version failed: %s", result_name(result, name, sizeof(name)));
        return result;
    }
    if (http_status != 200)
    {
        set_error(error, error_size, "GET /api/version failed: HTTP %u", (unsigned)http_status);
        return CANSUB_RESULT_CONNECTION_REJECTED;
    }

    size_t version_size = ((size_t)result < sizeof(body)) ? (size_t)result : sizeof(body);
    while ((version_size > 0) && ((body[version_size - 1] == '\n') || (body[version_size - 1] == '\r') ||
                                  (body[version_size - 1] == ' ')))
    {
        --version_size;
    }

    uint32_t remote = 0;
    result = cansub_api_version_check(body, version_size, &remote);
    if (api_version != NULL)
    {
        *api_version = remote;
    }
    if (result == CANSUB_RESULT_NOT_SUPPORTED)
    {
        set_error(error, error_size, "remote API version %02u.%02u is not supported by this library",
                  (unsigned)(remote >> 16), (unsigned)(remote & 0xFFFFu));
        return result;
    }
    if (result != CANSUB_RESULT_OK)
    {
        set_error(error, error_size, "unexpected response to GET /api/version");
        return CANSUB_RESULT_CONNECTION_PROTOCOL;
    }

    /* 2. Optional PHY settings, applied while the channel is stopped. */
    if (phy != NULL)
    {
        uint32_t const sample_point = (phy->sample_point != 0) ? phy->sample_point : HELPER_SAMPLE_POINT;
        uint32_t const data_sample_point =
            (phy->data_sample_point != 0) ? phy->data_sample_point : HELPER_DATA_SAMPLE_POINT;
        uint32_t data_bitrate = phy->data_bitrate;
        if (data_bitrate == 0)
        {
            data_bitrate = (phy->bitrate > HELPER_MIN_DATA_BITRATE) ? phy->bitrate : HELPER_MIN_DATA_BITRATE;
        }

        cansub_bittiming timing;
        result = cansub_calculate_bittiming(&timing, phy->bitrate, sample_point, data_bitrate, data_sample_point);
        if (result != CANSUB_RESULT_OK)
        {
            set_error(error, error_size, "no bit timing for %u bit/s (data %u bit/s)", (unsigned)phy->bitrate,
                      (unsigned)data_bitrate);
            return result;
        }

        (void)snprintf(path, sizeof(path), "/api/can/%u", (unsigned)channel);
        char state[32] = "";
        while (true)
        {
            result = cansub_socket_glue_request(glue, index, "GET", path, NULL, body, sizeof(body) - 1,
                                                   &http_status, ms_left(deadline));
            if ((result < 0) && (state[0] != '\0') && (cansub_socket_glue_now() >= deadline))
            {
                /* The time ran out while waiting for a running channel to stop. */
                set_error(error, error_size, "CAN channel %u is not stopped (state '%s'), another client may use it",
                          (unsigned)channel, state);
                return CANSUB_RESULT_AGAIN;
            }
            if (result < 0)
            {
                set_error(error, error_size, "GET %s failed: %s", path, result_name(result, name, sizeof(name)));
                return result;
            }
            if (http_status != 200)
            {
                set_error(error, error_size, "GET %s failed: HTTP %u", path, (unsigned)http_status);
                return CANSUB_RESULT_CONNECTION_REJECTED;
            }

            body[((size_t)result < sizeof(body) - 1) ? (size_t)result : sizeof(body) - 1] = '\0';
            if (find_string_field(body, "state", state, sizeof(state)) && (strcmp(state, "stopped") == 0))
            {
                break;
            }

            uint64_t const next = cansub_socket_glue_now() + HELPER_STATE_POLL_NS;
            if (next >= deadline)
            {
                set_error(error, error_size, "CAN channel %u is not stopped (state '%s'), another client may use it",
                          (unsigned)channel, state);
                return CANSUB_RESULT_AGAIN;
            }
            (void)cansub_socket_glue_sleep_until(next);
        }

        (void)snprintf(path, sizeof(path), "/api/can/%u/phy", (unsigned)channel);
        (void)snprintf(body, sizeof(body),
                       "{\"listen_only\":%s,\"auto_reset\":true,\"error_frames\":%s,\"tx_ack_frames\":%s,"
                       "\"timing\":{\"brp\":%u,\"seg1\":%u,\"seg2\":%u,\"sjw\":%u},"
                       "\"timing_data\":{\"brp\":%u,\"seg1\":%u,\"seg2\":%u,\"sjw\":%u}}",
                       phy->listen_only ? "true" : "false", phy->error_frames ? "true" : "false",
                       phy->tx_ack_frames ? "true" : "false", (unsigned)timing.nominal.brp,
                       (unsigned)timing.nominal.seg1, (unsigned)timing.nominal.seg2, (unsigned)timing.nominal.sjw,
                       (unsigned)timing.data.brp, (unsigned)timing.data.seg1, (unsigned)timing.data.seg2,
                       (unsigned)timing.data.sjw);

        result = cansub_socket_glue_request(glue, index, "PUT", path, body, NULL, 0, &http_status,
                                               ms_left(deadline));
        if (result < 0)
        {
            set_error(error, error_size, "PUT %s failed: %s", path, result_name(result, name, sizeof(name)));
            return result;
        }
        if (http_status != 200)
        {
            set_error(error, error_size, "PUT %s failed: HTTP %u", path, (unsigned)http_status);
            return CANSUB_RESULT_CONNECTION_REJECTED;
        }
    }

    return CANSUB_RESULT_OK;
}

cansub_result cansub_socket_glue_start(cansub_socket_glue_ctx *glue, size_t index, uint32_t timeout_ms, char *error,
                                          size_t error_size)
{
    uint64_t const deadline = deadline_in(timeout_ms);
    char name[48];
    cansub_result result = CANSUB_RESULT_INVALID_ARG;

    set_error(error, error_size, "");
    if (cansub_socket_glue_context(glue, index) == NULL)
    {
        set_error(error, error_size, "invalid argument");
        return CANSUB_RESULT_INVALID_ARG;
    }

    /* Open the data stream and wait for OPEN, or for the failure. */
    CANSUB_SOCKET_GLUE_WITH(glue, index, api)
    {
        result = cansub_open(api);
    }
    if (result != CANSUB_RESULT_OK)
    {
        set_error(error, error_size, "cansub_open() failed: %s", result_name(result, name, sizeof(name)));
        return result;
    }

    while (true)
    {
        cansub_state const state = state_of(glue, index);
        if (state == CANSUB_STATE_OPEN)
        {
            return CANSUB_RESULT_OK;
        }

        if ((state == CANSUB_STATE_CLOSING) || (state == CANSUB_STATE_CLOSED))
        {
            char message[128] = "";
            CANSUB_SOCKET_GLUE_WITH(glue, index, api)
            {
                result = cansub_error(api, message, sizeof(message), NULL);
            }
            if (result == CANSUB_RESULT_OK)
            {
                result = CANSUB_RESULT_CONNECTION_LOST;
            }
            set_error(error, error_size, "opening the data stream failed: %s%s%s", result_name(result, name, sizeof(name)),
                      (message[0] != '\0') ? ": " : "", message);
            return result;
        }

        if (cansub_socket_glue_now() >= deadline)
        {
            /* Ending the transport finishes the data stream, see the CANsub header (timeouts). */
            cansub_socket_glue_end_transport(glue, index, CANSUB_STREAM_DATA);
            set_error(error, error_size, "timed out opening the data stream");
            return CANSUB_RESULT_TIMEOUT;
        }

        wait_change(glue, index, 0, deadline);
    }
}

cansub_result cansub_socket_glue_open(cansub_socket_glue_ctx *glue, size_t index, cansub_socket_glue_phy const *phy,
                                         uint32_t timeout_ms, uint32_t *api_version, char *error, size_t error_size)
{
    uint64_t const deadline = deadline_in(timeout_ms);

    cansub_result const result =
        cansub_socket_glue_setup(glue, index, phy, timeout_ms, api_version, error, error_size);
    if (result != CANSUB_RESULT_OK)
    {
        return result;
    }

    return cansub_socket_glue_start(glue, index, ms_left(deadline), error, error_size);
}

cansub_result cansub_socket_glue_close(cansub_socket_glue_ctx *glue, size_t index, uint32_t timeout_ms)
{
    uint64_t const deadline = deadline_in(timeout_ms);
    uint64_t const force_at = deadline_in(timeout_ms / 2);

    if (cansub_socket_glue_context(glue, index) == NULL)
    {
        return CANSUB_RESULT_INVALID_ARG;
    }

    /* Escalate as the CANsub header describes (timeouts): close, abort the queued frames, end the transports.
     * Frames still arriving while closing are discarded, see wait_closed(). */
    CANSUB_SOCKET_GLUE_WITH(glue, index, api)
    {
        (void)cansub_close(api);
    }
    if (wait_closed(glue, index, force_at))
    {
        return CANSUB_RESULT_OK;
    }

    CANSUB_SOCKET_GLUE_WITH(glue, index, api)
    {
        (void)cansub_close_force(api);
    }
    if (wait_closed(glue, index, deadline))
    {
        return CANSUB_RESULT_OK;
    }

    cansub_socket_glue_end_transport(glue, index, CANSUB_STREAM_DATA);
    cansub_socket_glue_end_transport(glue, index, CANSUB_STREAM_CONTROL);

    return wait_closed(glue, index, cansub_socket_glue_now() + HELPER_END_GRACE_NS) ? CANSUB_RESULT_OK
                                                                                    : CANSUB_RESULT_AGAIN;
}

/***********************************************************************************************************************
 * Private function definitions.
 **********************************************************************************************************************/

static uint64_t deadline_in(uint32_t timeout_ms)
{
    return cansub_socket_glue_now() + (uint64_t)timeout_ms * 1000000ull;
}

static uint32_t ms_left(uint64_t deadline)
{
    uint64_t const now = cansub_socket_glue_now();
    return (deadline > now) ? (uint32_t)((deadline - now + 999999ull) / 1000000ull) : 0;
}

static void set_error(char *error, size_t error_size, char const *format, ...)
{
    if ((error != NULL) && (error_size > 0))
    {
        va_list args;
        va_start(args, format);
        (void)vsnprintf(error, error_size, format, args);
        va_end(args);
    }
}

static char const *result_name(cansub_result result, char *buffer, size_t buffer_size)
{
    cansub_result const size = cansub_result_name(result, buffer, buffer_size);
    if ((size <= 0) || ((size_t)size > buffer_size))
    {
        (void)snprintf(buffer, buffer_size, "result %d", (int)result);
    }
    return buffer;
}

static cansub_state state_of(cansub_socket_glue_ctx *glue, size_t index)
{
    cansub_state state = CANSUB_STATE_INVALID;

    CANSUB_SOCKET_GLUE_WITH(glue, index, api)
    {
        state = cansub_get_state(api);
    }

    return state;
}

/** Wait until the context at index has (ready & mask) != 0, any context changes state, or the deadline passes. */
static void wait_change(cansub_socket_glue_ctx *glue, size_t index, cansub_ready mask, uint64_t deadline)
{
    cansub_ready masks[CANSUB_SOCKET_GLUE_MAX_CHANNELS] = {0};
    masks[index] = mask;

    (void)cansub_socket_glue_wait_multiple(glue, masks, ms_left(deadline));
}

/** Wait for CLOSED. Received frames are discarded, as the remote's close confirmation is only processed behind them. */
static bool wait_closed(cansub_socket_glue_ctx *glue, size_t index, uint64_t deadline)
{
    while (true)
    {
        cansub_state state = CANSUB_STATE_INVALID;
        CANSUB_SOCKET_GLUE_WITH(glue, index, api)
        {
            cansub_frame frame;
            while (cansub_frame_recv(api, &frame) == CANSUB_RESULT_OK)
            {
            }
            state = cansub_get_state(api);
        }

        if (state == CANSUB_STATE_CLOSED)
        {
            return true;
        }
        if (cansub_socket_glue_now() >= deadline)
        {
            return false;
        }
        wait_change(glue, index, CANSUB_READY_CAN_RX, deadline);
    }
}

/**
 * Find the string value of a top-level key in a small, trusted-format JSON object, e.g. "state" in
 * {"state":"stopped",...}. Enough for the fixed responses the helpers read; not a general JSON parser.
 */
static bool find_string_field(char const *json, char const *key, char *out, size_t out_size)
{
    char pattern[40];
    (void)snprintf(pattern, sizeof(pattern), "\"%s\"", key);

    char const *p = strstr(json, pattern);
    if (p == NULL)
    {
        return false;
    }

    p += strlen(pattern);
    while ((*p == ' ') || (*p == '\t') || (*p == '\r') || (*p == '\n'))
    {
        ++p;
    }
    if (*p++ != ':')
    {
        return false;
    }
    while ((*p == ' ') || (*p == '\t') || (*p == '\r') || (*p == '\n'))
    {
        ++p;
    }
    if (*p++ != '"')
    {
        return false;
    }

    size_t n = 0;
    while ((p[n] != '\0') && (p[n] != '"'))
    {
        ++n;
    }
    if ((p[n] != '"') || (n >= out_size))
    {
        return false;
    }

    memcpy(out, p, n);
    out[n] = '\0';
    return true;
}
