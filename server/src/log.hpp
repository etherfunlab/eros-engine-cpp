// SPDX-License-Identifier: MIT
#pragma once

// Logging as upstream's `tracing_subscriber::fmt::init()` sets it up (tracing-subscriber 0.3.23
// without `env-filter`): one line per event in the default format without ANSI colour, filtered by
// `RUST_LOG` read as a `Targets` filter.

#include "eros/store/options.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::log {

// tracing's `Level`; a filter's `LevelFilter` adds `Off` below them all.
enum class Level : std::uint8_t { Off, Error, Warn, Info, Debug, Trace };

// tracing-subscriber's `Targets`: directives `target=level`, `level` or `target`, each event
// enabled by the most specific directive whose target starts its target. Field filters
// (`target[{field}]=level`) parse, and match no event: events here carry their fields in the
// message.
class Targets {
public:
  // `Targets::from_str`: the comma-separated directives, or the Display of tracing-subscriber's
  // `ParseError` for the first one it refuses.
  static std::expected<Targets, std::string> parse(std::string_view text);

  // `Targets::new().with_default(level)`.
  static Targets with_default(Level level);

  [[nodiscard]] bool enabled(Level level, std::string_view target) const;

private:
  struct Directive {
    std::optional<std::string> target;
    std::vector<std::string> field_names;
    Level level = Level::Trace;
  };
  // Most specific first, as tracing-subscriber's `DirectiveSet` keeps them.
  std::vector<Directive> directives_;
};

// `tracing_subscriber::fmt::init()`: events go to `out` from now on, filtered by `RUST_LOG` as
// `env` gives it. Unset means `INFO` for every target. A value that does not parse is reported on
// `err` and then enables nothing; one that is not UTF-8 is reported and ignored.
void init(const store::EnvLookup& env, std::ostream& out, std::ostream& err);

// Whether `init`'s filter lets an event of `level` and `target` through.
bool enabled(Level level, std::string_view target);

// One event: `<RFC 3339 UTC time in microseconds> <level padded to five> <target>: <message>`. The
// message carries the event's fields after it, ` name=value`, as tracing writes them. Lines are
// written whole, one thread at a time.
void event(Level level, std::string_view target, std::string_view message);

inline void error(std::string_view target, std::string_view message) {
  event(Level::Error, target, message);
}
inline void warn(std::string_view target, std::string_view message) {
  event(Level::Warn, target, message);
}
inline void info(std::string_view target, std::string_view message) {
  event(Level::Info, target, message);
}
inline void debug(std::string_view target, std::string_view message) {
  event(Level::Debug, target, message);
}

// The target of the executable's own events, its module path.
inline constexpr std::string_view kTarget = "eros_engine_cpp";

} // namespace eros::server::log
