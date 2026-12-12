// SPDX-License-Identifier: MIT
#include "cli.hpp"

#include <exception>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>

int main(int argc, char** argv) {
  try {
    const std::span<char*> words(argv, static_cast<std::size_t>(argc));
    const std::vector<std::string_view> args(words.begin() + 1, words.end());
    return eros::server::run(args, std::cout, std::cerr);
  } catch (const std::exception& e) {
    std::cerr << "eros-engine-cpp: " << e.what() << '\n';
  } catch (...) {
    std::cerr << "eros-engine-cpp: unknown error\n";
  }
  return 1;
}
