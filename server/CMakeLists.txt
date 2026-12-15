# SPDX-License-Identifier: MIT
configure_file(src/build_info.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/include/eros/server/build_info.hpp" @ONLY)

# The carried OpenAPI document is embedded into the executable as a byte array.
set(openapi_json "${PROJECT_SOURCE_DIR}/carried/crates/eros-engine-server/openapi.json")
set(embedded_openapi_cpp "${CMAKE_CURRENT_BINARY_DIR}/embedded_openapi.cpp")
add_custom_command(
  OUTPUT "${embedded_openapi_cpp}"
  COMMAND "${CMAKE_COMMAND}" "-DINPUT=${openapi_json}" "-DOUTPUT=${embedded_openapi_cpp}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_openapi.cmake"
  DEPENDS "${openapi_json}" cmake/embed_openapi.cmake
  VERBATIM)

add_library(eros_server_cli STATIC
  src/anyhow.cpp
  src/cli.cpp
  src/config/dotenv.cpp
  src/config/env.cpp
  src/log.cpp
  src/openapi.cpp
  src/personas.cpp
  "${embedded_openapi_cpp}")
# llm's TOML bridge and its Rust number parsing and formatting are internal headers of llm.
target_include_directories(eros_server_cli
  PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/include"
  PRIVATE "${PROJECT_SOURCE_DIR}/llm/src")
target_link_libraries(eros_server_cli PUBLIC eros_store PRIVATE eros_llm eros_warnings)

add_library(eros_server_http STATIC src/http/rejection.cpp)
target_include_directories(eros_server_http PUBLIC src)
target_link_libraries(eros_server_http PUBLIC eros_core PRIVATE eros_warnings)

add_executable(eros-engine-cpp src/main.cpp)
target_link_libraries(eros-engine-cpp PRIVATE eros_server_cli eros_warnings)

add_executable(eros_server_tests
  tests/cli_test.cpp
  tests/dotenv_test.cpp
  tests/env_test.cpp
  tests/log_test.cpp
  tests/rejection_test.cpp)
target_include_directories(eros_server_tests PRIVATE "${PROJECT_SOURCE_DIR}/store/tests")
target_compile_definitions(eros_server_tests PRIVATE
  EROS_ENGINE_CPP_EXE="$<TARGET_FILE:eros-engine-cpp>"
  EROS_REPO_ROOT="${PROJECT_SOURCE_DIR}")
add_dependencies(eros_server_tests eros-engine-cpp)
target_link_libraries(eros_server_tests PRIVATE eros_server_cli eros_server_http eros_warnings
  Catch2::Catch2WithMain)
catch_discover_tests(eros_server_tests)

add_test(NAME version_line COMMAND eros-engine-cpp --version)
set_tests_properties(version_line PROPERTIES
  PASS_REGULAR_EXPRESSION "^eros-engine-cpp [0-9]+\\.[0-9]+\\.[0-9]+ \\(eros-engine v[0-9]+\\.[0-9]+\\.[0-9]+\\)\n$")
