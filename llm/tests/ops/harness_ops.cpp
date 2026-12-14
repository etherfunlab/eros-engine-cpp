// SPDX-License-Identifier: MIT
// `harness.*`: the harness's own checks. They run no port code.

#include "support/fake_provider.hpp"
#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <boost/system/system_error.hpp>

#include <optional>
#include <string>
#include <utility>

namespace eros::llm::testing {

namespace {

OpTable harness_ops() {
  OpTable ops;
  ops["harness.echo"] = [](const core::Value& input, CaseContext&) { return ok(input); };
  // An error of kind `input.kind`; its text is `input.text`, or `input.text_prefix` followed by
  // `input.rest` (the free wording a golden holds only the beginning of), or none.
  ops["harness.error"] = [](const core::Value& input, CaseContext&) {
    std::optional<std::string> text;
    if (input.contains("text")) {
      text = input.at("text").get<std::string>();
    } else if (input.contains("text_prefix")) {
      text = input.at("text_prefix").get<std::string>() + input.at("rest").get<std::string>();
    }
    return error(input.at("kind").get<std::string>(), std::move(text));
  };
  // Posts `input.body` as JSON to `input.url`; returns the status and the body text.
  ops["harness.fake_chat"] = [](const core::Value& input, CaseContext&) {
    const std::string url = input.at("url").get<std::string>();
    try {
      const PostResult reply = post_json(url, input.at("body"));
      return ok(core::Value::object({{"status", reply.status}, {"body", reply.body}}));
    } catch (const boost::system::system_error&) {
      return error("Request", "error sending request for url (" + url + ")");
    }
  };
  return ops;
}

} // namespace

TEST_CASE("golden::harness") { run_area("harness", harness_ops()); }

} // namespace eros::llm::testing
