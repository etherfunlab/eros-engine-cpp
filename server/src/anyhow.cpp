// SPDX-License-Identifier: MIT
#include "anyhow.hpp"

#include <cstddef>
#include <format>
#include <string>

namespace eros::server {

std::string render(const AnyhowError& error) {
  std::string text = "Error: " + error.context;
  if (!error.causes.empty()) {
    text += "\n\nCaused by:";
    const bool numbered = error.causes.size() > 1;
    for (std::size_t n = 0; n < error.causes.size(); ++n) {
      text += '\n';
      text += numbered ? std::format("{:>5}: ", n) : std::string("    ");
      for (const char c : error.causes[n]) {
        text += c;
        if (c == '\n') {
          text += numbered ? "       " : "    ";
        }
      }
    }
  }
  text += '\n';
  return text;
}

} // namespace eros::server
