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
)

set(LIBRARY_INCLUDE_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_library(cansub_socket_glue STATIC ${LIBRARY_SOURCE_FILES})
add_library(cansub_socket_glue_shared SHARED ${LIBRARY_SOURCE_FILES})

# Public targets. Consumers link against these, all other targets are internal.
add_library(cansub::cansub_socket_glue ALIAS cansub_socket_glue)
add_library(cansub::cansub_socket_glue_shared ALIAS cansub_socket_glue_shared)

# Set common properties for both libraries.
set(CANSUB_SOCKET_GLUE_LIBRARIES cansub_socket_glue cansub_socket_glue_shared)
foreach (lib ${CANSUB_SOCKET_GLUE_LIBRARIES})
    target_include_directories(${lib} PUBLIC ${LIBRARY_INCLUDE_DIRS})
    target_link_libraries(${lib} PUBLIC cansub::cansub)

    target_compile_options(${lib} PRIVATE $<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic> $<$<C_COMPILER_ID:MSVC>:/W4>)
    target_link_options(${lib} PRIVATE $<$<PLATFORM_ID:Linux>:LINKER:--no-undefined>)

    if(WIN32)
        target_sources(${lib} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/cansub_socket_glue_win32.c)
        target_link_libraries(${lib} PRIVATE ws2_32)
    else()
        target_sources(${lib} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/cansub_socket_glue_posix.c)
        find_package(Threads REQUIRED)
        target_link_libraries(${lib} PRIVATE Threads::Threads)
    endif()
endforeach ()


