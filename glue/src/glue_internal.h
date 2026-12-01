/* SPDX-License-Identifier: MIT */

#ifndef CANSUB_LIBRARY_GLUE_INTERNAL_H
#define CANSUB_LIBRARY_GLUE_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "cansub/cansub_socket_glue.h"

/** CAN channel (1-based) of the context at index, as given in its options. 0 if the index is out of range. */
uint32_t glue_channel_number(cansub_socket_glue_ctx const *glue, size_t index);

/** End a transport like cansub_socket_glue_end_transport(), and wait until the I/O thread has ended it or the deadline
 * (glue time, ns) passes. Ending a control transport fails its pending request before this returns. */
void glue_end_transport_wait(cansub_socket_glue_ctx *glue, size_t index, cansub_stream stream, uint64_t deadline);

/** Serialize the helpers' requests on the context at index (valid index required). */
void glue_helper_lock(cansub_socket_glue_ctx *glue, size_t index);
void glue_helper_unlock(cansub_socket_glue_ctx *glue, size_t index);

#endif // CANSUB_LIBRARY_GLUE_INTERNAL_H
