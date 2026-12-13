// SPDX-License-Identifier: MIT
#include "eros/llm/provider.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <utility>

using eros::llm::provider::SlugError;
using eros::llm::provider::split_model_slug;

namespace {

// Whether `split_model_slug(std::forward<S>(s))` compiles: the provider name is a view into the
// slug, so a temporary string must not.
template <class S>
concept Splittable = requires(S&& s) { split_model_slug(std::forward<S>(s)); };

static_assert(Splittable<std::string&>);
static_assert(Splittable<const std::string&>);
static_assert(Splittable<std::string_view>);
static_assert(Splittable<decltype("abc")>);
static_assert(!Splittable<std::string>);
static_assert(!Splittable<const std::string>);

} // namespace

TEST_CASE("provider::split_model_slug gives the provider name as a view into the slug") {
  const std::string slug = "weird\\@vendor/m@venice";
  const auto split = split_model_slug(slug);
  REQUIRE(split.has_value());
  REQUIRE(split->first == "weird@vendor/m");
  REQUIRE(split->second.has_value());
  const std::string_view name = split->second.value_or("");
  REQUIRE(name == "venice");
  REQUIRE(name.data() == slug.data() + slug.size() - name.size());
}

TEST_CASE("provider::SlugError compares by variant and slug") {
  const auto error = [](std::string_view slug) { return split_model_slug(slug).error(); };
  REQUIRE(error("a@b@c") == SlugError{SlugError::MultipleAt{"a@b@c"}});
  REQUIRE(error("@c") == SlugError{SlugError::EmptyModelId{"@c"}});
  REQUIRE(error("a@") == SlugError{SlugError::EmptyProvider{"a@"}});
  REQUIRE(!(error("a@b@c") == SlugError{SlugError::MultipleAt{"a@b@d"}}));
  REQUIRE(!(error("a@b@c") == SlugError{SlugError::EmptyModelId{"a@b@c"}}));
}
