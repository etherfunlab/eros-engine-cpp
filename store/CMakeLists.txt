# SPDX-License-Identifier: MIT
find_package(OpenSSL REQUIRED)
find_package(ada CONFIG REQUIRED)
find_package(boost_asio CONFIG REQUIRED)
find_package(PostgreSQL REQUIRED)

# The migrations are carried from eros-engine and embedded into the library as byte arrays.
set(migrations_dir "${PROJECT_SOURCE_DIR}/carried/crates/eros-engine-store/migrations")
file(GLOB migration_files CONFIGURE_DEPENDS "${migrations_dir}/*.sql")
include(cmake/reversible_migrations.cmake)
eros_refuse_reversible_migrations(${migration_files})
set(embedded_migrations_cpp "${CMAKE_CURRENT_BINARY_DIR}/embedded_migrations.cpp")
add_custom_command(
  OUTPUT "${embedded_migrations_cpp}"
  COMMAND "${CMAKE_COMMAND}" "-DMIGRATIONS_DIR=${migrations_dir}" "-DOUTPUT=${embedded_migrations_cpp}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_migrations.cmake"
  DEPENDS ${migration_files} cmake/embed_migrations.cmake cmake/reversible_migrations.cmake
  VERBATIM)

add_library(eros_store STATIC
  src/connection.cpp
  src/crc32.cpp
  src/error.cpp
  src/lookup.cpp
  src/migrate.cpp
  src/migrations.cpp
  src/options.cpp
  src/pool.cpp
  src/query.cpp
  src/repo/activity.cpp
  src/repo/affinity.cpp
  src/repo/arc.cpp
  src/repo/character_insight.cpp
  src/repo/chat.cpp
  src/repo/chat_history.cpp
  src/repo/chat_marks.cpp
  src/repo/chat_proactive.cpp
  src/repo/chat_queue.cpp
  src/repo/chat_voice.cpp
  src/repo/decision.cpp
  src/repo/episode.cpp
  src/repo/erasure.cpp
  src/repo/error_handling.cpp
  src/repo/events.cpp
  src/repo/generation.cpp
  src/repo/group.cpp
  src/repo/human_fact.cpp
  src/repo/human_insight.cpp
  src/repo/image_events.cpp
  src/repo/insight.cpp
  src/repo/journal.cpp
  src/repo/lib.cpp
  src/repo/life_choices.cpp
  src/repo/memory.cpp
  src/repo/persona.cpp
  src/repo/profile_state.cpp
  src/repo/row_deletion.cpp
  src/repo/scan_event.cpp
  src/repo/scan_state.cpp
  src/repo/scene.cpp
  src/repo/scene_state.cpp
  src/repo/session_archive.cpp
  src/repo/video_events.cpp
  src/repo/user_insight.cpp
  src/repo/story.cpp
  src/repo/world.cpp
  src/repo/world_town.cpp
  src/types.cpp
  "${embedded_migrations_cpp}")
target_include_directories(eros_store PUBLIC include PRIVATE src)
target_link_libraries(eros_store
  PUBLIC
    eros_core
    Boost::asio
  PRIVATE
    ada::ada
    OpenSSL::Crypto
    PostgreSQL::PostgreSQL
    eros_warnings)

add_executable(eros_store_tests
  tests/connection_test.cpp
  tests/error_test.cpp
  tests/lookup_test.cpp
  tests/migrate_test.cpp
  tests/migrations_test.cpp
  tests/options_test.cpp
  tests/pool_test.cpp
  tests/query_test.cpp
  tests/repo_activity_test.cpp
  tests/repo_affinity_test.cpp
  tests/repo_arc_test.cpp
  tests/repo_character_insight_test.cpp
  tests/repo_chat_history_test.cpp
  tests/repo_chat_latest_test.cpp
  tests/repo_chat_marks_test.cpp
  tests/repo_chat_proactive_test.cpp
  tests/repo_chat_queue_test.cpp
  tests/repo_chat_test.cpp
  tests/repo_chat_voice_test.cpp
  tests/repo_decision_test.cpp
  tests/repo_episode_test.cpp
  tests/repo_erasure_test.cpp
  tests/repo_error_handling_test.cpp
  tests/repo_events_test.cpp
  tests/repo_generation_test.cpp
  tests/repo_group_test.cpp
  tests/repo_human_fact_test.cpp
  tests/repo_human_insight_test.cpp
  tests/repo_image_events_test.cpp
  tests/repo_insight_test.cpp
  tests/repo_journal_test.cpp
  tests/repo_lib_test.cpp
  tests/repo_life_choices_test.cpp
  tests/repo_memory_test.cpp
  tests/repo_persona_test.cpp
  tests/repo_profile_state_test.cpp
  tests/repo_row_deletion_test.cpp
  tests/repo_scan_state_test.cpp
  tests/repo_scene_state_test.cpp
  tests/repo_scene_test.cpp
  tests/repo_session_archive_test.cpp
  tests/repo_user_insight_test.cpp
  tests/repo_video_events_test.cpp)
  tests/repo_scan_event_test.cpp
  tests/repo_scan_state_test.cpp
  tests/repo_scene_state_test.cpp
  tests/repo_session_archive_test.cpp
  tests/repo_story_test.cpp
  tests/repo_world_test.cpp
  tests/repo_world_town_test.cpp)
target_include_directories(eros_store_tests PRIVATE src tests)
target_compile_definitions(eros_store_tests PRIVATE EROS_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(eros_store_tests PRIVATE eros_store eros_warnings PostgreSQL::PostgreSQL
  Catch2::Catch2WithMain)
catch_discover_tests(eros_store_tests)

# A pair of reversible migration files fails the embedding, naming the file.
set(reversible_dir "${CMAKE_CURRENT_BINARY_DIR}/reversible_migrations")
file(WRITE "${reversible_dir}/0091_example.up.sql" "SELECT 1;\n")
file(WRITE "${reversible_dir}/0091_example.down.sql" "SELECT 1;\n")
add_test(NAME embed_migrations_refuses_reversible
  COMMAND "${CMAKE_COMMAND}" "-DMIGRATIONS_DIR=${reversible_dir}"
    "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/reversible_migrations.cpp"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_migrations.cmake")
set_tests_properties(embed_migrations_refuses_reversible PROPERTIES
  PASS_REGULAR_EXPRESSION "migration 0091_example\\.down\\.sql: a reversible migration")

# A file without a `<version>_` prefix is no migration to sqlx or to the embedding, whatever its
# suffix, and is ignored.
set(unprefixed_dir "${CMAKE_CURRENT_BINARY_DIR}/unprefixed_migrations")
file(WRITE "${unprefixed_dir}/example.down.sql" "SELECT 1;\n")
file(WRITE "${unprefixed_dir}/example.up.sql" "SELECT 1;\n")
add_test(NAME embed_migrations_ignores_unprefixed_reversible
  COMMAND "${CMAKE_COMMAND}" "-DMIGRATIONS_DIR=${unprefixed_dir}"
    "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/unprefixed_migrations.cpp"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_migrations.cmake")
