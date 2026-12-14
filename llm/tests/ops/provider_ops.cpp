// SPDX-License-Identifier: MIT
// `provider.*`: model slug parsing.

#include "eros/llm/provider.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>
#include <string_view>

namespace eros::llm::testing {

namespace {

// The variant name of a `SlugError`, as the golden holds it.
std::string_view slug_error_kind(const provider::SlugError& e) {
  static constexpr std::array<std::string_view, 3> KINDS{
      "MultipleAt",
      "EmptyModelId",
      "EmptyProvider",
  };
  return KINDS.at(e.value.index());
}

OpTable provider_ops() {
  OpTable ops;
  // `[id, provider]`, `null` for no provider, or the `SlugError`.
  ops["provider.split_model_slug"] = [](const core::Value& input, CaseContext&) {
    const auto split = provider::split_model_slug(input.get_ref<const std::string&>());
    if (!split) {
      return error(std::string{slug_error_kind(split.error())}, provider::to_string(split.error()));
    }
    const auto& [id, name] = *split;
    core::Value provider_name = nullptr;
    if (name) {
      provider_name = std::string{*name};
    }
    return ok(core::Value::array({id, provider_name}));
  };
  ops["provider.escape_model_id"] = [](const core::Value& input, CaseContext&) {
    return ok(provider::escape_model_id(input.get_ref<const std::string&>()));
  };
  ops["provider.bare_model_id"] = [](const core::Value& input, CaseContext&) {
    return ok(provider::bare_model_id(input.get_ref<const std::string&>()));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::provider") { run_area("provider", provider_ops()); }

} // namespace eros::llm::testing
