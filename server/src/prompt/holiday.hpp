// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `holiday.rs`: the user's locale as a request carries it, and the user's holidays:
// traditional festivals, public holidays without political and in-lieu days, and four fixed days.
// Feeds the `[now]` holiday line and the holiday greeting. The festivals and public holidays come
// from `holiday_table.inc`, which `tools/holiday-golden` writes from the crates upstream asks.

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::holiday {

// Days ahead of today that the holiday, birthday and anniversary lines look at.
inline constexpr std::uint8_t LOOKAHEAD_DAYS = 6;

// Holidays in the user's local window, as `(days ahead, names)`.
using Holidays = std::vector<std::pair<std::uint8_t, std::vector<std::string>>>;

// py-holidays-rs's `CountryCode`: a country it has public holidays for.
class CountryCode {
public:
  // The country of an ISO 3166-1 alpha-2 code, upper case and without white space around it.
  static std::optional<CountryCode> parse(std::string_view code);

  // The country iso-rs lists the zone under. Each zone has one at most; a legacy alias, such as
  // `Asia/Calcutta`, has none.
  static std::optional<CountryCode> of_zone(const core::tz::Zone& zone);

  // The code it was parsed from.
  [[nodiscard]] std::string_view name() const;

  // Its place in the table.
  [[nodiscard]] std::uint8_t index() const { return index_; }

  friend bool operator==(const CountryCode&, const CountryCode&) = default;

private:
  explicit CountryCode(std::uint8_t index) : index_(index) {}

  std::uint8_t index_;
};

// py-holidays-rs's `SubDivision`: a region of any of its countries. It says nothing of which.
class SubDivision {
public:
  // The region of a code as a client gives it, white space around it ignored. The crate's names
  // have `_` before a leading digit (`1` is `_1`), which may be given or left out.
  static std::optional<SubDivision> parse(std::string_view code);

  // The crate's name.
  [[nodiscard]] std::string_view name() const;

  // Its place in the table.
  [[nodiscard]] std::uint16_t index() const { return index_; }

  friend bool operator==(const SubDivision&, const SubDivision&) = default;

private:
  explicit SubDivision(std::uint16_t index) : index_(index) {}

  std::uint16_t index_;
};

// The user's locale as one request carried it, parsed.
struct UserLocale {
  std::optional<core::tz::Zone> timezone = std::nullopt;
  std::optional<CountryCode> country = std::nullopt;
  std::optional<SubDivision> region = std::nullopt;

  // A time zone that does not parse is treated as absent, with a WARN. A country the client named
  // is never replaced by the time zone's, known or not; only an absent one is. A region counts only
  // beside a named country. White space around a value is ignored, and a blank one is absent.
  static UserLocale resolve(std::optional<std::string_view> timezone,
                            std::optional<std::string_view> country,
                            std::optional<std::string_view> region);

  // The user's calendar date at `now`; nullopt without a time zone.
  [[nodiscard]] std::optional<core::NaiveDate> local_date(core::Timestamp now) const;

  bool operator==(const UserLocale&) const = default;
};

// The names `date` has, each once: its traditional festival, the public holidays of `region`, or
// of the whole country where that has no calendar for the region, then the fixed days. The table
// has public holidays from 2000 to 2050, as the crate does, and festivals from 1970 to 2100.
std::vector<std::string> holidays_on(core::NaiveDate date, std::optional<CountryCode> country,
                                     std::optional<SubDivision> region);

// The holidays on each of the user's days from today to `LOOKAHEAD_DAYS` on, days without one left
// out. Empty without a time zone.
Holidays upcoming(const UserLocale& locale, core::Timestamp now);

// `bounded_raw`: a raw locale value trimmed; none when absent, blank, or longer than 64 bytes,
// which no time zone or ISO code is.
std::optional<std::string> bounded_raw(const std::optional<std::string>& value);

// Copies a request's raw locale fields into a row's metadata, an object, as `user_timezone`,
// `user_country` and `user_region`, leaving out what `bounded_raw` does.
void record_raw(core::Value& metadata, const std::optional<std::string>& timezone,
                const std::optional<std::string>& country,
                const std::optional<std::string>& region);

} // namespace eros::server::holiday
