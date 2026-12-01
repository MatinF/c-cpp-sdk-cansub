# SPDX-License-Identifier: MIT

cmake_minimum_required(VERSION 3.27)

project(cansub)

add_subdirectory(src)

# Optional socket glue: owns the sockets and an I/O thread for hosts that do not want to drive the transports.
if (WIN32 OR (UNIX AND NOT APPLE))
    set(CANSUB_SOCKET_GLUE_DEFAULT ON)
else ()
    set(CANSUB_SOCKET_GLUE_DEFAULT OFF)
endif ()
option(CANSUB_BUILD_SOCKET_GLUE "Build the socket glue library (cansub::cansub_socket_glue)" ${CANSUB_SOCKET_GLUE_DEFAULT})

if (CANSUB_BUILD_SOCKET_GLUE)
    add_subdirectory(glue)
endif ()
