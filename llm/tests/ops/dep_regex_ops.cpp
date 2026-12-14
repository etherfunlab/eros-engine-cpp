// SPDX-License-Identifier: MIT
// `dep.regex.*`: matching on RE2 against the `regex` crate. The shapes are described in
// `tools/llm-golden/src/ops/dep_regex.rs`.

#include "eros/llm/regex.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace eros::llm::testing {

namespace {

using core::Value;

Value match_json(const regex::Match& match) { return Value::array({match.start, match.end}); }

// The error of a compile as an op result: a refusal is the port's own answer, the other kinds are
// the `regex` crate's.
OpResult compile_failure(const regex::Error& failure) {
  return std::visit(
      [&failure](const auto& e) -> OpResult {
        using E = std::decay_t<decltype(e)>;
        if constexpr (std::is_same_v<E, regex::Error::Refused>) {
          return refused();
        } else if constexpr (std::is_same_v<E, regex::Error::Syntax>) {
          return error("Syntax", regex::to_string(failure));
        } else {
          return error("CompiledTooBig", regex::to_string(failure));
        }
      },
      failure.value);
}

const std::string& text(const Value& input, std::string_view name) {
  return input.at(name).get_ref<const std::string&>();
}

// Runs `use` on the regex of the case's pattern, compiled with the default limit.
template <class Use> OpResult with_regex(const Value& input, Use&& use) {
  const auto compiled = regex::Regex::compile(text(input, "pattern"));
  if (!compiled) {
    return compile_failure(compiled.error());
  }
  return ok(std::forward<Use>(use)(*compiled));
}

OpTable dep_regex_ops() {
  OpTable ops;
  ops["dep.regex.find"] = [](const Value& input, CaseContext&) {
    return with_regex(input, [&input](const regex::Regex& re) {
      const auto found = re.find(text(input, "haystack"));
      return found ? match_json(*found) : Value(nullptr);
    });
  };
  ops["dep.regex.find_iter"] = [](const Value& input, CaseContext&) {
    return with_regex(input, [&input](const regex::Regex& re) {
      Value matches = Value::array();
      for (const regex::Match& found : re.find_iter(text(input, "haystack"))) {
        matches.push_back(match_json(found));
      }
      return matches;
    });
  };
  ops["dep.regex.replace"] = [](const Value& input, CaseContext&) {
    return with_regex(input, [&input](const regex::Regex& re) {
      return Value(re.replace(text(input, "haystack"), text(input, "replacement")));
    });
  };
  ops["dep.regex.replace_all"] = [](const Value& input, CaseContext&) {
    return with_regex(input, [&input](const regex::Regex& re) {
      return Value(re.replace_all(text(input, "haystack"), text(input, "replacement")));
    });
  };
  ops["dep.regex.compile_with_limit"] = [](const Value& input, CaseContext&) {
    const auto compiled =
        regex::Regex::compile(text(input, "pattern"), input.at("size_limit").get<std::size_t>());
    if (!compiled) {
      return compile_failure(compiled.error());
    }
    return ok(std::string{compiled->as_str()});
  };
  return ops;
}

} // namespace

TEST_CASE("golden::dep_regex") { run_area("dep_regex", dep_regex_ops()); }

} // namespace eros::llm::testing
