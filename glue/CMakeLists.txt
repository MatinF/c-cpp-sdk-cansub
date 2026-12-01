# SPDX-License-Identifier: MIT

project(cansub_socket_glue C)

# Global config.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_C_VISIBILITY_PRESET hidden)

# Enforce C11 standard.
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(LIBRARY_SOURCE_FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cansub_socket_glue.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cansub_socket_glue_helpers.c
)

if (WIN32)
    list(APPEND LIBRARY_SOURCE_FILES ${CMAKE_CURRENT_SOURCE_DIR}/src/cansub_socket_glue_win32.c)
else ()
    list(APPEND LIBRARY_SOURCE_FILES ${CMAKE_CURRENT_SOURCE_DIR}/src/cansub_socket_glue_posix.c)
endif ()

# Static only: it links the static core library, so consumers get one archive pair and no DLL to ship.
add_library(cansub_socket_glue STATIC ${LIBRARY_SOURCE_FILES})

# Public target. Consumers link against this one.
add_library(cansub::cansub_socket_glue ALIAS cansub_socket_glue)

target_include_directories(cansub_socket_glue PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(cansub_socket_glue PUBLIC cansub::cansub)
target_compile_options(cansub_socket_glue PRIVATE $<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic> $<$<C_COMPILER_ID:MSVC>:/W4>)

if (WIN32)
    target_link_libraries(cansub_socket_glue PUBLIC ws2_32)
else ()
    find_package(Threads REQUIRED)
    target_link_libraries(cansub_socket_glue PUBLIC Threads::Threads)
endif ()
