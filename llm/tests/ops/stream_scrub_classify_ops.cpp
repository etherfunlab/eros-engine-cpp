// SPDX-License-Identifier: MIT
// `stream_scrub.classify`: the streaming strategy of a rule's pattern. The shapes are described in
// `tools/llm-golden/src/ops/stream_scrub_classify.rs`.

#include "eros/core/text.hpp"
#include "eros/llm/regex.hpp"
#include "eros/llm/stream_scrub.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace eros::llm::testing {

namespace {

using core::Value;

std::string char_text(char32_t c) {
  std::string text;
  core::push_char(text, c);
  return text;
}

OpTable stream_scrub_classify_ops() {
  OpTable ops;
  ops["stream_scrub.classify"] = [](const Value& input, CaseContext&) {
    const auto& pattern = input.get_ref<const std::string&>();
    // A refused pattern is `Opaque`, as an invalid one is; the case answers `refused` there.
    const auto parsed = regex::parse(pattern);
    if (!parsed && std::holds_alternative<regex::Error::Refused>(parsed.error().value)) {
      return refused();
    }
    return ok(std::visit(
        [](const auto& shape) -> Value {
          using S = std::decay_t<decltype(shape)>;
          if constexpr (std::is_same_v<S, stream_scrub::RuleShape::Head>) {
            return "Head";
          } else if constexpr (std::is_same_v<S, stream_scrub::RuleShape::Span>) {
            Value span = Value::object({
                {"open", char_text(shape.open)},
                {"close", char_text(shape.close)},
            });
            return Value::object({{"Span", std::move(span)}});
          } else {
            return "Opaque";
          }
        },
        stream_scrub::classify(pattern).value));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::stream_scrub_classify") {
  run_area("stream_scrub_classify", stream_scrub_classify_ops());
}

} // namespace eros::llm::testing
