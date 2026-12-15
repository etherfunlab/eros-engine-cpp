// SPDX-License-Identifier: MIT
// tracing-subscriber 0.3.23's `Targets` filter (`filter/targets.rs`, `filter/directive.rs`) and the
// line its default format writes.
#include "log.hpp"

#include "eros/store/options.hpp"

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace {

using eros::server::log::Level;
using eros::server::log::Targets;

eros::store::EnvLookup variables(std::map<std::string, std::string, std::less<>> values) {
  return [values = std::move(values)](std::string_view name) -> std::optional<std::string> {
    const auto found = values.find(name);
    if (found == values.end()) {
      return std::nullopt;
    }
    return found->second;
  };
}

constexpr std::string_view kLevelError = "error parsing level filter: expected one of \"off\", "
                                         "\"error\", \"warn\", \"info\", \"debug\", \"trace\", or "
                                         "a number 0-5";

} // namespace

TEST_CASE("log::targets_bare_level_sets_the_default") {
  const auto info = Targets::parse("info").value();
  CHECK(info.enabled(Level::Info, "anything"));
  CHECK(info.enabled(Level::Error, "anything"));
  CHECK_FALSE(info.enabled(Level::Debug, "anything"));
  // Level names in any case, and the numbers 0 to 5.
  CHECK(Targets::parse("WARN").value().enabled(Level::Warn, "x"));
  CHECK_FALSE(Targets::parse("WARN").value().enabled(Level::Info, "x"));
  CHECK(Targets::parse("5").value().enabled(Level::Trace, "x"));
  CHECK_FALSE(Targets::parse("0").value().enabled(Level::Error, "x"));
  CHECK_FALSE(Targets::parse("off").value().enabled(Level::Error, "x"));
  // An empty level is `ERROR`, so an empty `RUST_LOG` lets errors through.
  CHECK(Targets::parse("").value().enabled(Level::Error, "x"));
  CHECK_FALSE(Targets::parse("").value().enabled(Level::Warn, "x"));
}

TEST_CASE("log::targets_most_specific_directive_wins") {
  const auto targets =
      Targets::parse("info,eros_engine_store=warn,eros_engine_store::migrate=trace").value();
  CHECK(targets.enabled(Level::Info, "eros_engine_cpp"));
  CHECK_FALSE(targets.enabled(Level::Info, "eros_engine_store::pool"));
  CHECK(targets.enabled(Level::Trace, "eros_engine_store::migrate"));
  // A target matches by prefix, not by path segment.
  CHECK_FALSE(targets.enabled(Level::Info, "eros_engine_store_extra"));
}

TEST_CASE("log::targets_without_a_default_enable_only_their_targets") {
  // A bare target is `TRACE` for that target.
  const auto targets = Targets::parse("eros_engine_cpp").value();
  CHECK(targets.enabled(Level::Trace, "eros_engine_cpp"));
  CHECK_FALSE(targets.enabled(Level::Error, "other"));
  // A directive with fields matches no event here.
  const auto fields = Targets::parse("eros_engine_cpp[{name}]=info").value();
  CHECK_FALSE(fields.enabled(Level::Info, "eros_engine_cpp"));
  // An unknown level after `=` is an error; a bare word that is no level is a target.
  CHECK(Targets::parse("eros_engine_cpp=verbose").error() == kLevelError);
}

TEST_CASE("log::targets_parse_errors_are_tracing_subscribers") {
  CHECK(Targets::parse("a=info=x").error() ==
        "invalid filter directive: too many '=' in filter directive, expected 0 or 1");
  CHECK(Targets::parse("a[{x}][{y}]=info").error() ==
        "invalid filter directive: too many '[{' in filter directive, expected 0 or 1");
  CHECK(Targets::parse("a[{x]=info").error() ==
        "invalid filter directive: expected fields list to end with '}]'");
  // An empty level after `=` is `ERROR`.
  const auto empty_level = Targets::parse("info,a=").value();
  CHECK(empty_level.enabled(Level::Error, "a"));
  CHECK_FALSE(empty_level.enabled(Level::Warn, "a"));
  CHECK(empty_level.enabled(Level::Info, "b"));
}

TEST_CASE("log::init_reports_an_unparsable_rust_log_and_enables_nothing") {
  std::ostringstream out;
  std::ostringstream err;
  eros::server::log::init(variables({{"RUST_LOG", "a=b=c"}}), out, err);
  CHECK(err.str() == "Ignoring `RUST_LOG=\"a=b=c\"`: invalid filter directive: too many '=' in "
                     "filter directive, expected 0 or 1\n");
  eros::server::log::error("eros_engine_cpp", "dropped");
  CHECK(out.str().empty());
}

TEST_CASE("log::init_ignores_a_rust_log_that_is_not_utf8") {
  std::ostringstream out;
  std::ostringstream err;
  // `\xff` then `bug`: a hex escape would run on into the letters.
  const std::string not_utf8 = std::string{"de\xff"} + "bug";
  eros::server::log::init(variables({{"RUST_LOG", not_utf8}}), out, err);
  CHECK(err.str() ==
        "Ignoring `RUST_LOG`: environment variable was not valid unicode: \"de\\xFFbug\"\n");
  CHECK(eros::server::log::enabled(Level::Info, "x"));
  CHECK_FALSE(eros::server::log::enabled(Level::Debug, "x"));
}

TEST_CASE("log::init_without_rust_log_writes_info_lines") {
  std::ostringstream out;
  std::ostringstream err;
  eros::server::log::init(variables({}), out, err);
  eros::server::log::info("eros_engine_cpp", "persona inserted name=Aria");
  eros::server::log::warn("eros_engine_store::migrate", "careful");
  eros::server::log::error("t", "bad");
  eros::server::log::event(Level::Debug, "t", "hidden");
  CHECK(err.str().empty());
  const std::regex lines(R"(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{6}Z  INFO eros_engine_cpp: )"
                         R"(persona inserted name=Aria\n)"
                         R"(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{6}Z  WARN eros_engine_store::)"
                         R"(migrate: careful\n)"
                         R"(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{6}Z ERROR t: bad\n)");
  CHECK(std::regex_match(out.str(), lines));
}
