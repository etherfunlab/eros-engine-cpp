// SPDX-License-Identifier: MIT
#include "rust_format.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>
#include <string>

namespace eros::llm {

namespace {

using detail::f32_display;
using detail::f32_fixed6;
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

TEST_CASE("rust_format::f32_display writes the shortest decimal that reads back as the float") {
  CHECK(f32_display(1.5F) == "1.5");
  CHECK(f32_display(1.1F) == "1.1");
  CHECK(f32_display(0.1F) == "0.1");
  CHECK(f32_display(-0.1F) == "-0.1");
  CHECK(f32_display(1.0000001F) == "1.0000001");
  CHECK(f32_display(3.0F) == "3");
  CHECK(f32_display(0.0F) == "0");
  CHECK(f32_display(-0.0F) == "-0");
  CHECK(f32_display(1e10F) == "10000000000");
  CHECK(f32_display(1e-7F) == "0.0000001");
  CHECK(f32_display(std::numeric_limits<float>::max()) ==
        "340282350000000000000000000000000000000");
  CHECK(f32_display(std::numeric_limits<float>::denorm_min()) == "0." + std::string(44, '0') + "1");
  CHECK(f32_display(std::numeric_limits<float>::infinity()) == "inf");
  CHECK(f32_display(-std::numeric_limits<float>::infinity()) == "-inf");
  CHECK(f32_display(std::numeric_limits<float>::quiet_NaN()) == "NaN");
}

TEST_CASE("rust_format::f32_fixed6 writes six places of the exact value") {
  CHECK(f32_fixed6(1.0F) == "1.000000");
  CHECK(f32_fixed6(0.1F) == "0.100000");
  CHECK(f32_fixed6(-0.3F) == "-0.300000");
  CHECK(f32_fixed6(0.0F) == "0.000000");
  CHECK(f32_fixed6(1e-7F) == "0.000000");
  CHECK(f32_fixed6(1.5e-6F) == "0.000002");
  CHECK(f32_fixed6(123456.789F) == "123456.789062");
  CHECK(f32_fixed6(16777216.0F) == "16777216.000000");
  CHECK(f32_fixed6(std::numeric_limits<float>::max()) ==
        "340282346638528859811704183484516925440.000000");
  CHECK(f32_fixed6(std::numeric_limits<float>::denorm_min()) == "0.000000");
}

TEST_CASE("rust_format::f32_fixed6 rounds a tie to the even digit") {
  // 0.0078125 and 0.0234375 are exact ties at six places; `%.6f` of a libc that rounds ties away
  // from zero would give 0.007813 for the first.
  CHECK(f32_fixed6(0.0078125F) == "0.007812");
  CHECK(f32_fixed6(0.0234375F) == "0.023438");
  CHECK(f32_fixed6(-0.0078125F) == "-0.007812");
  CHECK(f32_fixed6(-0.0234375F) == "-0.023438");
  CHECK(f32_fixed6(1.0078125F) == "1.007812");
  CHECK(f32_fixed6(131071.9921875F) == "131071.992188");
}

TEST_CASE("rust_format::f32_fixed6 keeps the sign and names what is not finite") {
  CHECK(f32_fixed6(-0.0F) == "-0.000000");
  CHECK(f32_fixed6(-1e-7F) == "-0.000000");
  CHECK(f32_fixed6(std::numeric_limits<float>::infinity()) == "inf");
  CHECK(f32_fixed6(-std::numeric_limits<float>::infinity()) == "-inf");
  CHECK(f32_fixed6(std::numeric_limits<float>::quiet_NaN()) == "NaN");
  CHECK(f32_fixed6(-std::numeric_limits<float>::quiet_NaN()) == "NaN");
}

TEST_CASE("rust_format::f32_fixed6 carries into the whole part") {
  CHECK(f32_fixed6(0.9999996F) == "1.000000");
  CHECK(f32_fixed6(7.9999995F) == "8.000000");
  CHECK(f32_fixed6(9.9999995F) == "9.999999");
}

} // namespace eros::llm
