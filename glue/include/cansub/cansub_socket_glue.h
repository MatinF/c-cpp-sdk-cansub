/* SPDX-License-Identifier: MIT */

#ifndef CANSUB_LIBRARY_CANSUB_SOCKET_GLUE_H
#define CANSUB_LIBRARY_CANSUB_SOCKET_GLUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cansub/cansub_ffi.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file cansub_socket_glue.h
 * @brief Optional socket glue for the CANsub library.
 *
 * The glue owns the sockets and one I/O thread, and drives the transports of one or more CANsub contexts, e.g. one per
 * CAN channel. Functions that act on one context take its index in the options array passed to
 * @ref cansub_socket_glue_create(); a glue with one context uses index 0. The host keeps using the CANsub API for
 * everything else (frames, requests, state, errors) on the context returned while the glue lock is held, see
 * @ref CANSUB_SOCKET_GLUE_WITH().
 *
 * The glue handles these calls, so the host must not make them:
 * cansub_library_init(), cansub_library_deinit(), cansub_context_create(), cansub_context_destroy(),
 * cansub_data_connected(), cansub_data_drain(), cansub_data_drain_peek(), cansub_data_drain_consume(),
 * cansub_data_sink(), cansub_data_sink_space() and cansub_data_eof().
 *
 * Threading: All functions are thread-safe. Hold the lock only for short batches of CANsub calls (read the frames that
 * are there, send what is queued), as the I/O thread cannot move data meanwhile. Never call a glue function other than
 * cansub_socket_glue_context() while holding the lock.
 *
 * Create and destroy start and join a thread. In a DLL, never call them from DllMain or from destructors of static
 * objects, which run under the loader lock.
 *
 * The optional helpers (@ref cansub_socket_glue_request(), @ref cansub_socket_glue_open() or its two steps
 * @ref cansub_socket_glue_setup() and @ref cansub_socket_glue_start(), and @ref cansub_socket_glue_close()) cover the
 * setup every host needs: the version check, the PHY configuration, opening and closing with the timeouts of
 * @ref cansub_conventions_timeouts. They leave the filters and transmit sequences of the device unchanged.
 */

/** Socket glue context. */
typedef struct cansub_socket_glue_ctx cansub_socket_glue_ctx;

/** Maximum number of CANsub contexts in one glue context. */
#define CANSUB_SOCKET_GLUE_MAX_CHANNELS 32

/**
 * Create a glue context with one or more CANsub contexts, all served by one I/O thread.
 *
 * Initializes the library, resolves each options[i].host (IPv4, port 443), creates the contexts and starts the I/O
 * thread. Hosts are resolved once, with the system resolver. A `.local` name needs an mDNS resolver in the system.
 * On Windows, each glue context holds its own WSAStartup() until it is destroyed; hosts that use Winsock themselves
 * call WSAStartup() for their own use.
 *
 * @param options Array of options, one per CANsub context.
 * @param count Number of options in the array, 1 to @ref CANSUB_SOCKET_GLUE_MAX_CHANNELS.
 * @param[out] error Buffer for the reason if creating fails, e.g. a host that cannot be resolved. Can be NULL if
 *                   error_size is 0.
 * @param error_size Size of the error buffer.
 * @return Glue context handle on success, NULL on error.
 */
cansub_socket_glue_ctx *cansub_socket_glue_create(cansub_context_options const *options, size_t count, char *error,
                                                  size_t error_size);

/**
 * Destroy a glue context.
 *
 * Stops the I/O thread, abandons any open transport and destroys the CANsub contexts. Close the contexts first for a
 * graceful shutdown, see @ref cansub_socket_glue_close().
 *
 * @param glue Glue context handle. NULL is ignored.
 */
void cansub_socket_glue_destroy(cansub_socket_glue_ctx *glue);

/**
 * Acquire the glue lock, which serializes all calls on the CANsub contexts of this glue context.
 *
 * @param glue Glue context handle.
 */
void cansub_socket_glue_lock(cansub_socket_glue_ctx *glue);

/**
 * Release the glue lock and wake the I/O thread, so it picks up any transport work the host's calls created.
 *
 * @param glue Glue context handle.
 */
void cansub_socket_glue_unlock(cansub_socket_glue_ctx *glue);

/**
 * Get a CANsub context by index. Only use it while holding the lock.
 *
 * @param glue Glue context handle.
 * @param index Index of the CANsub context.
 * @return CANsub context, NULL if glue is NULL or the index is out of range.
 */
cansub_ctx *cansub_socket_glue_context(cansub_socket_glue_ctx *glue, size_t index);

/**
 * Run a block with the glue lock held and `api` set to the CANsub context at `index`.
 *
 * The lock is released when the block ends. The block can be left early with break or continue, but not with return
 * or goto, as these skip the release.
 *
 * @param glue Glue context handle.
 * @param index Index of the CANsub context.
 * @param api Name of the cansub_ctx pointer declared for the block.
 */
#define CANSUB_SOCKET_GLUE_WITH(glue, index, api)                                                                   \
    for (int cansub_glue_guard_ = (cansub_socket_glue_lock(glue), 1); cansub_glue_guard_ != 0;                      \
         cansub_socket_glue_unlock(glue), cansub_glue_guard_ = 0)                                                   \
        /* The inner loop makes break and continue end the block without skipping the release. */                   \
        for (cansub_ctx *api = cansub_socket_glue_context((glue), (index)); cansub_glue_guard_ != 0;                \
             cansub_glue_guard_ = 0)

/**
 * Wait without holding the lock until the context at index has (ready & mask) != 0, a context changes state or the
 * timeout expires.
 *
 * CAN_TX and CONTROL_REQUEST report capacity and stay set while there is space. Only include them in the mask while
 * there is something to send, otherwise the wait returns at once.
 *
 * @param glue Glue context handle.
 * @param index Index of the CANsub context.
 * @param mask Ready flags to wait for, see @ref cansub_ready_code.
 * @param timeout_ms Timeout in milliseconds. 0 only checks.
 * @return The ready flags of the context at wake-up, 0 if the index is out of range. Compare with the mask, the state
 *         or the time to see why it returned.
 */
cansub_ready cansub_socket_glue_wait(cansub_socket_glue_ctx *glue, size_t index, cansub_ready mask, uint32_t timeout_ms);

/**
 * Wait without holding the lock until any context has (ready & masks[i]) != 0 or changes state, or the timeout expires.
 *
 * @param glue Glue context handle.
 * @param masks Ready flags to wait for, one per context.
 * @param timeout_ms Timeout in milliseconds. 0 only checks.
 * @return Bit i is set if context i woke the wait. 0 on timeout.
 */
uint32_t cansub_socket_glue_wait_multiple(cansub_socket_glue_ctx *glue, cansub_ready const *masks, uint32_t timeout_ms);

/**
 * End the transport of a stream without draining it, e.g. when a host timeout expires.
 *
 * Call without holding the lock. The I/O thread ends the transport on its next round, see
 * @ref cansub_conventions_timeouts for the effect.
 *
 * @param glue Glue context handle.
 * @param index Index of the CANsub context.
 * @param stream Stream, see @ref cansub_stream_code.
 */
void cansub_socket_glue_end_transport(cansub_socket_glue_ctx *glue, size_t index, cansub_stream stream);

/**
 * Get a monotonic time in ns, e.g. for @ref cansub_socket_glue_sleep_until().
 *
 * @return Monotonic time in ns.
 */
uint64_t cansub_socket_glue_now(void);

/**
 * Sleep until a deadline from @ref cansub_socket_glue_now().
 *
 * @param deadline Time to return (at the latest), in ns.
 * @return True if the deadline was reached, false if interrupted earlier.
 */
bool cansub_socket_glue_sleep_until(uint64_t deadline);

/**
 * @defgroup cansub_socket_glue_helpers Helpers
 * @brief Blocking setup helpers on top of the glue. Optional: hosts may use the CANsub API directly instead.
 *
 * Do not call them while holding the lock. Helper requests on one context run one at a time; do not mix them with
 * cansub_request_send() calls of the host on the same context.
 * @{
 */

/**
 * CAN PHY settings applied by @ref cansub_socket_glue_setup() and @ref cansub_socket_glue_open().
 *
 * Zero-initialize the struct and set `struct_size` to `sizeof(cansub_socket_glue_phy)`. Fields left 0 use the defaults.
 */
typedef struct cansub_socket_glue_phy
{
    /** Size of this struct as known by the caller: sizeof(cansub_socket_glue_phy). */
    size_t struct_size;
    /** Nominal bit rate in bit/s, e.g. 500000. Required. */
    uint32_t bitrate;
    /** Nominal sample point in 0.01 %. 0 means 8750 (87.5 %). */
    uint32_t sample_point;
    /** Data bit rate in bit/s for frames with BRS. 0 means the larger of bitrate and 1 Mbit/s. */
    uint32_t data_bitrate;
    /** Data sample point in 0.01 %. 0 means 8000 (80 %). */
    uint32_t data_sample_point;
    /** Non-zero for listen-only mode. */
    uint32_t listen_only;
    /** Non-zero to receive error frames (@ref CANSUB_FRAME_FLAG_ERROR). */
    uint32_t error_frames;
    /** Non-zero to receive transmit acknowledgements (@ref CANSUB_FRAME_FLAG_TX). */
    uint32_t tx_ack_frames;
} cansub_socket_glue_phy;

/**
 * Send a REST request and wait for its response.
 *
 * Responses are matched to the request by its tag. If the response does not arrive in time, the control transport is
 * ended, which fails the request, and the next request starts on a new transport.
 *
 * @param glue Glue context handle.
 * @param index Index of the CANsub context.
 * @param method HTTP method, e.g. "GET".
 * @param path Absolute path, e.g. "/api/info".
 * @param body JSON body as a NUL-terminated string, sent as application/json. NULL for no body.
 * @param[out] buffer Buffer for the response body, not NUL terminated. Can be NULL if buffer_size is 0.
 * @param buffer_size Size of the buffer. Longer bodies are truncated.
 * @param[out] http_status HTTP status code. Ignored if NULL.
 * @param timeout_ms Timeout in milliseconds.
 * @return Body size before truncation (0 or positive) on a response, else a negative @ref cansub_result_code:
 *         @ref CANSUB_RESULT_TIMEOUT if no response arrived in time, @ref CANSUB_RESULT_CONNECTION_LOST if the
 *         connection failed or was lost.
 */
cansub_result cansub_socket_glue_request(cansub_socket_glue_ctx *glue, size_t index, char const *method,
                                         char const *path, char const *body, void *buffer, size_t buffer_size,
                                         uint32_t *http_status, uint32_t timeout_ms);

/**
 * Set up a context without opening it: check the remote API version, and with phy set, wait until the channel is
 * stopped and set the PHY.
 *
 * Hosts that configure more before opening (e.g. filters or transmit sequences with @ref cansub_socket_glue_request())
 * call this, then their own requests, then @ref cansub_socket_glue_start(). Others call @ref cansub_socket_glue_open().
 *
 * @param glue Glue context handle.
 * @param index Index of the CANsub context.
 * @param phy PHY settings. NULL keeps the PHY settings of the device.
 * @param timeout_ms Timeout in milliseconds.
 * @param[out] api_version Remote API version as from cansub_api_version_check(): MAJOR in the upper 16 bits, MINOR
 *                         in the lower 16 bits. Written whenever the version can be parsed, else 0. Can be NULL.
 * @param[out] error Buffer for a message if it fails. Can be NULL if error_size is 0.
 * @param error_size Size of the error buffer.
 * @return Result, as for @ref cansub_socket_glue_open() except the data stream codes.
 */
cansub_result cansub_socket_glue_setup(cansub_socket_glue_ctx *glue, size_t index, cansub_socket_glue_phy const *phy,
                                       uint32_t timeout_ms, uint32_t *api_version, char *error, size_t error_size);

/**
 * Open the data stream of a context (cansub_open()) and wait for @ref CANSUB_STATE_OPEN. Call
 * @ref cansub_socket_glue_setup() or check the version yourself first.
 *
 * @param glue Glue context handle.
 * @param index Index of the CANsub context.
 * @param timeout_ms Timeout in milliseconds. On expiry, the data transport is ended.
 * @param[out] error Buffer for a message if it fails. Can be NULL if error_size is 0.
 * @param error_size Size of the error buffer.
 * @return Result, as for @ref cansub_socket_glue_open().
 */
cansub_result cansub_socket_glue_start(cansub_socket_glue_ctx *glue, size_t index, uint32_t timeout_ms, char *error,
                                       size_t error_size);

/**
 * Open a context: @ref cansub_socket_glue_setup(), then @ref cansub_socket_glue_start().
 *
 * With phy set, the channel must be stopped (no other client on it) before the PHY is set. The helper waits for that
 * within the timeout, e.g. while the device still stops the channel of a previous session.
 *
 * @param glue Glue context handle.
 * @param index Index of the CANsub context.
 * @param phy PHY settings. NULL keeps the PHY settings of the device.
 * @param timeout_ms Timeout for the whole sequence in milliseconds.
 * @param[out] api_version Remote API version, as for @ref cansub_socket_glue_setup(). Can be NULL.
 * @param[out] error Buffer for a message if the open fails. Can be NULL if error_size is 0.
 * @param error_size Size of the error buffer.
 * @return Result.
 * @retval CANSUB_RESULT_OK The context is open (@ref CANSUB_STATE_OPEN).
 * @retval CANSUB_RESULT_NOT_SUPPORTED The remote API version is not supported by this library.
 * @retval CANSUB_RESULT_NOT_FOUND No bit timing matches the requested bit rates.
 * @retval CANSUB_RESULT_AGAIN The channel did not stop in time, e.g. another client uses it.
 * @retval CANSUB_RESULT_TIMEOUT A request or the data stream did not complete in time.
 * @retval CANSUB_RESULT_CONNECTION_REJECTED The remote answered a request with an HTTP error.
 * @retval CANSUB_RESULT_CONNECTION_LOST The connection failed or was lost.
 * @retval Other The data stream failed, see @ref cansub_error().
 */
cansub_result cansub_socket_glue_open(cansub_socket_glue_ctx *glue, size_t index, cansub_socket_glue_phy const *phy,
                                      uint32_t timeout_ms, uint32_t *api_version, char *error, size_t error_size);

/**
 * Close a context and wait for @ref CANSUB_STATE_CLOSED.
 *
 * Follows @ref cansub_conventions_timeouts: cansub_close(), then cansub_close_force() after half the timeout, then ends
 * both transports. Frames received meanwhile are discarded, as the remote's close confirmation is only processed
 * behind them; read the frames you need before closing. The context cannot be opened again, destroy the glue context
 * afterwards.
 *
 * @param glue Glue context handle.
 * @param index Index of the CANsub context.
 * @param timeout_ms Timeout in milliseconds.
 * @return Result.
 * @retval CANSUB_RESULT_OK Closed. @ref cansub_error() reports how the data stream ended.
 * @retval CANSUB_RESULT_AGAIN The transports were ended, but the context did not report closed in time.
 */
cansub_result cansub_socket_glue_close(cansub_socket_glue_ctx *glue, size_t index, uint32_t timeout_ms);

/** @} */

#ifdef __cplusplus
}
#endif

#endif // CANSUB_LIBRARY_CANSUB_SOCKET_GLUE_H
