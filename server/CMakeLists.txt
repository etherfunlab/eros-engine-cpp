# SPDX-License-Identifier: MIT
configure_file(src/build_info.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/include/eros/server/build_info.hpp" @ONLY)

add_library(eros_server_cli STATIC src/cli.cpp)
target_include_directories(eros_server_cli PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/include")
target_link_libraries(eros_server_cli PUBLIC eros_store PRIVATE eros_warnings)

add_library(eros_server_http STATIC src/http/rejection.cpp)
target_include_directories(eros_server_http PUBLIC src)
target_link_libraries(eros_server_http PUBLIC eros_core PRIVATE eros_warnings)

add_executable(eros-engine-cpp src/main.cpp)
target_link_libraries(eros-engine-cpp PRIVATE eros_server_cli eros_warnings)

add_executable(eros_server_tests tests/cli_test.cpp tests/rejection_test.cpp)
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
