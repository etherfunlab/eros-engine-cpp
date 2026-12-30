# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.28)

# UPSTREAM is the one authority for this implementation's version: a release takes the version of
# the upstream tag it follows, so the project version is that tag without its `v`. The tag is one
# line, read stripped; reconfiguring picks up a changed UPSTREAM.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/UPSTREAM")
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/UPSTREAM" EROS_UPSTREAM_TAG LIMIT_COUNT 1)
string(STRIP "${EROS_UPSTREAM_TAG}" EROS_UPSTREAM_TAG)
string(REGEX REPLACE "^v" "" EROS_UPSTREAM_VERSION "${EROS_UPSTREAM_TAG}")

include(cmake/version_suffix.cmake)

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
# GCC 14's optimiser reports coroutine frames and std::optional members that are initialised.
# clang-tidy's analyzer looks for the real ones.
target_compile_options(eros_warnings INTERFACE
  $<$<CXX_COMPILER_ID:GNU>:-Wno-maybe-uninitialized>)

find_package(Catch2 3 CONFIG REQUIRED)
include(Catch)
enable_testing()

add_subdirectory(core)
add_subdirectory(llm)
add_subdirectory(store)
add_subdirectory(server)
include(cmake/install.cmake)

# Configuring accepts the suffixes a release tag may have and refuses any other.
add_test(NAME version_suffix_accepts_fix_release
  COMMAND "${CMAKE_COMMAND}" -DEROS_VERSION_SUFFIX=-12
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/version_suffix.cmake")
add_test(NAME version_suffix_accepts_pre_release
  COMMAND "${CMAKE_COMMAND}" -DEROS_VERSION_SUFFIX=-dev.3
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/version_suffix.cmake")
add_test(NAME version_suffix_refuses_any_other
  COMMAND "${CMAKE_COMMAND}" -DEROS_VERSION_SUFFIX=-rc.1
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/version_suffix.cmake")
set_tests_properties(version_suffix_refuses_any_other PROPERTIES
  PASS_REGULAR_EXPRESSION "EROS_VERSION_SUFFIX must be empty, -N or -dev\\.N, not '-rc\\.1'")

# Off by default, so that CI proves every file includes what it uses and clang-tidy reads a compile
# database without another compiler's precompiled header. The `fast` preset turns it on.
option(EROS_PCH "Precompile the headers most files include" OFF)
if(EROS_PCH)
  foreach(target IN ITEMS eros_core eros_core_tests eros_llm eros_llm_tests eros_store
      eros_store_tests eros_server_cli eros_server_prompt eros_server_tests)
    target_precompile_headers(${target} PRIVATE
      <algorithm> <array> <chrono> <cstdint> <expected> <format> <functional> <map> <memory>
      <optional> <span> <string> <string_view> <tuple> <utility> <variant> <vector>)
  endforeach()
  foreach(target IN ITEMS eros_core eros_core_tests eros_llm eros_llm_tests eros_store
      eros_store_tests eros_server_prompt)
    target_precompile_headers(${target} PRIVATE <nlohmann/json.hpp>)
  endforeach()
  foreach(target IN ITEMS eros_llm eros_llm_tests eros_store eros_store_tests eros_server_cli
      eros_server_tests)
    target_precompile_headers(${target} PRIVATE <boost/asio.hpp>)
  endforeach()
  foreach(target IN ITEMS eros_core_tests eros_llm_tests eros_store_tests eros_server_tests)
    target_precompile_headers(${target} PRIVATE <catch2/catch_test_macros.hpp>)
  endforeach()
  target_precompile_headers(eros_server_cli PRIVATE "${CMAKE_SOURCE_DIR}/store/include/eros/store/query.hpp")
  target_precompile_headers(eros_server_tests PRIVATE "${CMAKE_SOURCE_DIR}/store/include/eros/store/query.hpp")
endif()
