// SPDX-License-Identifier: MIT
#include "rust_format.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>
#include <string>

namespace eros::llm {

namespace {

using detail::f64_display;

} // namespace

TEST_CASE("rust_format::f64_display writes a whole number without a point") {
  CHECK(f64_display(1.0) == "1");
  CHECK(f64_display(100.0) == "100");
  CHECK(f64_display(2500.0) == "2500");
  CHECK(f64_display(0.0) == "0");
  CHECK(f64_display(-0.0) == "-0");
  CHECK(f64_display(-3.0) == "-3");
}

TEST_CASE("rust_format::f64_display writes the shortest decimal that reads back") {
  CHECK(f64_display(1.5) == "1.5");
  CHECK(f64_display(-0.1) == "-0.1");
  CHECK(f64_display(0.1 + 0.2) == "0.30000000000000004");
  CHECK(f64_display(1.0000000000000002) == "1.0000000000000002");
  CHECK(f64_display(123456789.123456789) == "123456789.12345679");
  CHECK(f64_display(0.001) == "0.001");
}

TEST_CASE("rust_format::f64_display never uses scientific notation") {
  CHECK(f64_display(1e21) == "1000000000000000000000");
  CHECK(f64_display(1e-7) == "0.0000001");
  CHECK(f64_display(1.5e-7) == "0.00000015");
  CHECK(f64_display(-1e-7) == "-0.0000001");
  CHECK(f64_display(std::numeric_limits<double>::denorm_min()) ==
        "0." + std::string(323, '0') + "5");
  CHECK(f64_display(std::numeric_limits<double>::max()) ==
        "17976931348623157" + std::string(292, '0'));
}

TEST_CASE("rust_format::f64_display names the values that are not finite") {
  CHECK(f64_display(std::numeric_limits<double>::infinity()) == "inf");
  CHECK(f64_display(-std::numeric_limits<double>::infinity()) == "-inf");
  CHECK(f64_display(std::numeric_limits<double>::quiet_NaN()) == "NaN");
  CHECK(f64_display(-std::numeric_limits<double>::quiet_NaN()) == "NaN");
}

} // namespace eros::llm
