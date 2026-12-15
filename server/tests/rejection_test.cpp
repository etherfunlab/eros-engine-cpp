// SPDX-License-Identifier: MIT
// axum's rejections against the `read.typed` and `uuid.parse` goldens of `tools/json-golden`. A
// golden's error is taken apart into what the reader hands the rejection: the serde_json error
// (its Display as the message) and serde_path_to_error's path, the text before it.

#include "http/rejection.hpp"

#include "eros/core/json_error.hpp"
#include "eros/core/uuid.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::http {

namespace {

using Line = nlohmann::json;
using core::json::Category;
using core::json::DecodeError;

std::vector<Line> golden(std::string_view area) {
  const auto path = std::filesystem::path{EROS_REPO_ROOT} / "core" / "tests" / "goldens" / "json" /
                    (std::string{area} + ".jsonl");
  std::ifstream in(path);
  REQUIRE(in.good());
  std::vector<Line> lines;
  std::string text;
  while (std::getline(in, text)) {
    lines.push_back(Line::parse(text));
  }
  return lines;
}

const Line& golden_case(const std::vector<Line>& lines, std::string_view id) {
  for (const Line& line : lines) {
    if (line.contains("id") && line["id"].get<std::string>() == id) {
      return line;
    }
  }
  FAIL("no golden case " << id);
  return lines.front();
}

Category category(const std::string& name) {
  if (name == "syntax") {
    return Category::Syntax;
  }
  return name == "eof" ? Category::Eof : Category::Data;
}

// The rejection of a `read.typed` error, from the error and path its result line holds.
Rejection rejection_of(const Line& line) {
  const Line& err = line["result"]["err"];
  const auto display = err["display"].get<std::string>();
  const auto inner = err["inner"].get<std::string>();
  const std::string path =
      display == inner ? "" : display.substr(0, display.size() - inner.size() - 2);
  return json_rejection(DecodeError{.message = inner, .category = category(err["category"])}, path);
}

Rejection expected(const Line& line) {
  return Rejection{
      .status = line["status"].get<unsigned>(),
      .body = line["body"].get<std::string>(),
  };
}

// Every `read.typed` error whose category is one of `categories`.
std::size_t check_errors(std::initializer_list<std::string_view> categories) {
  std::size_t checked = 0;
  for (const Line& line : golden("read.typed")) {
    if (line["result"].is_null() || !line["result"].contains("err")) {
      continue;
    }
    const auto name = line["result"]["err"]["category"].get<std::string>();
    if (std::ranges::find(categories, name) == categories.end()) {
      continue;
    }
    INFO(line["id"].get<std::string>());
    CHECK(rejection_of(line) == expected(line));
    ++checked;
  }
  return checked;
}

} // namespace

TEST_CASE("rejection::syntax_error_is_400_plain_text") {
  CHECK(check_errors({"syntax", "eof"}) > 30);
  const auto lines = golden("read.typed");
  CHECK(rejection_of(golden_case(lines, "outer.inner_trailing_comma")) ==
        Rejection{.status = 400,
                  .body = "Failed to parse the request body as JSON: inner.?: trailing comma at "
                          "line 1 column 17"});
}

TEST_CASE("rejection::data_error_is_422_with_path") {
  CHECK(check_errors({"data"}) > 30);
  const auto lines = golden("read.typed");
  CHECK(rejection_of(golden_case(lines, "outer.items_element_wrong")) ==
        Rejection{.status = 422,
                  .body = "Failed to deserialize the JSON body into the target type: items[1].x: "
                          "invalid type: boolean `true`, expected u32 at line 1 column 43"});
}

TEST_CASE("rejection::missing_content_type_is_415") {
  const auto lines = golden("read.typed");
  CHECK(missing_json_content_type() == expected(golden_case(lines, "content_type.missing")));
  CHECK(missing_json_content_type() == expected(golden_case(lines, "content_type.text_plain")));
}

TEST_CASE("rejection::bad_uuid_path_is_400") {
  std::size_t checked = 0;
  for (const Line& line : golden("uuid.parse")) {
    if (!line.contains("err") || line["status"].is_null()) {
      continue;
    }
    const auto input = line["input"].get<std::string>();
    INFO(input);
    const auto parsed = core::Uuid::parse_str(input);
    REQUIRE(!parsed.has_value());
    CHECK(path_uuid_rejection("session_id", input, parsed.error()) == expected(line));
    ++checked;
  }
  CHECK(checked > 20);
}

TEST_CASE("rejection::over_2_mib_is_413") {
  const auto lines = golden("read.typed");
  CHECK(payload_too_large() == expected(golden_case(lines, "limit.over_2_mib")));
}

// `FailedToBufferBody::UnknownBodyError` over hyper's `Kind::Body` error, whose Display is its
// description alone.
TEST_CASE("rejection::unreadable_body_is_400") {
  CHECK(body_read_failed() ==
        Rejection{
            .status = 400,
            .body = "Failed to buffer the request body: error reading a body from connection",
        });
}

} // namespace eros::server::http
