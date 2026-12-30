# SPDX-License-Identifier: MIT
find_package(boost_asio CONFIG REQUIRED)
find_package(boost_beast CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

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
  src/app_state.cpp
  src/auth/jwt.cpp
  src/auth/middleware.cpp
  src/backfill.cpp
  src/byoc.cpp
  src/byok.cpp
  src/cli.cpp
  src/config/dotenv.cpp
  src/config/env.cpp
  src/cron.cpp
  src/dto.cpp
  src/error.cpp
  src/openapi.cpp
  src/panic.cpp
  src/personas.cpp
  src/pipeline/action_rules.cpp
  src/pipeline/activity.cpp
  src/pipeline/affinity_turn.cpp
  src/pipeline/burst.cpp
  src/pipeline/chat_queue.cpp
  src/pipeline/dreaming.cpp
  src/pipeline/dreaming/parse.cpp
  src/pipeline/dreaming/render.cpp
  src/pipeline/dreaming/scan.cpp
  src/pipeline/fact_groups.cpp
  src/pipeline/frames.cpp
  src/pipeline/group_director.cpp
  src/pipeline/handlers.cpp
  src/pipeline/image_compose.cpp
  src/pipeline/insights.cpp
  src/pipeline/inner_state.cpp
  src/pipeline/judge.cpp
  src/pipeline/input_filter.cpp
  src/pipeline/life_choice.cpp
  src/pipeline/output_filter.cpp
  src/pipeline/picture_prompt.cpp
  src/pipeline/picture_state.cpp
  src/pipeline/post_process.cpp
  src/pipeline/proactive.cpp
  src/pipeline/proactive_cue.cpp
  src/pipeline/product_answer.cpp
  src/pipeline/reaction.cpp
  src/pipeline/profile_rebuild.cpp
  src/pipeline/reasoning_call.cpp
  src/pipeline/relationship_line.cpp
  src/pipeline/reply_facts.cpp
  src/pipeline/reply_request.cpp
  src/pipeline/scene.cpp
  src/pipeline/signals.cpp
  src/pipeline/snapshot.cpp
  src/pipeline/speech.cpp
  src/pipeline/story.cpp
  src/pipeline/stream.cpp
  src/pipeline/transcript.cpp
  src/pipeline/turn.cpp
  src/pipeline/turn_plan.cpp
  src/pipeline/turn_rules.cpp
  src/pipeline/turn_tone.cpp
  src/pipeline/wardrobe.cpp
  src/pipeline/video.cpp
  src/pipeline/vision.cpp
  src/pipeline/voice.cpp
  src/pipeline/world.cpp
  src/pipeline/world_call.cpp
  src/pipeline/world_town.cpp
  src/prompt_log.cpp
  src/reaction.cpp
  src/routes/activities.cpp
  src/routes/byoc_routes.cpp
  src/routes/bff_affinity.cpp
  src/routes/bff_companion.cpp
  src/routes/companion.cpp
  src/routes/companion_async.cpp
  src/routes/companion_stream.cpp
  src/routes/companion_stream_send.cpp
  src/routes/genomes.cpp
  src/routes/group.cpp
  src/routes/health.cpp
  src/routes/persona.cpp
  src/routes/image_edit.cpp
  src/routes/insight.cpp
  src/routes/owned.cpp
  src/routes/persona_items.cpp
  src/routes/reaction.cpp
  src/routes/receipts.cpp
  src/routes/router.cpp
  src/routes/speech.cpp
  src/routes/session_effects.cpp
  src/routes/world_town.cpp
  src/routes/svc.cpp
  src/routes/user_rows.cpp
  src/routes/video_compose.cpp
  src/routes/views.cpp
  src/routes/voice.cpp
  src/task.cpp
  "${embedded_openapi_cpp}")
# llm's TOML bridge and its Rust number parsing are internal headers of llm.
target_include_directories(eros_server_cli
  PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/include"
  PRIVATE "${PROJECT_SOURCE_DIR}/llm/src")
target_link_libraries(eros_server_cli PUBLIC eros_store eros_llm eros_server_http eros_server_log
  eros_server_prompt PRIVATE eros_warnings OpenSSL::Crypto)

# The log, which the HTTP server writes to as well as the rest of the executable.
add_library(eros_server_log STATIC
  src/config/os_str.cpp
  src/log.cpp)
target_include_directories(eros_server_log PUBLIC src PRIVATE "${PROJECT_SOURCE_DIR}/llm/src")
target_link_libraries(eros_server_log PUBLIC eros_store PRIVATE eros_core eros_llm eros_warnings)

add_library(eros_server_http STATIC
  src/http/body.cpp
  src/http/extract.cpp
  src/http/head.cpp
  src/http/query.cpp
  src/http/rejection.cpp
  src/http/response.cpp
  src/http/router.cpp
  src/http/server.cpp
  src/http/sse.cpp)
target_include_directories(eros_server_http PUBLIC src PRIVATE "${PROJECT_SOURCE_DIR}/llm/src")
target_link_libraries(eros_server_http PUBLIC eros_core Boost::asio Boost::beast
  PRIVATE eros_server_log eros_warnings)

# The chat prompt and the pure helpers around it, a library of its own so tests link it.
add_library(eros_server_prompt STATIC
  src/prompt/action.cpp
  src/prompt/anniversary.cpp
  src/prompt/arc.cpp
  src/prompt/birthday.cpp
  src/prompt/clothing.cpp
  src/prompt/history_window.cpp
  src/prompt/holiday.cpp
  src/prompt/insight.cpp
  src/prompt/judge.cpp
  src/prompt/memory_hygiene.cpp
  src/prompt/prompt.cpp
  src/prompt/relationship_context.cpp
  src/prompt/repetition.cpp
  src/prompt/state.cpp
  src/prompt/tone.cpp)
target_include_directories(eros_server_prompt PUBLIC src)
target_link_libraries(eros_server_prompt PUBLIC eros_core eros_store
  PRIVATE eros_server_log eros_warnings)

add_executable(eros-engine-cpp src/main.cpp)
target_link_libraries(eros-engine-cpp PRIVATE eros_server_cli eros_server_http eros_warnings)

add_executable(eros_server_tests
  tests/action_rules_test.cpp
  tests/activity_test.cpp
  tests/async_test.cpp
  tests/auth_test.cpp
  tests/bff_affinity_test.cpp
  tests/backfill_test.cpp
  tests/byoc_routes_test.cpp
  tests/byoc_test.cpp
  tests/byoc_turn_test.cpp
  tests/byok_test.cpp
  tests/chat_queue_test.cpp
  tests/cli_test.cpp
  tests/companion_async_test.cpp
  tests/companion_test.cpp
  tests/cron_test.cpp
  tests/disconnect_test.cpp
  tests/dotenv_test.cpp
  tests/dreaming_parse_test.cpp
  tests/dreaming_test.cpp
  tests/env_test.cpp
  tests/fact_groups_test.cpp
  tests/frames_test.cpp
  tests/genomes_test.cpp
  tests/group_director_test.cpp
  tests/group_routes_test.cpp
  tests/health_test.cpp
  tests/history_test.cpp
  tests/holiday_test.cpp
  tests/body_test.cpp
  tests/http_test.cpp
  tests/image_compose_test.cpp
  tests/image_edit_test.cpp
  tests/inner_state_test.cpp
  tests/input_filter_test.cpp
  tests/insights_test.cpp
  tests/judge_test.cpp
  tests/judged_turn_test.cpp
  tests/insight_test.cpp
  tests/life_choice_test.cpp
  tests/log_test.cpp
  tests/output_filter_test.cpp
  tests/persona_test.cpp
  tests/persona_items_test.cpp
  tests/personas_test.cpp
  tests/picture_prompt_test.cpp
  tests/picture_state_test.cpp
  tests/post_process_test.cpp
  tests/proactive_cue_test.cpp
  tests/proactive_test.cpp
  tests/profile_rebuild_test.cpp
  tests/prompt_action_test.cpp
  tests/prompt_arc_test.cpp
  tests/prompt_clothing_test.cpp
  tests/prompt_insight_test.cpp
  tests/prompt_judge_test.cpp
  tests/prompt_state_test.cpp
  tests/prompt_test.cpp
  tests/prompt_tone_test.cpp
  tests/query_test.cpp
  tests/pipeline_reaction_test.cpp
  tests/reaction_routes_test.cpp
  tests/reaction_test.cpp
  tests/reasoning_call_test.cpp
  tests/relationship_line_test.cpp
  tests/rejection_test.cpp
  tests/repetition_test.cpp
  tests/reply_request_test.cpp
  tests/scene_test.cpp
  tests/snapshot_test.cpp
  tests/speech_test.cpp
  tests/session_effects_test.cpp
  tests/sse_test.cpp
  tests/story_test.cpp
  tests/stream_request_test.cpp
  tests/stream_test.cpp
  tests/town_routes_test.cpp
  tests/transcript_test.cpp
  tests/turn_test.cpp
  tests/svc_test.cpp
  tests/user_rows_test.cpp
  tests/video_test.cpp
  tests/vision_test.cpp
  tests/voice_test.cpp
  tests/wardrobe_test.cpp
  tests/world_test.cpp
  tests/world_town_test.cpp
  "${PROJECT_SOURCE_DIR}/llm/tests/support/fake_provider.cpp")
target_include_directories(eros_server_tests PRIVATE tests "${PROJECT_SOURCE_DIR}/store/tests"
  "${PROJECT_SOURCE_DIR}/llm/tests")
target_compile_definitions(eros_server_tests PRIVATE
  EROS_PYTHON="${Python3_EXECUTABLE}"
  EROS_ENGINE_CPP_EXE="$<TARGET_FILE:eros-engine-cpp>"
  EROS_REPO_ROOT="${PROJECT_SOURCE_DIR}")
add_dependencies(eros_server_tests eros-engine-cpp)
target_link_libraries(eros_server_tests PRIVATE eros_server_cli eros_server_http eros_server_prompt
  eros_warnings
  OpenSSL::Crypto Catch2::Catch2WithMain)
catch_discover_tests(eros_server_tests)

add_test(NAME version_line COMMAND eros-engine-cpp --version)
set_tests_properties(version_line PROPERTIES
  PASS_REGULAR_EXPRESSION "^eros-engine-cpp [0-9]+\\.[0-9]+\\.[0-9]+(-[0-9]+|-dev\\.[0-9]+)? \\(eros-engine v[0-9]+\\.[0-9]+\\.[0-9]+\\)\n$")
