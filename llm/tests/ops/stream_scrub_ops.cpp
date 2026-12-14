// SPDX-License-Identifier: MIT
// `stream_scrub.StreamScrubber::push`: a `StreamScrubber` fed deltas. The shapes are described in
// `tools/llm-golden/src/ops/stream_scrub.rs`.

#include "eros/core/text.hpp"
#include "eros/llm/output_regex.hpp"
#include "eros/llm/stream_scrub.hpp"

#include "support/case_rules.hpp"
#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::testing {

namespace {

using core::Value;

// Whether `text` can be cut in two at byte `cut`: not inside a UTF-8 sequence.
bool is_char_boundary(std::string_view text, std::size_t cut) {
  return cut == text.size() || (static_cast<unsigned char>(text[cut]) & 0xC0U) != 0x80U;
}

// The deltas of each split of the case.
std::vector<std::vector<std::string>> splits(const Value& input) {
  const Value& spec = input.at("splits");
  if (spec.is_array()) {
    return spec.get<std::vector<std::vector<std::string>>>();
  }
  const std::string_view text = input.at("text").get_ref<const std::string&>();
  std::vector<std::vector<std::string>> out;
  if (spec == "every_char") {
    for (std::size_t cut = 0; cut <= text.size(); ++cut) {
      if (is_char_boundary(text, cut)) {
        out.push_back({std::string{text.substr(0, cut)}, std::string{text.substr(cut)}});
      }
    }
  } else if (spec == "by_char") {
    std::vector<std::string>& chars = out.emplace_back();
    for (std::size_t pos = 0; pos < text.size();) {
      const std::size_t start = pos;
      core::next_char(text, pos);
      chars.emplace_back(text.substr(start, pos - start));
    }
  } else {
    throw std::logic_error("a case has unknown splits " + spec.dump());
  }
  return out;
}

OpTable stream_scrub_ops() {
  OpTable ops;
  ops["stream_scrub.StreamScrubber::push"] = [](const Value& input, CaseContext&) {
    std::vector<model_config::CompiledRegexRule> rules;
    for (const Value& rule : input.at("rules")) {
      auto compiled = compile_rule(rule);
      if (!compiled) {
        return refused();
      }
      rules.push_back(std::move(*compiled));
    }
    const auto& model = input.at("model").get_ref<const std::string&>();
    Value results = Value::array();
    for (const std::vector<std::string>& deltas : splits(input)) {
      stream_scrub::StreamScrubber scrubber{rules, model};
      Value pushes = Value::array();
      for (const std::string& delta : deltas) {
        pushes.push_back(scrubber.push(delta));
      }
      results.push_back(
          Value::object({{"pushes", std::move(pushes)}, {"finish", scrubber.finish()}}));
    }
    return ok(std::move(results));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::stream_scrub") { run_area("stream_scrub", stream_scrub_ops()); }

} // namespace eros::llm::testing
