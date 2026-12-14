# SPDX-License-Identifier: MIT
find_package(boost_asio CONFIG REQUIRED)
find_package(boost_beast CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(re2 CONFIG REQUIRED)
find_package(ada CONFIG REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

add_library(eros_llm STATIC
  src/byok.cpp
  src/byte_bpe.cpp
  src/embedding.cpp
  src/error.cpp
  src/failure.cpp
  src/http_client.cpp
  src/http_error.cpp
  src/http_pool.cpp
  src/http_proxy.cpp
  src/http_request.cpp
  src/http_types.cpp
  src/http_uri.cpp
  src/model_config_boot.cpp
  src/model_config_load.cpp
  src/model_config_resolve.cpp
  src/model_config_tasks_a.cpp
  src/model_config_tasks_b.cpp
  src/model_config_types.cpp
  src/model_config_validate.cpp
  src/openrouter.cpp
  src/openrouter_errors.cpp
  src/openrouter_stream.cpp
  src/openrouter_types.cpp
  src/output_regex.cpp
  src/provider.cpp
  src/regex_hir.cpp
  src/regex_match.cpp
  src/regex_parse.cpp
  src/regex_size.cpp
  src/rust_format.cpp
  src/serde_json_reader.cpp
  src/serde_json_writer.cpp
  src/sse.cpp
  src/stream_clean.cpp
  src/stream_scrub.cpp
  src/toml_bridge.cpp
  src/toml_display.cpp
  src/url.cpp
  src/voyage.cpp)
target_include_directories(eros_llm PUBLIC include)
target_link_libraries(eros_llm
  PUBLIC
    eros_core
    Boost::asio
    Boost::beast
    OpenSSL::SSL
    OpenSSL::Crypto
    re2::re2
    ada::ada
  PRIVATE
    eros_warnings)

add_executable(eros_llm_tests
  tests/byok_test.cpp
  tests/deps_test.cpp
  tests/e2e_test.cpp
  tests/embedding_test.cpp
  tests/fake_provider_test.cpp
  tests/golden_json_test.cpp
  tests/golden_runner_test.cpp
  tests/http_client_test.cpp
  tests/http_proxy_test.cpp
  tests/http_types_test.cpp
  tests/model_config_test.cpp
  tests/openrouter_errors_test.cpp
  tests/openrouter_execute_test.cpp
  tests/openrouter_stream_test.cpp
  tests/provider_test.cpp
  tests/regex_match_test.cpp
  tests/regex_parse_test.cpp
  tests/regex_size_test.cpp
  tests/rust_format_test.cpp
  tests/serde_json_reader_test.cpp
  tests/sse_test.cpp
  tests/stream_clean_test.cpp
  tests/stream_scrub_test.cpp
  tests/toml_bridge_test.cpp
  tests/ops/byok_analysis_ops.cpp
  tests/ops/byok_compile_ops.cpp
  tests/ops/byok_ops.cpp
  tests/ops/byte_bpe_ops.cpp
  tests/ops/dep_http_ops.cpp
  tests/ops/dep_reqwest_ops.cpp
  tests/ops/dep_regex_ops.cpp
  tests/ops/dep_regex_syntax_ops.cpp
  tests/ops/dep_serde_json_ops.cpp
  tests/ops/dep_sse_ops.cpp
  tests/ops/dep_toml_ops.cpp
  tests/ops/dep_url_ops.cpp
  tests/ops/embedding_ops.cpp
  tests/ops/error_ops.cpp
  tests/ops/failure_ops.cpp
  tests/ops/harness_ops.cpp
  tests/ops/model_config_boot_ops.cpp
  tests/ops/model_config_load_ops.cpp
  tests/ops/model_config_output_regex_ops.cpp
  tests/ops/model_config_resolve_ops.cpp
  tests/ops/model_config_tasks_a_ops.cpp
  tests/ops/model_config_tasks_b_ops.cpp
  tests/ops/model_config_types_ops.cpp
  tests/ops/model_config_validate_ops.cpp
  tests/ops/openrouter_errors_ops.cpp
  tests/ops/openrouter_execute_ops.cpp
  tests/ops/openrouter_stream_ops.cpp
  tests/ops/openrouter_text_ops.cpp
  tests/ops/provider_ops.cpp
  tests/ops/stream_clean_ops.cpp
  tests/ops/stream_scrub_ops.cpp
  tests/ops/stream_scrub_classify_ops.cpp
  tests/ops/voyage_ops.cpp
  tests/support/embedding_case.cpp
  tests/support/fake_provider.cpp
  tests/support/golden_json.cpp
  tests/support/golden_model_config.cpp
  tests/support/golden_runner.cpp
  tests/support/llm_error_recipe.cpp
  tests/support/openrouter_case.cpp
  tests/support/reqwest_case.cpp)
# The tests of a module that call its private items include `src/<m>_internal.hpp`; the test
# support code is included as `support/<name>.hpp`.
target_include_directories(eros_llm_tests PRIVATE src tests)
target_compile_definitions(eros_llm_tests PRIVATE
  EROS_REPO_ROOT="${PROJECT_SOURCE_DIR}"
  EROS_PYTHON="${Python3_EXECUTABLE}")
target_link_libraries(eros_llm_tests PRIVATE eros_llm eros_warnings Catch2::Catch2WithMain)
# Test tags become ctest labels: `golden::openrouter_stream_slow` is labelled `slow`, which local
# runs leave out with `ctest -LE slow`.
catch_discover_tests(eros_llm_tests ADD_TAGS_AS_LABELS)
