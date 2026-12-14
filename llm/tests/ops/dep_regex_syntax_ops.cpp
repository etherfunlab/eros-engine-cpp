// SPDX-License-Identifier: MIT
// `dep.regex_syntax.parse`: the regular-expression subset parser against `regex_syntax::parse`.
// The shapes are described in `tools/llm-golden/src/ops/dep_regex_syntax.rs`.

#include "eros/llm/regex.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::testing {

namespace {

using core::Value;

constexpr std::size_t MAX_LISTED_RANGES = 8;

std::string_view look_name(regex::Look look) {
  switch (look) {
  case regex::Look::Start:
    return "Start";
  case regex::Look::End:
    return "End";
  case regex::Look::StartLF:
    return "StartLF";
  case regex::Look::EndLF:
    return "EndLF";
  }
  return "";
}

Value look_set_json(const regex::LookSet& set) {
  Value looks = Value::array();
  for (const regex::Look look :
       {regex::Look::Start, regex::Look::End, regex::Look::StartLF, regex::Look::EndLF}) {
    if (set.contains(look)) {
      looks.push_back(look_name(look));
    }
  }
  return looks;
}

Value range_json(const regex::ClassUnicodeRange& range) {
  return Value::array(
      {static_cast<std::uint32_t>(range.first), static_cast<std::uint32_t>(range.second)});
}

Value ranges_json(const regex::ClassUnicode& cls) {
  const auto ranges = cls.ranges();
  if (ranges.size() <= MAX_LISTED_RANGES) {
    Value listed = Value::array();
    for (const auto& range : ranges) {
      listed.push_back(range_json(range));
    }
    return listed;
  }
  std::uint64_t count = 0;
  for (const auto& range : ranges) {
    count += std::uint64_t{range.second - range.first} + 1;
  }
  return Value::object({
      {"len", ranges.size()},
      {"first", range_json(ranges.front())},
      {"last", range_json(ranges.back())},
      {"count", count},
  });
}

Value optional_json(const std::optional<std::size_t>& value) {
  return value ? Value(*value) : Value(nullptr);
}

Value hir_json(const regex::Hir& hir) {
  return std::visit(
      [](const auto& kind) -> Value {
        using K = std::decay_t<decltype(kind)>;
        if constexpr (std::is_same_v<K, regex::Hir::Empty>) {
          return "Empty";
        } else if constexpr (std::is_same_v<K, regex::Hir::Literal>) {
          return Value::object({{"Literal", kind._0}});
        } else if constexpr (std::is_same_v<K, regex::ClassUnicode>) {
          return Value::object({{"Class", ranges_json(kind)}});
        } else if constexpr (std::is_same_v<K, regex::Look>) {
          return Value::object({{"Look", look_name(kind)}});
        } else if constexpr (std::is_same_v<K, regex::Hir::Repetition>) {
          Value rep = Value::object({
              {"min", kind.min},
              {"max", kind.max ? Value(*kind.max) : Value()},
              {"greedy", kind.greedy},
              {"sub", hir_json(*kind.sub)},
          });
          return Value::object({{"Repetition", std::move(rep)}});
        } else if constexpr (std::is_same_v<K, regex::Hir::Capture>) {
          Value capture = Value::object({
              {"index", kind.index},
              {"name", kind.name ? Value(*kind.name) : Value()},
              {"sub", hir_json(*kind.sub)},
          });
          return Value::object({{"Capture", std::move(capture)}});
        } else {
          Value subs = Value::array();
          for (const regex::Hir& sub : kind._0) {
            subs.push_back(hir_json(sub));
          }
          constexpr bool is_concat = std::is_same_v<K, regex::Hir::Concat>;
          return Value::object({{is_concat ? "Concat" : "Alternation", std::move(subs)}});
        }
      },
      hir.kind());
}

OpTable dep_regex_syntax_ops() {
  OpTable ops;
  ops["dep.regex_syntax.parse"] = [](const Value& input, CaseContext&) {
    const auto hir = regex::parse(input.get_ref<const std::string&>());
    if (!hir) {
      if (std::holds_alternative<regex::Error::Refused>(hir.error().value)) {
        return refused();
      }
      return error("Syntax", regex::to_string(hir.error()));
    }
    const regex::Properties& props = hir->properties();
    return ok(Value::object({
        {"minimum_len", optional_json(props.minimum_len)},
        {"maximum_len", optional_json(props.maximum_len)},
        {"look_set", look_set_json(props.look_set)},
        {"look_set_prefix", look_set_json(props.look_set_prefix)},
        {"look_set_suffix", look_set_json(props.look_set_suffix)},
        {"explicit_captures_len", props.explicit_captures_len},
        {"hir", hir_json(*hir)},
    }));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::dep_regex_syntax") { run_area("dep_regex_syntax", dep_regex_syntax_ops()); }

} // namespace eros::llm::testing
