# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.28)

# UPSTREAM is the one authority for this implementation's version: a release takes the version of
# the upstream tag it follows, so the project version is that tag without its `v`. The tag is one
# line, read stripped; reconfiguring picks up a changed UPSTREAM.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/UPSTREAM")
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/UPSTREAM" EROS_UPSTREAM_TAG LIMIT_COUNT 1)
string(STRIP "${EROS_UPSTREAM_TAG}" EROS_UPSTREAM_TAG)
string(REGEX REPLACE "^v" "" EROS_UPSTREAM_VERSION "${EROS_UPSTREAM_TAG}")

project(eros-engine-cpp VERSION ${EROS_UPSTREAM_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# No C++ modules; GCC module-scanning flags would also reach clang-tidy through compile_commands.json.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
# Rust never contracts floating-point operations; results must match upstream bit for bit.
add_compile_options(-ffp-contract=off)

add_library(eros_warnings INTERFACE)
target_compile_options(eros_warnings INTERFACE -Wall -Wextra -Wpedantic -Werror)

find_package(Catch2 3 CONFIG REQUIRED)
include(Catch)
enable_testing()

add_subdirectory(core)
add_subdirectory(llm)
add_subdirectory(store)
add_subdirectory(server)
