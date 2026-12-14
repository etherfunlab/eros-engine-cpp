# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.28)

# The project version is the one authority for this implementation's version.
project(eros-engine-cpp VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# No C++ modules; GCC module-scanning flags would also reach clang-tidy through compile_commands.json.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
# Rust never contracts floating-point operations; results must match upstream bit for bit.
add_compile_options(-ffp-contract=off)

# The pinned upstream tag; one line, read stripped.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/UPSTREAM")
file(STRINGS "${PROJECT_SOURCE_DIR}/UPSTREAM" EROS_UPSTREAM_TAG LIMIT_COUNT 1)
string(STRIP "${EROS_UPSTREAM_TAG}" EROS_UPSTREAM_TAG)

add_library(eros_warnings INTERFACE)
target_compile_options(eros_warnings INTERFACE -Wall -Wextra -Wpedantic -Werror)

find_package(Catch2 3 CONFIG REQUIRED)
include(Catch)
enable_testing()

add_subdirectory(core)
add_subdirectory(llm)
add_subdirectory(store)
add_subdirectory(server)
