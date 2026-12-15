// SPDX-License-Identifier: MIT
#include "log.hpp"

#include "config/os_str.hpp"
#include "rust_parse.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/text.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::log {

namespace {

// `str::split(sep)`: every piece, the empty ones included.
std::vector<std::string_view> split(std::string_view text, std::string_view separator) {
  std::vector<std::string_view> pieces;
  std::size_t start = 0;
  for (std::size_t at = text.find(separator); at != std::string_view::npos;
       start = at + separator.size(), at = text.find(separator, start)) {
    pieces.push_back(text.substr(start, at - start));
  }
  pieces.push_back(text.substr(start));
  return pieces;
}

bool equals_ignoring_ascii_case(std::string_view a, std::string_view b) {
  return std::ranges::equal(a, b, [](char x, char y) {
    const auto lower = [](char c) {
      return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
    };
    return lower(x) == lower(y);
  });
}

// `LevelFilter::from_str`: a number 0 to 5, or a name in any case; empty is `ERROR`.
std::optional<Level> parse_level(std::string_view text) {
  if (const auto number = llm::detail::parse_usize(text); number && *number <= 5) {
    return static_cast<Level>(*number);
  }
  if (text.empty()) {
    return Level::Error;
  }
  constexpr std::array<std::pair<std::string_view, Level>, 6> kNames{
      {
          {"error", Level::Error},
          {"warn", Level::Warn},
          {"info", Level::Info},
          {"debug", Level::Debug},
          {"trace", Level::Trace},
          {"off", Level::Off},
      },
  };
  for (const auto& [name, level] : kNames) {
    if (equals_ignoring_ascii_case(text, name)) {
      return level;
    }
  }
  return std::nullopt;
}

constexpr std::string_view kLevelError =
    R"(error parsing level filter: expected one of "off", "error", "warn", "info", "debug", "trace", or a number 0-5)";

std::string directive_error(std::string_view message) {
  return std::format("invalid filter directive: {}", message);
}

struct Global {
  std::mutex mutex;
  std::ostream* out = nullptr;
  std::optional<Targets> targets;
};

Global& global() {
  static Global g;
  return g;
}

std::string_view level_text(Level level) {
  switch (level) {
  case Level::Error:
    return "ERROR";
  case Level::Warn:
    return " WARN";
  case Level::Info:
    return " INFO";
  case Level::Debug:
    return "DEBUG";
  case Level::Trace:
    return "TRACE";
  case Level::Off:
    break;
  }
  return "";
}

} // namespace

std::expected<Targets, std::string> Targets::parse(std::string_view text) {
  // `StaticDirective`'s order, most specific first: a target before none, a longer target first,
  // more field names first, then the greater target and field names.
  const auto more_specific = [](const Directive& a, const Directive& b) {
    const auto length = [](const Directive& d) {
      return d.target ? std::optional<std::size_t>(d.target->size()) : std::nullopt;
    };
    if (length(a) != length(b)) {
      return length(a) > length(b);
    }
    if (a.field_names.size() != b.field_names.size()) {
      return a.field_names.size() > b.field_names.size();
    }
    if (a.target != b.target) {
      return a.target > b.target;
    }
    return a.field_names > b.field_names;
  };

  Targets targets;
  for (const std::string_view piece : split(text, ",")) {
    Directive directive;
    const auto parts = split(piece, "=");
    if (parts.size() > 2) {
      return std::unexpected(directive_error("too many '=' in filter directive, expected 0 or 1"));
    }
    if (parts.size() == 2) {
      const auto target_and_fields = split(parts[0], "[{");
      directive.target = std::string{target_and_fields[0]};
      if (target_and_fields.size() > 2) {
        return std::unexpected(
            directive_error("too many '[{' in filter directive, expected 0 or 1"));
      }
      if (target_and_fields.size() == 2) {
        std::string_view fields = target_and_fields[1];
        if (!fields.ends_with("}]")) {
          return std::unexpected(directive_error("expected fields list to end with '}]'"));
        }
        while (fields.ends_with("}]")) {
          fields.remove_suffix(2);
        }
        for (const std::string_view field : split(fields, ",")) {
          if (!field.empty()) {
            directive.field_names.emplace_back(field);
          }
        }
      }
      const auto level = parse_level(parts[1]);
      if (!level) {
        return std::unexpected(std::string{kLevelError});
      }
      directive.level = *level;
    } else if (const auto level = parse_level(parts[0])) {
      directive.level = *level;
    } else {
      directive.target = std::string{parts[0]};
      directive.level = Level::Trace;
    }
    // `DirectiveSet::add`: a directive equal in order to one already there replaces it.
    auto& directives = targets.directives_;
    const auto at = std::ranges::lower_bound(directives, directive, more_specific);
    if (at != directives.end() && !more_specific(directive, *at)) {
      *at = std::move(directive);
    } else {
      directives.insert(at, std::move(directive));
    }
  }
  return targets;
}

Targets Targets::with_default(Level level) {
  Targets targets;
  targets.directives_.push_back(
      Directive{.target = std::nullopt, .field_names = {}, .level = level});
  return targets;
}

bool Targets::enabled(Level level, std::string_view target) const {
  // Events here carry no fields a field filter could name, so a directive with field names cares
  // about none of them.
  for (const Directive& d : directives_) {
    if ((!d.target || target.starts_with(*d.target)) && d.field_names.empty()) {
      return d.level != Level::Off && level <= d.level;
    }
  }
  return false;
}

void init(const store::EnvLookup& env, std::ostream& out, std::ostream& err) {
  Targets targets = Targets::with_default(Level::Info);
  if (const auto raw = env("RUST_LOG")) {
    if (!core::is_valid_utf8(*raw)) {
      err << "Ignoring `RUST_LOG`: " << config::not_unicode_text(*raw) << '\n';
    } else if (auto parsed = Targets::parse(*raw)) {
      targets = std::move(*parsed);
    } else {
      err << "Ignoring `RUST_LOG=" << core::json::debug_str(*raw) << "`: " << parsed.error()
          << '\n';
      targets = Targets{};
    }
  }
  Global& g = global();
  const std::scoped_lock lock(g.mutex);
  g.out = &out;
  g.targets = std::move(targets);
}

bool enabled(Level level, std::string_view target) {
  Global& g = global();
  const std::scoped_lock lock(g.mutex);
  return g.out != nullptr && g.targets && g.targets->enabled(level, target);
}

void event(Level level, std::string_view target, std::string_view message) {
  Global& g = global();
  const std::scoped_lock lock(g.mutex);
  if (g.out == nullptr || !g.targets || !g.targets->enabled(level, target)) {
    return;
  }
  const auto now = std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
  const auto whole = std::chrono::floor<std::chrono::seconds>(now);
  const std::time_t seconds = std::chrono::system_clock::to_time_t(whole);
  std::tm utc{};
  gmtime_r(&seconds, &utc);
  *g.out << std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:06}Z {} {}: {}\n",
                        utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min,
                        utc.tm_sec, (now - whole).count(), level_text(level), target, message)
         << std::flush;
}

} // namespace eros::server::log
