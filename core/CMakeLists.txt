# SPDX-License-Identifier: MIT
find_package(nlohmann_json CONFIG REQUIRED)

add_library(eros_core STATIC src/json.cpp src/time.cpp src/types.cpp src/uuid.cpp)
target_include_directories(eros_core PUBLIC include)
target_link_libraries(eros_core PUBLIC nlohmann_json::nlohmann_json PRIVATE eros_warnings)

add_executable(eros_core_tests tests/support_test.cpp tests/types_test.cpp)
target_link_libraries(eros_core_tests PRIVATE eros_core eros_warnings Catch2::Catch2WithMain)
catch_discover_tests(eros_core_tests)
