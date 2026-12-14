// SPDX-License-Identifier: MIT
#include "toml_bridge.hpp"

#include "eros/core/json.hpp"

#include "support/comma_locale.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>

namespace eros::llm {

namespace {

using core::Json;

Json parsed(std::string_view text) {
  auto document = detail::parse_toml(text);
  REQUIRE(document.has_value());
  return *document;
}

std::string refusal(std::string_view text) {
  const auto document = detail::parse_toml(text);
  REQUIRE(!document.has_value());
  return document.error();
}

std::string nested_arrays(std::size_t depth) {
  return "a = " + std::string(depth, '[') + "1" + std::string(depth, ']');
}

std::string dotted_key(std::size_t parts) {
  std::string key = "k0";
  for (std::size_t i = 1; i < parts; ++i) {
    key += ".k" + std::to_string(i);
  }
  return key + " = 1";
}

} // namespace

TEST_CASE("toml_bridge::tables are objects in the order their keys first appear") {
  CHECK(parsed("z = 1\na = 2\n[m]\nq = 1\n[b]\n[a2.x]\n").dump() ==
        R"({"z":1,"a":2,"m":{"q":1},"b":{},"a2":{"x":{}}})");
  // A table a longer header started keeps its place when it is written afterwards.
  CHECK(parsed("[x.y]\nq = 1\n[w]\n[x]\nr = 2\n").dump() == R"({"x":{"y":{"q":1},"r":2},"w":{}})");
  CHECK(parsed("a.b = 1\na.c = 2\nd = 3\n").dump() == R"({"a":{"b":1,"c":2},"d":3})");
  CHECK(parsed("[[t]]\nk = 1\n[[t]]\nk = 2\n[t.sub]\nz = 0\n").dump() ==
        R"({"t":[{"k":1},{"k":2,"sub":{"z":0}}]})");
}

TEST_CASE("toml_bridge::scalars keep their kind") {
  const Json document = parsed("i = 5\nf = 5.0\nneg = -0\nh = 0xFF\no = 0o17\nb = 0b11\nu = 1_000\n"
                               "t = true\ns = 'x'\nm = \"\"\"\nline\"\"\"\n");
  CHECK(document.at("i").is_number_integer());
  CHECK(document.at("f").is_number_float());
  CHECK(document.at("neg").get<std::int64_t>() == 0);
  CHECK(document.at("h").get<std::int64_t>() == 255);
  CHECK(document.at("o").get<std::int64_t>() == 15);
  CHECK(document.at("b").get<std::int64_t>() == 3);
  CHECK(document.at("u").get<std::int64_t>() == 1000);
  CHECK(document.at("t").get<bool>());
  CHECK(document.at("s").get<std::string>() == "x");
  CHECK(document.at("m").get<std::string>() == "line");
}

TEST_CASE("toml_bridge::integers span the whole of i64 and no more") {
  CHECK(parsed("a = 9223372036854775807").at("a").get<std::int64_t>() ==
        std::numeric_limits<std::int64_t>::max());
  CHECK(parsed("a = -9223372036854775808").at("a").get<std::int64_t>() ==
        std::numeric_limits<std::int64_t>::min());
  CHECK(parsed("a = 0x7FFFFFFFFFFFFFFF").at("a").get<std::int64_t>() ==
        std::numeric_limits<std::int64_t>::max());
  CHECK(!detail::parse_toml("a = 9223372036854775808"));
  CHECK(!detail::parse_toml("a = -9223372036854775809"));
  CHECK(!detail::parse_toml("a = 0x8000000000000000"));
  CHECK(!detail::parse_toml("a = 18446744073709551615"));
}

TEST_CASE(
    "toml_bridge::floats keep infinities and NaN, and refuse an overflow of the positive side") {
  const Json document = parsed("a = inf\nb = -inf\nc = nan\nd = -nan\ne = +inf\nf = -1e999\n");
  CHECK(std::isinf(document.at("a").get<double>()));
  CHECK(document.at("a").get<double>() > 0);
  CHECK(document.at("b").get<double>() < 0);
  CHECK(std::isnan(document.at("c").get<double>()));
  CHECK(!std::signbit(document.at("c").get<double>()));
  CHECK(std::signbit(document.at("d").get<double>()));
  CHECK(document.at("e").get<double>() > 0);
  // The check is for positive infinity only: a negative literal that overflows is read as -inf.
  CHECK(document.at("f").get<double>() == -std::numeric_limits<double>::infinity());
  CHECK(!detail::parse_toml("a = 1e999"));
  CHECK(parsed("a = 1e-999").at("a").get<double>() == 0.0);
  CHECK(parsed("a = 0.1").at("a").get<double>() == 0.1);
  CHECK(parsed("a = 1.7976931348623157e308").at("a").get<double>() ==
        std::numeric_limits<double>::max());
}

TEST_CASE("toml_bridge::date-times are the text toml_datetime writes") {
  const auto datetime = [](std::string_view literal) {
    return parsed("a = " + std::string{literal}).at("a").at("$__toml_private_datetime");
  };
  CHECK(datetime("1979-05-27T07:32:00Z").get<std::string>() == "1979-05-27T07:32:00Z");
  CHECK(datetime("1979-05-27t07:32:00z").get<std::string>() == "1979-05-27T07:32:00Z");
  CHECK(datetime("1979-05-27 07:32:00").get<std::string>() == "1979-05-27T07:32:00");
  CHECK(datetime("1979-05-27T00:32:00-07:00").get<std::string>() == "1979-05-27T00:32:00-07:00");
  CHECK(datetime("1979-05-27T00:32:00+00:00").get<std::string>() == "1979-05-27T00:32:00+00:00");
  CHECK(datetime("1979-05-27T00:32:00-00:00").get<std::string>() == "1979-05-27T00:32:00+00:00");
  CHECK(datetime("1979-05-27").get<std::string>() == "1979-05-27");
  CHECK(datetime("07:32:00").get<std::string>() == "07:32:00");
  CHECK(datetime("07:32:00.500").get<std::string>() == "07:32:00.5");
  CHECK(datetime("07:32:00.1234567899999").get<std::string>() == "07:32:00.123456789");
  CHECK(datetime("07:32:00.000").get<std::string>() == "07:32:00");
  CHECK(datetime("1979-05-27T23:59:60Z").get<std::string>() == "1979-05-27T23:59:60Z");
  // Seconds are required and the date must exist.
  CHECK(!detail::parse_toml("a = 07:32"));
  CHECK(!detail::parse_toml("a = 1979-02-29"));
  CHECK(!detail::parse_toml("a = 1979-13-01"));
  CHECK(!detail::parse_toml("a = 07:32:00Z"));
  CHECK(datetime("1980-02-29").get<std::string>() == "1980-02-29");
  // A date followed by a space and something else is the date alone, then what follows.
  CHECK(parsed("a = 1979-05-27 # c").at("a").at("$__toml_private_datetime").get<std::string>() ==
        "1979-05-27");
}

TEST_CASE("toml_bridge::strings decode their escapes") {
  CHECK(parsed(R"(a = "\b\f\n\r\t\"\\é\U0001F600")").at("a").get<std::string>() ==
        "\b\f\n\r\t\"\\\xC3\xA9\xF0\x9F\x98\x80");
  CHECK(parsed("a = \"\"\"\r\nx\\\r\n   y\"\"\"").at("a").get<std::string>() == "xy");
  CHECK(parsed("a = '''\r\nx\r\ny'''").at("a").get<std::string>() == "x\ny");
  CHECK(parsed("a = \"\"\"x\"\"\"\"\"").at("a").get<std::string>() == "x\"\"");
  CHECK(parsed("a = ''''x'''''").at("a").get<std::string>() == "'x''");
  CHECK(!detail::parse_toml(R"(a = "\e")"));
  CHECK(!detail::parse_toml(R"(a = "\x41")"));
  CHECK(!detail::parse_toml(R"(a = "\uD800")"));
  CHECK(!detail::parse_toml(R"(a = "\U00110000")"));
  CHECK(!detail::parse_toml("a = \"\x7f\""));
  CHECK(!detail::parse_toml("a = 'x\ny'"));
}

TEST_CASE("toml_bridge::a byte order mark, carriage returns and comments") {
  CHECK(parsed("\xEF\xBB\xBF"
               "a = 1")
            .dump() == R"({"a":1})");
  CHECK(!detail::parse_toml("\xEF\xBB\xBF\xEF\xBB\xBF"
                            "a = 1"));
  CHECK(!detail::parse_toml("a = 1\n\xEF\xBB\xBF"
                            "b = 2"));
  CHECK(parsed("a = 1\r\nb = 2 # c\r\n").dump() == R"({"a":1,"b":2})");
  CHECK(!detail::parse_toml("a = 1\rb = 2"));
  CHECK(!detail::parse_toml("a = 1 # \x7f"));
  CHECK(!detail::parse_toml("a = 1 # \x01"));
  CHECK(parsed("a = 1 # \t\xC3\xA9\n").dump() == R"({"a":1})");
}

TEST_CASE("toml_bridge::text that is not UTF-8 is refused") {
  CHECK(!detail::parse_toml("a = \"\xFF\""));
  CHECK(!detail::parse_toml("a = \"\xC3\""));
  CHECK(!detail::parse_toml("a = \"\xED\xA0\x80\""));
  CHECK(detail::parse_toml("a = \"\xC3\xA9\"").has_value());
}

TEST_CASE("toml_bridge::what toml_edit's 1.0 grammar leaves out stays out") {
  // Newlines, comments and a trailing comma in an inline table are TOML 1.1.
  CHECK(!detail::parse_toml("a = {b = 1,}"));
  CHECK(!detail::parse_toml("a = {b = 1\n}"));
  CHECK(!detail::parse_toml("a = {\nb = 1}"));
  CHECK(!detail::parse_toml("a = {b = 1 # c\n}"));
  CHECK(parsed("a = {b = [1,\n2,\n]}").dump() == R"({"a":{"b":[1,2]}})");
  CHECK(parsed("a = [1, # c\n2,]").dump() == R"({"a":[1,2]})");
  CHECK(!detail::parse_toml("a = [,]"));
  CHECK(!detail::parse_toml("a = [1,,2]"));
  // Leading zeros, doubled underscores, bare points.
  CHECK(!detail::parse_toml("a = 01"));
  CHECK(!detail::parse_toml("a = 1__0"));
  CHECK(!detail::parse_toml("a = 1."));
  CHECK(!detail::parse_toml("a = .5"));
  CHECK(!detail::parse_toml("a = 0X1"));
  CHECK(!detail::parse_toml("a = +nan1"));
}

TEST_CASE("toml_bridge::tables follow toml_edit's rules") {
  CHECK(!detail::parse_toml("a = 1\na = 2"));
  CHECK(!detail::parse_toml("[a]\n[a]"));
  CHECK(!detail::parse_toml("a = 1\n[a]"));
  CHECK(!detail::parse_toml("a.b = 1\n[a]"));
  CHECK(!detail::parse_toml("a = {b = 1}\n[a.c]"));
  CHECK(!detail::parse_toml("a = {b = 1}\na.c = 2"));
  CHECK(!detail::parse_toml("a = {b = 1, b = 2}"));
  CHECK(!detail::parse_toml("a = {b.c = 1, b = 2}"));
  CHECK(!detail::parse_toml("[[a]]\n[a]"));
  CHECK(!detail::parse_toml("a = [1]\n[[a]]"));
  CHECK(parsed("[a.b]\n[a]\nx = 1").dump() == R"({"a":{"b":{},"x":1}})");
  CHECK(parsed("a.b.c = 1\n[a.b.d]\n").dump() == R"({"a":{"b":{"c":1,"d":{}}}})");
  CHECK(!detail::parse_toml("[a.b]\n[a]\nb.c = 1"));
  // A dotted key may not extend a table a header made, even an implicit one.
  CHECK(!detail::parse_toml("[b.c.e]\nz = 1\n[b]\nc.d = 1"));
  CHECK(parsed("[b.c.e]\nz = 1\n[b]\nc.d.e = 1").dump() ==
        R"({"b":{"c":{"e":{"z":1},"d":{"e":1}}}})");
}

TEST_CASE("toml_bridge::nesting is limited to 79 open values and 79 key parts") {
  CHECK(detail::parse_toml(nested_arrays(79)).has_value());
  CHECK(!detail::parse_toml(nested_arrays(80)));
  CHECK(detail::parse_toml(dotted_key(79)).has_value());
  CHECK(!detail::parse_toml(dotted_key(80)));
  CHECK(detail::parse_toml("[" + dotted_key(79).substr(0, dotted_key(79).size() - 4) + "]")
            .has_value());
  CHECK(!detail::parse_toml("[" + dotted_key(80).substr(0, dotted_key(80).size() - 4) + "]"));
}

TEST_CASE("toml_bridge::an error says where it is") {
  const std::string text = refusal("a = 1\nb = = 2\n");
  CHECK(text.starts_with("TOML parse error at line 2, column 5\n"));
  CHECK(text.find("2 | b = = 2") != std::string::npos);
  // The column counts characters, not bytes.
  CHECK(refusal("a = \"\xE4\xB8\xAD\" b").starts_with("TOML parse error at line 1, column 9\n"));
}

TEST_CASE("toml_bridge::every carried example configuration parses") {
  namespace fs = std::filesystem;
  const fs::path examples = fs::path{EROS_REPO_ROOT} / "carried" / "examples";
  std::size_t files = 0;
  const auto check = [&files](const fs::path& path) {
    std::ifstream in{path, std::ios::binary};
    std::stringstream buffer;
    buffer << in.rdbuf();
    INFO(path.string());
    CHECK(detail::parse_toml(buffer.str()).has_value());
    ++files;
  };
  check(examples / "model_config.toml");
  for (const auto& entry : fs::directory_iterator{examples / "model_config.d"}) {
    if (entry.path().extension() == ".toml") {
      check(entry.path());
    }
  }
  CHECK(files == 14);
}

TEST_CASE("toml_bridge::toml_value_text writes values the way toml_edit's encoder does") {
  const auto text = [](std::string_view document) {
    return detail::toml_value_text(parsed(document).at("v"));
  };
  CHECK(text("v = [\"node\", \"mouth\"]") == "[\"node\", \"mouth\"]");
  CHECK(text("v = []") == "[]");
  CHECK(text("v = {}") == "{}");
  CHECK(text("v = { b = 1, a = [1, 2] }") == "{ a = [1, 2], b = 1 }");
  CHECK(text("v = { a = { b = 1 }, c = 2 }") == "{ a = { b = 1 }, c = 2 }");
  CHECK(text("v = { a = { b = 1 } }") == "{ a = { b = 1 } }");
  CHECK(text("v = [[1, 2], [3], { k = 1 }, []]") == "[[1, 2], [3], { k = 1 }, []]");
  CHECK(text("v = [true, false, -7, 1.5, 2.0, 1e3, \"x\"]") ==
        "[true, false, -7, 1.5, 2.0, 1000.0, \"x\"]");
}

TEST_CASE("toml_bridge::toml_value_text keeps a point on a float and drops the sign of a NaN") {
  const auto text = [](std::string_view literal) {
    return detail::toml_value_text(parsed("v = " + std::string{literal}).at("v"));
  };
  CHECK(text("0.0") == "0.0");
  CHECK(text("-0.0") == "-0.0");
  CHECK(text("1e21") == "1000000000000000000000.0");
  CHECK(text("1e-7") == "0.0000001");
  CHECK(text("inf") == "inf");
  CHECK(text("-inf") == "-inf");
  CHECK(text("nan") == "nan");
  CHECK(text("-nan") == "nan");
}

TEST_CASE("toml_bridge::toml_value_text picks the plainest string and key encoding") {
  using detail::toml_value_text;
  CHECK(toml_value_text(Json("abc")) == "\"abc\"");
  CHECK(toml_value_text(Json("say \"hi\"")) == "'say \"hi\"'");
  CHECK(toml_value_text(Json("it's")) == "\"it's\"");
  CHECK(toml_value_text(Json("a\\b")) == "'a\\b'");
  CHECK(toml_value_text(Json("a\nb")) == "\"\"\"\na\nb\"\"\"");
  CHECK(toml_value_text(Json("a\n\"\"\"b")) == "'''\na\n\"\"\"b'''");
  CHECK(toml_value_text(Json("a\tb")) == "\"a\\tb\"");
  CHECK(toml_value_text(Json(std::string("a\x01"
                                         "b"))) == "\"a\\u0001b\"");
  CHECK(toml_value_text(Json(std::string("a\x7f"
                                         "b"))) == "\"a\\u007Fb\"");
  CHECK(toml_value_text(Json("caf\xC3\xA9")) == "\"caf\xC3\xA9\"");
  CHECK(toml_value_text(Json("")) == "\"\"");
  // Keys: bare when they can be, else quoted by what they hold.
  const auto key = [](std::string_view name) {
    Json table = Json::object();
    table[std::string{name}] = 1;
    return toml_value_text(table);
  };
  CHECK(key("a-b_C9") == "{ a-b_C9 = 1 }");
  CHECK(key("a b") == "{ \"a b\" = 1 }");
  CHECK(key("") == "{ \"\" = 1 }");
  CHECK(key("d\"d") == "{ 'd\"d' = 1 }");
  CHECK(key("q'q") == "{ \"q'q\" = 1 }");
  CHECK(key("back\\") == "{ 'back\\' = 1 }");
  CHECK(key("both'\"") == "{ \"both'\\\"\" = 1 }");
}

TEST_CASE("toml_bridge::toml_value_text writes a date-time as text in an array, as a table else") {
  const Json value =
      parsed("v = { d = 1979-05-27T07:32:00Z, list = [1979-05-27, { d = 07:32:00 }] }").at("v");
  CHECK(detail::toml_value_text(value) ==
        "{ d = { \"$__toml_private_datetime\" = \"1979-05-27T07:32:00Z\" }, "
        "list = [1979-05-27, { d = { \"$__toml_private_datetime\" = \"07:32:00\" } }] }");
  CHECK(detail::is_toml_datetime(value.at("d")));
  CHECK(!detail::is_toml_datetime(value));
  CHECK(!detail::is_toml_datetime(Json("1979-05-27")));
}

TEST_CASE("toml_bridge::a float reads the same in a comma-decimal locale") {
  const testing::CommaLocale comma;
  if (!comma.active()) {
    SKIP("no comma-decimal locale is installed");
  }
  CHECK(parsed("a = 0.75\nb = 0.5\nc = 1e-2").dump() == R"({"a":0.75,"b":0.5,"c":0.01})");
}

TEST_CASE("toml_bridge::a wide table is read in linear time") {
  std::string text;
  for (int i = 0; i < 50'000; ++i) {
    text += "k" + std::to_string(i) + " = 1\n";
  }
  const auto started = std::chrono::steady_clock::now();
  const Json table = parsed(text);
  const auto took = std::chrono::steady_clock::now() - started;
  CHECK(table.size() == 50'000);
  CHECK(table.at("k49999") == 1);
  // Quadratic, this takes minutes.
  CHECK(took < std::chrono::seconds(10));
}

TEST_CASE("toml_bridge::carriage returns leave a long literal string in linear time") {
  std::string text = "a = '''";
  for (int i = 0; i < 1'000'000; ++i) {
    text += "x\r\n";
  }
  text += "'''";
  const auto started = std::chrono::steady_clock::now();
  const Json table = parsed(text);
  const auto took = std::chrono::steady_clock::now() - started;
  const auto& value = table.at("a").get_ref<const std::string&>();
  CHECK(value.size() == 2'000'000);
  CHECK(value.find('\r') == std::string::npos);
  // Quadratic, this takes minutes.
  CHECK(took < std::chrono::seconds(10));
}

} // namespace eros::llm
