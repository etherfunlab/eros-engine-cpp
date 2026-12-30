# SPDX-License-Identifier: MIT
find_package(nlohmann_json CONFIG REQUIRED)

add_library(eros_core STATIC
  src/affinity.cpp
  src/base64.cpp
  src/cycle.cpp
  src/debug_str.cpp
  src/effects.cpp
  src/events.cpp
  src/ghost.cpp
  src/group.cpp
  src/json.cpp
  src/json_path.cpp
  src/json_read.cpp
  src/json_struct_write.cpp
  src/json_write.cpp
  src/needs.cpp
  src/pde.cpp
  src/persona.cpp
  src/relationship.cpp
  src/rust_format.cpp
  src/scope.cpp
  src/text.cpp
  src/time.cpp
  src/tone.cpp
  src/types.cpp
  src/tz.cpp
  src/uuid.cpp)
target_include_directories(eros_core PUBLIC include)
target_link_libraries(eros_core PUBLIC nlohmann_json::nlohmann_json PRIVATE eros_warnings)

add_executable(eros_core_tests
  tests/affinity_test.cpp
  tests/cycle_test.cpp
  tests/effects_test.cpp
  tests/events_test.cpp
  tests/ghost_test.cpp
  tests/group_test.cpp
  tests/json_golden_test.cpp
  tests/json_read_test.cpp
  tests/needs_test.cpp
  tests/pde_test.cpp
  tests/persona_test.cpp
  tests/relationship_test.cpp
  tests/rust_format_test.cpp
  tests/scope_test.cpp
  tests/support_test.cpp
  tests/text_test.cpp
  tests/tone_test.cpp
  tests/types_test.cpp
  tests/tz_test.cpp
  tests/support/sorted_dump.cpp)
# The tests of a module that call its private items include `src/<m>_internal.hpp`; the test
# support code is included as `support/<name>.hpp`.
target_include_directories(eros_core_tests PRIVATE src tests)
target_compile_definitions(eros_core_tests PRIVATE EROS_REPO_ROOT="${PROJECT_SOURCE_DIR}")
target_link_libraries(eros_core_tests PRIVATE eros_core eros_warnings Catch2::Catch2WithMain)
# Test tags become ctest labels: a test tagged `[slow]` is labelled `slow`, which local runs leave out
# with `ctest -LE slow`.
catch_discover_tests(eros_core_tests ADD_TAGS_AS_LABELS)
