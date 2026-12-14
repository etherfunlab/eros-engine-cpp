// SPDX-License-Identifier: MIT
#pragma once

// A process whose `LC_NUMERIC` writes a decimal comma, for tests of text that must read the same
// whatever locale the process has set.

#include <array>
#include <clocale>

namespace eros::llm::testing {

// Sets `LC_NUMERIC` to the first comma-decimal locale installed, for the life of the object;
// `active()` is false when none is.
class CommaLocale {
public:
  CommaLocale() {
    for (const char* name : NAMES) {
      if (std::setlocale(LC_NUMERIC, name) != nullptr) {
        active_ = true;
        return;
      }
    }
  }
  CommaLocale(const CommaLocale&) = delete;
  CommaLocale& operator=(const CommaLocale&) = delete;
  CommaLocale(CommaLocale&&) = delete;
  CommaLocale& operator=(CommaLocale&&) = delete;
  ~CommaLocale() { std::setlocale(LC_NUMERIC, "C"); }

  [[nodiscard]] bool active() const { return active_; }

private:
  static constexpr std::array<const char*, 4> NAMES = {
      "de_DE.UTF-8",
      "de_DE.utf8",
      "fr_FR.UTF-8",
      "fr_FR.utf8",
  };
  bool active_ = false;
};

} // namespace eros::llm::testing
