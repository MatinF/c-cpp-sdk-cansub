# Socket Glue Example

This example showcases a small socket glue layer for use with the CANsub library.

## Scope

The glue example owns the sockets and an IO thread for driving data over them. The caller will still use the full CANsub API for interacting with the remote CANsub device. This example just removes the socket handling.

## Calls handled by the glue layer

This example glue layer will handle the following calls of the CANsub API:

* `cansub_data_connected()`
* `cansub_data_drain()`
* `cansub_data_drain_consume()`
* `cansub_data_drain_peek()`
* `cansub_data_sink()`
* `cansub_data_sink_space()`
* `cansub_data_eof()`
* `cansub_context_create()`
* `cansub_context_destroy()`

When the application needs access to the CANsub API, it should use the accessors functions provided by the glue layer. These serialize the accesses via an internal lock. Once done, the context should be released, so the IO thread can continue to forward data from/to the sockets.

Calls to `cansub_library_init()` and `cansub_library_deinit()` will be handled by the glue layer.
