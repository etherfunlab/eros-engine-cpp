// SPDX-License-Identifier: MIT
// axum's `Query` extractor against the `query` goldens of `tools/json-golden`.

#include "http/query.hpp"
#include "http/router.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"

#include <boost/beast/http/message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>

namespace eros::server::http {

namespace {

using Line = nlohmann::json;

// The generator's probe.
struct Probe {
  std::optional<std::string> cursor;
  std::optional<std::int64_t> limit;
  std::optional<std::uint64_t> wait;
  std::optional<core::Uuid> after;
  std::optional<core::Timestamp> before;
};

Line line_of(const Probe& probe) {
  Line line = {{"cursor", nullptr},
               {"limit", nullptr},
               {"wait", nullptr},
               {"after", nullptr},
               {"before", nullptr}};
  if (probe.cursor) {
    line["cursor"] = *probe.cursor;
  }
  if (probe.limit) {
    line["limit"] = *probe.limit;
  }
  if (probe.wait) {
    line["wait"] = *probe.wait;
  }
  if (probe.after) {
    line["after"] = probe.after->to_string();
  }
  if (probe.before) {
    line["before"] = core::format_rfc3339(*probe.before);
  }
  return line;
}

} // namespace

TEST_CASE("query::reads what axum reads") {
  std::ifstream in(std::filesystem::path{EROS_REPO_ROOT} / "core/tests/goldens/json/query.jsonl");
  REQUIRE(in.good());
  std::size_t cases = 0;
  for (std::string text; std::getline(in, text); ++cases) {
    const Line line = Line::parse(text);
    const auto target = line["target"].get<std::string>();
    INFO(target);
    boost::beast::http::request_header<> head;
    head.target(target);
    const Request request{
        .head = std::move(head),
        .params = {},
        .read_body = {},
        .user = std::nullopt,
    };
    const auto read =
        read_query(request, query_field("cursor", &Probe::cursor),
                   query_field("limit", &Probe::limit), query_field("wait", &Probe::wait),
                   query_field("after", &Probe::after), query_field("before", &Probe::before));
    if (line.contains("ok")) {
      REQUIRE(read);
      CHECK(line_of(*read) == line["ok"]);
    } else {
      REQUIRE(!read.has_value());
      CHECK(read.error().status == line["err"]["status"].get<unsigned>());
      CHECK(read.error().body == line["err"]["body"].get<std::string>());
    }
  }
  CHECK(cases > 100);
}

} // namespace eros::server::http
