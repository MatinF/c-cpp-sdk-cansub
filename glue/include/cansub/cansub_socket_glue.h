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

/** Socket glue context. */
typedef struct cansub_socket_glue_ctx cansub_socket_glue_ctx;

/**
 * Create a new CANsub glue context.
 *
 * @param options Options used to create the CANsub context.
 * @return Glue context handle on success, NULL on error.
 */
cansub_socket_glue_ctx *cansub_socket_glue_create(cansub_context_options const *options);

/**
 * Create a new CANsub glue context which can handle multiple CANsub channels.
 *
 * @param options Array of options used to create each CANsub context.
 * @param num_configs Number of options in the array. At most 32.
 * @return Glue context handle on success, NULL on error.
 */
cansub_socket_glue_ctx *cansub_socket_glue_create_multiple(cansub_context_options const *options, size_t num_configs);

/**
 * Destroy a CANsub glue context.
 *
 * Releases all resources associated with the context. This means that all the channels are closed and the CANsub
 * contexts are destroyed.
 *
 * @param glue Glue context handle.
 */
void cansub_socket_glue_destroy(cansub_socket_glue_ctx *glue);

/**
 * Acquire (lock) the lock for the CANsub glue context. Needed when accessing the nested CANsub contexts.
 *
 * @param glue Glue context handle.
 */
void cansub_glue_lock(cansub_socket_glue_ctx *glue);

/**
 * Release (unlock) the lock previously acquired via @ref cansub_glue_lock().
 *
 * @param glue Glue context handle.
 */
void cansub_glue_unlock(cansub_socket_glue_ctx *glue);

/**
 * Get the handle to the internal CANsub context. Requires that the glue lock is acquired first.
 *
 * This function is the single channel variant, which will always take the first channel.
 *
 * @param glue Glue context handle.
 * @return Pointer to the internal CANsub context.
 */
cansub_ctx *cansub_socket_glue_context(cansub_socket_glue_ctx *glue);

/**
 * Get the handle to the internal CANsub context. Requires that the glue lock is acquired first.
 *
 * This function is the multichannel variant.
 *
 * @param glue Glue context handle.
 * @param index Channel index in the original options array.
 * @return Pointer to the internal CANsub context.
 */
cansub_ctx *cansub_socket_glue_context_at(cansub_socket_glue_ctx *glue, size_t index);

/**
 * Helper macro to run a statement with the CANsub context acquired from a glue context.
 *
 * The acquired context is released when the block ends. The block can be stopped early with either break or continue.
 * It is not permitted to use return or goto to leave the block, as this skips the cleanup.
 *
 * @param glue Glue context handle.
 * @param api Name of the cansub_ctx pointer declared for the block.
 */
#define CANSUB_SOCKET_GLUE_LOCKED(glue)                                                                             \
    for (int cansub_glue_guard_ = (cansub_socket_glue_lock(glue), 1);                                               \
         cansub_glue_guard_ != 0;                                                                                   \
         cansub_socket_glue_unlock(glue), cansub_glue_guard_ = 0)                                                   \
        /* NOTE: We have this nested for loop in order to ensure a break does not skip cleanup */                   \
        for (; cansub_glue_guard_ != 0; cansub_glue_guard_ = 0)

/**
 * Wait for an event to become available.
 *
 * This function is the single channel variant, which will always take the first channel.
 *
 * @param glue Glue context handle.
 * @param mask Ready flags mask.
 * @param timeout_ms Timeout in milliseconds.
 * @return Ready flags that became available.
 */
cansub_ready cansub_socket_glue_wait(cansub_socket_glue_ctx *glue, cansub_ready mask, uint32_t timeout_ms);

/**
 * Wait for an event to become available.
 *
 * This function is the multichannel variant.
 *
 * @param glue Glue context handle.
 * @param masks Array of ready flags masks. Must have the same length as the number of channels the glue context was
 *              created with.
 * @param timeout_ms Timeout in milliseconds.
 * @return Which channels became available.
 */
uint32_t cansub_socket_glue_wait_multiple(cansub_socket_glue_ctx *glue, cansub_ready const *masks, uint32_t timeout_ms);

/**
 * End a transport stream without draining any pending data, e.g. on a timeout.
 *
 * This function is the single channel variant, which will always take the first channel.
 *
 * @param glue Glue context handle.
 * @param stream CANsub API stream handle.
 */
void cansub_socket_glue_end_transport(cansub_socket_glue_ctx *glue, cansub_stream stream);

/**
 * End a transport stream without draining any pending data, e.g. on a timeout.
 *
 * This function is the multichannel variant.
 *
 * @param glue Glue context handle.
 * @param stream CANsub API stream handle.
 * @param index Channel index in the original options array.
 */
void cansub_socket_glue_end_transport_at(cansub_socket_glue_ctx *glue, cansub_stream stream, size_t index);

/**
 * Get the current epoch in ns for usage in @ref cansub_socket_glue_sleep_until.
 *
 * @return The current epoch in ns.
 */
uint64_t cansub_socket_glue_now(void);

/**
 * Sleep (block) until a deadline in ns.
 *
 * @param deadline Time to return (at latest).
 * @return True if not interrupted earlier.
 */
bool cansub_socket_glue_sleep_until(uint64_t deadline);

#ifdef __cplusplus
}
#endif

#endif // CANSUB_LIBRARY_CANSUB_SOCKET_GLUE_H
