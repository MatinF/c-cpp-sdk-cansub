# C/C++ SDK for CANsub

This repository contains the common core code for CANsub projects, aiming to interface with CANsub CAN interfaces from [CSS Electronics](https://www.csselectronics.com/) over the remote API.

The core library is written in C and exposes a C API for other languages to consume via their respective foreign function interface (FFI) bindings. It is designed around sans-IO, so the core library does not handle any I/O operations itself.

## Layout

```
├── docs                # Auxiliary documentation for the core library.
├── glue                # Optional socket glue: sockets, I/O thread and setup helpers on top of the core library.
├── include             # Global header files for the core library.
└── src                 # Source code for the core library.
```

## Specification

The spec is the C API defined in `include/cansub/cansub_ffi.h`.
Auxiliary documentation can be found in the `docs` directory.

## Integration

There are two ways to integrate the library:

* **Socket glue** (`glue/`, `cansub::cansub_socket_glue`): The glue owns the sockets and an I/O thread, and optional helpers check the remote API version, set the bit rate, open and close. The host only handles frames, see `glue/README.md`. This suits drivers and tools without an event loop of their own.
* **Core only** (`cansub::cansub`): The host drives the transports itself, e.g. with the sockets of its own framework. The rest of this section describes what that takes.

As the library is sans-IO, the caller must handle the sockets and move bytes between them and the library according to the specification in the C API header file. The library uses up to two TCP streams at once:

* One dedicated to live WebSocket data (data).
* One dedicated to HTTP REST calls (control).

The library may request that the control transport be closed and opened many times.

It is up to the caller to resolve the host passed to the library and connect to the correct port. The caller should not try to interpret the data in the transports, as the library handles the full TLS stack itself. Detection of dead streams has to be done by the caller via e.g. TCP keep-alive monitoring.

The HDLC frame format used to encode CAN frames is abstracted away by the library. Some of the HTTP REST call complexity can also be offloaded to the library, but JSON parsing is left to the caller.

## Building

The build uses CMake, and all dependencies are included in `src/thirdparty`:

```sh
cmake -S . -B build
cmake --build build -j
```

This builds a static library that bundles the third-party code (`libcansub.a`, `cansub_static.lib` with MSVC) and a shared library (`libcansub.so`, `cansub.dll` on Windows).

Options:

* `CANSUB_BUILD_SOCKET_GLUE` (default ON on Windows and Linux): The socket glue, a static library.

## License

The C/C++ SDK for CANsub is licensed under the MIT License, see `LICENSE`.

The third-party code under `src/thirdparty` keeps its own licenses. Their notices are collected in `THIRD_PARTY_NOTICES.md`.
