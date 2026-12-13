# SPDX-License-Identifier: MIT
find_package(boost_asio CONFIG REQUIRED)
find_package(boost_beast CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(re2 CONFIG REQUIRED)
find_package(tomlplusplus CONFIG REQUIRED)
find_package(ada CONFIG REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

# Becomes a STATIC library when the first module's sources arrive.
add_library(eros_llm INTERFACE)
target_link_libraries(eros_llm INTERFACE
  eros_core
  Boost::asio
  Boost::beast
  OpenSSL::SSL
  OpenSSL::Crypto
  re2::re2
  tomlplusplus::tomlplusplus
  ada::ada)

add_executable(eros_llm_tests
  tests/deps_test.cpp
  tests/fake_provider_test.cpp
  tests/golden_json_test.cpp
  tests/golden_runner_test.cpp
  tests/ops/dep_url_ops.cpp
  tests/ops/harness_ops.cpp
  tests/support/fake_provider.cpp
  tests/support/golden_json.cpp
  tests/support/golden_runner.cpp)
# The tests of a module that call its private items include `src/<m>_internal.hpp`; the test
# support code is included as `support/<name>.hpp`.
target_include_directories(eros_llm_tests PRIVATE src tests)
target_compile_definitions(eros_llm_tests PRIVATE
  EROS_REPO_ROOT="${PROJECT_SOURCE_DIR}"
  EROS_PYTHON="${Python3_EXECUTABLE}")
target_link_libraries(eros_llm_tests PRIVATE eros_llm eros_warnings Catch2::Catch2WithMain)
catch_discover_tests(eros_llm_tests)
