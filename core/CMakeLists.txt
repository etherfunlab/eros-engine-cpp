# SPDX-License-Identifier: MIT
find_package(nlohmann_json CONFIG REQUIRED)

add_library(eros_core STATIC
  src/affinity.cpp
  src/cycle.cpp
  src/effects.cpp
  src/events.cpp
  src/ghost.cpp
  src/group.cpp
  src/json.cpp
  src/needs.cpp
  src/pde.cpp
  src/persona.cpp
  src/relationship.cpp
  src/scope.cpp
  src/time.cpp
  src/tone.cpp
  src/types.cpp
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
  tests/needs_test.cpp
  tests/pde_test.cpp
  tests/persona_test.cpp
  tests/relationship_test.cpp
  tests/scope_test.cpp
  tests/support_test.cpp
  tests/text_test.cpp
  tests/tone_test.cpp
  tests/types_test.cpp)
# The tests of a module that call its private items include `src/<m>_internal.hpp`.
target_include_directories(eros_core_tests PRIVATE src)
target_link_libraries(eros_core_tests PRIVATE eros_core eros_warnings Catch2::Catch2WithMain)
catch_discover_tests(eros_core_tests)
