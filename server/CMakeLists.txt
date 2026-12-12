# SPDX-License-Identifier: MIT
configure_file(src/build_info.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/include/eros/server/build_info.hpp" @ONLY)

add_library(eros_server_cli STATIC src/cli.cpp)
target_include_directories(eros_server_cli PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/include")
target_link_libraries(eros_server_cli PRIVATE eros_warnings)

add_executable(eros-engine-cpp src/main.cpp)
target_link_libraries(eros-engine-cpp PRIVATE eros_server_cli eros_warnings)

add_executable(eros_server_tests tests/cli_test.cpp)
target_link_libraries(eros_server_tests PRIVATE eros_server_cli eros_warnings Catch2::Catch2WithMain)
catch_discover_tests(eros_server_tests)

add_test(NAME version_line COMMAND eros-engine-cpp --version)
set_tests_properties(version_line PROPERTIES
  PASS_REGULAR_EXPRESSION "^eros-engine-cpp [0-9]+\\.[0-9]+\\.[0-9]+ \\(eros-engine v[0-9]+\\.[0-9]+\\.[0-9]+\\)\n$")
