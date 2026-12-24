// SPDX-License-Identifier: MIT
// The persona files `seed-personas` reads, and toml 0.8.23's text for the ones it refuses. The
// expected texts are what `toml::from_str::<PersonaFile>` prints for the same input.

#include "personas.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace {

using eros::server::personas::parse_persona;

std::string refusal(std::string_view text) {
  const auto parsed = parse_persona(text);
  REQUIRE_FALSE(parsed.has_value());
  return parsed.error();
}

} // namespace

TEST_CASE("personas::reads_the_fields_and_ignores_the_rest") {
  const auto genome = parse_persona("name = \"Aria\"\nsystem_prompt = \"p\"\nother = 1\n"
                                    "[art_metadata]\nage = 27\nseen = nan\n");
  REQUIRE(genome.has_value());
  CHECK(genome->name == "Aria");
  CHECK(genome->system_prompt == "p");
  CHECK_FALSE(genome->tip_personality.has_value());
  CHECK(genome->art_metadata == eros::core::Value{{"age", 27}, {"seen", nullptr}});
  CHECK(parse_persona("name = \"A\"\nsystem_prompt = \"p\"\n")->art_metadata.is_null());
}

// A missing field is framed at the whole document: its first line, highlighted to its end.
TEST_CASE("personas::missing_field_frames_the_document") {
  CHECK(refusal("name = \"Nameless\"\n") == "TOML parse error at line 1, column 1\n"
                                            "  |\n"
                                            "1 | name = \"Nameless\"\n"
                                            "  | ^^^^^^^^^^^^^^^^^\n"
                                            "missing field `system_prompt`\n");
  CHECK(refusal("\n# comment\n\nname = \"A\"\ntip_personality = \"t\"") ==
        "TOML parse error at line 1, column 1\n"
        "  |\n"
        "1 | \n"
        "  | ^\n"
        "missing field `system_prompt`\n");
  CHECK(refusal("system_prompt = \"p\"\n[[art_metadata]]\nx = 1") ==
        "TOML parse error at line 1, column 1\n"
        "  |\n"
        "1 | system_prompt = \"p\"\n"
        "  | ^^^^^^^^^^^^^^^^^^^\n"
        "missing field `name`\n");
  CHECK(refusal("") == "TOML parse error at line 1, column 1\n"
                       "  |\n"
                       "1 | \n"
                       "  | ^\n"
                       "missing field `name`\n");
}

// A field of the wrong type is framed at its value.
TEST_CASE("personas::wrong_type_frames_the_value") {
  CHECK(refusal("name = 5") == "TOML parse error at line 1, column 8\n"
                               "  |\n"
                               "1 | name = 5\n"
                               "  |        ^\n"
                               "invalid type: integer `5`, expected a string\n");
  CHECK(refusal("name = \"日本語\"\nsystem_prompt = 12") ==
        "TOML parse error at line 2, column 17\n"
        "  |\n"
        "2 | system_prompt = 12\n"
        "  |                 ^^\n"
        "invalid type: integer `12`, expected a string\n");
  CHECK(refusal("name = \"é\"\nsystem_prompt = 1.5") ==
        "TOML parse error at line 2, column 17\n"
        "  |\n"
        "2 | system_prompt = 1.5\n"
        "  |                 ^^^\n"
        "invalid type: floating point `1.5`, expected a string\n");
  CHECK(refusal("name = \"A\"\t\nsystem_prompt = \"\"\"x\"\"\"\ntip_personality = nan") ==
        "TOML parse error at line 3, column 19\n"
        "  |\n"
        "3 | tip_personality = nan\n"
        "  |                   ^^^\n"
        "invalid type: floating point `NaN`, expected a string\n");
  CHECK(refusal("name = \"A\"\nsystem_prompt = 1979-05-27T07:32:00Z") ==
        "TOML parse error at line 2, column 17\n"
        "  |\n"
        "2 | system_prompt = 1979-05-27T07:32:00Z\n"
        "  |                 ^^^^^^^^^^^^^^^^^^^^\n"
        "invalid type: map, expected a string\n");
  CHECK(refusal("\xEF\xBB\xBFname = 1") == "TOML parse error at line 1, column 9\n"
                                           "  |\n"
                                           "1 | \xEF\xBB\xBFname = 1\n"
                                           "  |         ^\n"
                                           "invalid type: integer `1`, expected a string\n");
}

// A table is framed at the header that defines it, or the key that made it; an array of tables at
// its first header.
TEST_CASE("personas::nested_tables_frame_their_header_or_key") {
  CHECK(refusal("name = \"A\"\nsystem_prompt = \"p\"\n[art_metadata]\nx = 1\n[tip_personality]\n"
                "y = 2") == "TOML parse error at line 5, column 1\n"
                            "  |\n"
                            "5 | [tip_personality]\n"
                            "  | ^^^^^^^^^^^^^^^^^\n"
                            "invalid type: map, expected a string\n");
  CHECK(refusal("name = \"A\"\n[system_prompt.inner]\na = 1") ==
        "TOML parse error at line 2, column 2\n"
        "  |\n"
        "2 | [system_prompt.inner]\n"
        "  |  ^^^^^^^^^^^^^\n"
        "invalid type: map, expected a string\n");
  CHECK(refusal("name = \"A\"\n[system_prompt.a]\nx = 1\n[system_prompt]\ny = 1") ==
        "TOML parse error at line 4, column 1\n"
        "  |\n"
        "4 | [system_prompt]\n"
        "  | ^^^^^^^^^^^^^^^\n"
        "invalid type: map, expected a string\n");
  CHECK(refusal("name = \"A\"\nsystem_prompt.a.b = 1") == "TOML parse error at line 2, column 1\n"
                                                          "  |\n"
                                                          "2 | system_prompt.a.b = 1\n"
                                                          "  | ^^^^^^^^^^^^^\n"
                                                          "invalid type: map, expected a string\n");
  CHECK(refusal("name = \"A\"\n[[system_prompt]]\na = 1\n[[system_prompt]]\na = 2") ==
        "TOML parse error at line 2, column 1\n"
        "  |\n"
        "2 | [[system_prompt]]\n"
        "  | ^^^^^^^^^^^^^^^^^\n"
        "invalid type: sequence, expected a string\n");
}

// A value over several lines is framed on its first, highlighted to the end of that line.
TEST_CASE("personas::multi_line_values_frame_their_first_line") {
  CHECK(refusal("name = \"A\"\nsystem_prompt = [\n  1,\n  2,\n]") ==
        "TOML parse error at line 2, column 17\n"
        "  |\n"
        "2 | system_prompt = [\n"
        "  |                 ^\n"
        "invalid type: sequence, expected a string\n");
  CHECK(refusal("name = \"A\"\nsystem_prompt = { a = [\n1 ] }") ==
        "TOML parse error at line 2, column 17\n"
        "  |\n"
        "2 | system_prompt = { a = [\n"
        "  |                 ^^^^^^^\n"
        "invalid type: map, expected a string\n");
  CHECK(refusal("name = \"A\"\nsystem_prompt = \"\"\"\nline one\nline two\n\"\"\"\n"
                "tip_personality = 7") == "TOML parse error at line 6, column 19\n"
                                          "  |\n"
                                          "6 | tip_personality = 7\n"
                                          "  |                   ^\n"
                                          "invalid type: integer `7`, expected a string\n");
}

// Past line 9 the gutter widens with the line number.
TEST_CASE("personas::gutter_follows_the_line_number") {
  CHECK(refusal("a1 = 1\na2 = 1\na3 = 1\na4 = 1\na5 = 1\na6 = 1\na7 = 1\na8 = 1\na9 = 1\n"
                "name = true") == "TOML parse error at line 10, column 8\n"
                                  "   |\n"
                                  "10 | name = true\n"
                                  "   |        ^^^^\n"
                                  "invalid type: boolean `true`, expected a string\n");
}

// A syntax error is framed where the parser stopped, with one caret. The message under the frame
// is the TOML bridge's own wording (toml 0.8.23 writes `invalid string` and `expected `"`, `'``).
TEST_CASE("personas::syntax_error_frames_where_parsing_stopped") {
  CHECK(refusal("name = = \"x\"")
            .starts_with("TOML parse error at line 1, column 8\n"
                         "  |\n"
                         "1 | name = = \"x\"\n"
                         "  |        ^\n"));
  CHECK(refusal("name = \"A\"\nsystem_prompt = \"\"\"\nmulti\n\"\"\" \nx = = 1")
            .starts_with("TOML parse error at line 5, column 5\n"
                         "  |\n"
                         "5 | x = = 1\n"
                         "  |     ^\n"));
}
