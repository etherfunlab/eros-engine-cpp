// SPDX-License-Identifier: MIT
// dotenvy 0.15.7's own parse cases (`src/parse.rs`), and its search and load rules
// (`src/find.rs`, `src/iter.rs`).
#include "config/dotenv.hpp"
#include "panic.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using eros::server::config::DotenvEntry;
using eros::server::config::DotenvError;
using eros::server::config::DotenvIter;
using eros::server::config::load_dotenv_from;

using Item = std::expected<DotenvEntry, DotenvError>;

std::vector<Item> parse(std::string_view text) {
  DotenvIter iter(text);
  std::vector<Item> items;
  while (auto item = iter.next()) {
    items.push_back(std::move(*item));
  }
  return items;
}

// The items of `text`, every one of which must be a variable.
std::vector<DotenvEntry> entries(std::string_view text) {
  std::vector<DotenvEntry> out;
  for (const Item& item : parse(text)) {
    REQUIRE(item.has_value());
    out.push_back(*item);
  }
  return out;
}

DotenvError line_parse(std::string line, std::size_t index) {
  return {.kind = DotenvError::Kind::LineParse, .line = std::move(line), .index = index};
}

std::optional<std::string> getenv_text(const std::string& name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the tests run on one thread.
  const char* value = std::getenv(name.c_str());
  return value == nullptr ? std::nullopt : std::optional<std::string>{value};
}

// A variable of the process environment, set for one test and unset after it.
class ScopedVariable {
public:
  ScopedVariable(std::string name, const std::optional<std::string>& value)
      : name_(std::move(name)) {
    if (value) {
      setenv(name_.c_str(), value->c_str(), 1); // NOLINT(concurrency-mt-unsafe)
    } else {
      unsetenv(name_.c_str()); // NOLINT(concurrency-mt-unsafe)
    }
  }
  ScopedVariable(const ScopedVariable&) = delete;
  ScopedVariable& operator=(const ScopedVariable&) = delete;
  ~ScopedVariable() { unsetenv(name_.c_str()); } // NOLINT(concurrency-mt-unsafe)

private:
  std::string name_;
};

// A directory of its own under the system's temporary directory, removed with what it holds.
class ScratchTree {
public:
  ScratchTree()
      : root_(std::filesystem::temp_directory_path() /
              std::format("eros-dotenv-{:08x}", std::random_device{}())) {
    std::filesystem::create_directories(root_);
  }
  ScratchTree(const ScratchTree&) = delete;
  ScratchTree& operator=(const ScratchTree&) = delete;
  ~ScratchTree() {
    std::error_code ignored;
    std::filesystem::remove_all(root_, ignored);
  }

  [[nodiscard]] const std::filesystem::path& root() const { return root_; }

  void write(const std::filesystem::path& relative, std::string_view text) const {
    const auto path = root_ / relative;
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << text;
  }

private:
  std::filesystem::path root_;
};

// Names of the process environment the load tests set, unique to this run.
std::string unique_name(std::string_view stem) {
  static const unsigned run = std::random_device{}();
  return std::format("EROS_DOTENV_{}_{:08x}", stem, run);
}

} // namespace

TEST_CASE("dotenv::parse_line_env") {
  // Five spaces after `KEY8=`.
  const auto got = entries(R"(
KEY=1
KEY2="2"
KEY3='3'
KEY4='fo ur'
KEY5="fi ve"
KEY6=s\ ix
KEY7=
KEY8=
KEY9=   # foo
KEY10  ="whitespace before ="
KEY11=    "whitespace after ="
export="export as key"
export   SHELL_LOVER=1
)");
  const std::vector<DotenvEntry> expected = {
      {"KEY", "1"},
      {"KEY2", "2"},
      {"KEY3", "3"},
      {"KEY4", "fo ur"},
      {"KEY5", "fi ve"},
      {"KEY6", "s ix"},
      {"KEY7", ""},
      {"KEY8", ""},
      {"KEY9", ""},
      {"KEY10", "whitespace before ="},
      {"KEY11", "whitespace after ="},
      {"export", "export as key"},
      {"SHELL_LOVER", "1"},
  };
  CHECK(got == expected);
}

TEST_CASE("dotenv::parse_line_comment") { CHECK(parse("\n# foo=bar\n#    ").empty()); }

TEST_CASE("dotenv::parse_line_invalid") {
  // Four spaces after `invalid`.
  const auto got = parse("\n  invalid    \nvery bacon = yes indeed\n=value");
  REQUIRE(got.size() == 3);
  CHECK(got[0] == std::unexpected(line_parse("  invalid    ", 9)));
  CHECK(got[1] == std::unexpected(line_parse("very bacon = yes indeed", 5)));
  CHECK(got[2] == std::unexpected(line_parse("=value", 0)));
}

TEST_CASE("dotenv::parse_value_escapes") {
  const auto got = entries(R"(
KEY=my\ cool\ value
KEY2=\$sweet
KEY3="awesome stuff \"mang\""
KEY4='sweet $\fgs'\''fds'
KEY5="'\"yay\\"\ "stuff"
KEY6="lol" #well you see when I say lol wh
KEY7="line 1\nline 2"
)");
  const std::vector<DotenvEntry> expected = {
      {"KEY", "my cool value"},
      {"KEY2", "$sweet"},
      {"KEY3", R"(awesome stuff "mang")"},
      {"KEY4", R"(sweet $\fgs'fds)"},
      {"KEY5", R"('"yay\ stuff)"},
      {"KEY6", "lol"},
      {"KEY7", "line 1\nline 2"},
  };
  CHECK(got == expected);
}

TEST_CASE("dotenv::parse_value_escapes_invalid") {
  // `KEY2="why` opens a quote no later line closes, so it takes the rest of the text with it.
  const auto got = parse("\nKEY=my uncool value\nKEY2=\"why\nKEY3='please stop''\nKEY4=h\\8u\n");
  REQUIRE(got.size() == 2);
  CHECK(got[0] == std::unexpected(line_parse("my uncool value", 3)));
  CHECK(got[1] == std::unexpected(line_parse("KEY2=\"why\nKEY3='please stop''\nKEY4=h\\8u\n",
                                             std::string_view{"KEY2=\"why\nKEY3='please stop''\n"
                                                              "KEY4=h\\8u\n"}
                                                 .size())));
  // Each on its own line.
  CHECK(parse("KEY3='please stop''") ==
        std::vector<Item>{std::unexpected(line_parse("KEY3='please stop''", 19))});
  CHECK(parse("KEY4=h\\8u") == std::vector<Item>{std::unexpected(line_parse("h\\8u", 2))});
}

TEST_CASE("dotenv::multi_line_quoted_value") {
  CHECK(entries("A=\"one\ntwo\"\nB='x\ny'\n") ==
        std::vector<DotenvEntry>{{"A", "one\ntwo"}, {"B", "x\ny"}});
  // CR LF endings are cut from a line; inside a quote they stay.
  CHECK(entries("A=1\r\nB=\"x\r\ny\"\r\n") ==
        std::vector<DotenvEntry>{{"A", "1"}, {"B", "x\r\ny"}});
}

TEST_CASE("dotenv::comment_after_white_space_ends_the_line") {
  CHECK(entries("A=1 # note\nB=2#3\nC=\"x # y\" # z\n") ==
        std::vector<DotenvEntry>{{"A", "1"}, {"B", "2#3"}, {"C", "x # y"}});
  // Without white space before it, `#` is part of the value, and the words after the next space
  // are an error.
  REQUIRE(parse("B=2#not a comment").size() == 1);
  CHECK_FALSE(parse("B=2#not a comment")[0].has_value());
}

TEST_CASE("dotenv::trailing_white_space_at_the_end_of_the_text_is_refused") {
  // The last line has no new line, so the white space after the value leaves its state open.
  const auto got = parse("A=1\t");
  REQUIRE(got.size() == 1);
  CHECK(got[0] == std::unexpected(line_parse("A=1\t", 4)));
}

TEST_CASE("dotenv::line_not_utf8_is_an_io_error") {
  const auto got = parse("A=1\nB=\xff\nC=3\n");
  REQUIRE(got.size() == 3);
  CHECK(got[0] == Item{DotenvEntry{"A", "1"}});
  REQUIRE(!got[1].has_value());
  CHECK(got[1].error().kind == DotenvError::Kind::Io);
  CHECK(got[2] == Item{DotenvEntry{"C", "3"}});
}

TEST_CASE("dotenv::variable_in_parenthesis_surrounded_by_quotes") {
  CHECK(entries("\n            KEY=test\n            KEY1=\"${KEY}\"\n            ") ==
        std::vector<DotenvEntry>{{"KEY", "test"}, {"KEY1", "test"}});
}

TEST_CASE("dotenv::substitute_undefined_variables_to_empty_string") {
  CHECK(entries(R"(KEY=">$KEY1<>${KEY2}<")") == std::vector<DotenvEntry>{{"KEY", "><><"}});
}

TEST_CASE("dotenv::do_not_substitute_variables_with_dollar_escaped") {
  CHECK(entries("KEY=>\\$KEY1<>\\${KEY2}<") ==
        std::vector<DotenvEntry>{{"KEY", ">$KEY1<>${KEY2}<"}});
}

TEST_CASE("dotenv::do_not_substitute_variables_in_weak_quotes_with_dollar_escaped") {
  CHECK(entries(R"(KEY=">\$KEY1<>\${KEY2}<")") ==
        std::vector<DotenvEntry>{{"KEY", ">$KEY1<>${KEY2}<"}});
}

TEST_CASE("dotenv::do_not_substitute_variables_in_strong_quotes") {
  CHECK(entries("KEY='>${KEY1}<>$KEY2<'") == std::vector<DotenvEntry>{{"KEY", ">${KEY1}<>$KEY2<"}});
}

TEST_CASE("dotenv::same_variable_reused") {
  CHECK(entries("\n    KEY=VALUE\n    KEY1=$KEY$KEY\n    ") ==
        std::vector<DotenvEntry>{{"KEY", "VALUE"}, {"KEY1", "VALUEVALUE"}});
}

TEST_CASE("dotenv::with_dot") {
  CHECK(entries("\n    KEY.Value=VALUE\n    ") == std::vector<DotenvEntry>{{"KEY.Value", "VALUE"}});
}

TEST_CASE("dotenv::recursive_substitution") {
  CHECK(entries("\n            KEY=${KEY1}+KEY_VALUE\n            KEY1=${KEY}+KEY1_VALUE\n") ==
        std::vector<DotenvEntry>{{"KEY", "+KEY_VALUE"}, {"KEY1", "+KEY_VALUE+KEY1_VALUE"}});
}

TEST_CASE("dotenv::variable_without_parenthesis_is_substituted_before_separators") {
  CHECK(entries("\n            KEY1=test_user\n            KEY1_1=test_user_with_separator\n"
                "            KEY=\">$KEY1_1<>$KEY1}<>$KEY1{<\"\n") ==
        std::vector<DotenvEntry>{{"KEY1", "test_user"},
                                 {"KEY1_1", "test_user_with_separator"},
                                 {"KEY", ">test_user_1<>test_user}<>test_user{<"}});
}

TEST_CASE("dotenv::substitution_names_end_at_the_first_code_point_not_alphanumeric") {
  // `é` and `٣` (ARABIC-INDIC DIGIT THREE) are alphanumeric to Rust; `-` and `_` are not.
  const std::string name = std::format("EROSDOTENV{:08x}", std::random_device{}());
  const ScopedVariable set(name + "\xC3\xA9\xD9\xA3", std::string{"wide"});
  CHECK(entries(std::format("KEY=${}\xC3\xA9\xD9\xA3-x\n", name)) ==
        std::vector<DotenvEntry>{{"KEY", "wide-x"}});
  // Inside braces every code point up to `}` is the name.
  const ScopedVariable dashed(name + "-D", std::string{"dashed"});
  CHECK(entries(std::format("KEY=${{{}-D}}!\n", name)) ==
        std::vector<DotenvEntry>{{"KEY", "dashed!"}});
}

TEST_CASE("dotenv::substitute_variable_from_env_variable") {
  const ScopedVariable set("KEY11", std::string{"test_user_env"});
  CHECK(entries(R"(KEY=">${KEY11}<")") == std::vector<DotenvEntry>{{"KEY", ">test_user_env<"}});
}

TEST_CASE("dotenv::substitute_variable_env_variable_overrides_dotenv_in_substitution") {
  const ScopedVariable set("KEY11", std::string{"test_user_env"});
  CHECK(entries("\n    KEY11=test_user\n    KEY=\">${KEY11}<\"\n    ") ==
        std::vector<DotenvEntry>{{"KEY11", "test_user"}, {"KEY", ">test_user_env<"}});
}

TEST_CASE("dotenv::consequent_substitutions") {
  CHECK(entries("\n    KEY1=test_user\n    KEY2=$KEY1_2\n    KEY=>${KEY1}<>${KEY2}<\n    ") ==
        std::vector<DotenvEntry>{
            {"KEY1", "test_user"}, {"KEY2", "test_user_2"}, {"KEY", ">test_user<>test_user_2<"}});
}

TEST_CASE("dotenv::consequent_substitutions_with_one_missing") {
  CHECK(entries("\n    KEY2=$KEY1_2\n    KEY=>${KEY1}<>${KEY2}<\n    ") ==
        std::vector<DotenvEntry>{{"KEY2", "_2"}, {"KEY", "><>_2<"}});
}

TEST_CASE("dotenv::should_not_parse_unfinished_substitutions") {
  const std::string_view wrong = ">${KEY{<";
  const auto got = parse(std::format("\n    KEY=VALUE\n    KEY1={}\n    ", wrong));
  REQUIRE(got.size() == 2);
  CHECK(got[0] == Item{DotenvEntry{"KEY", "VALUE"}});
  CHECK(got[1] == std::unexpected(line_parse(std::string{wrong}, wrong.size() - 1)));
}

TEST_CASE("dotenv::should_not_allow_dot_as_first_character_of_key") {
  CHECK(parse(".Key=VALUE") == std::vector<Item>{std::unexpected(line_parse(".Key=VALUE", 0))});
}

TEST_CASE("dotenv::should_not_parse_illegal_format") {
  CHECK(parse("<><><>") == std::vector<Item>{std::unexpected(line_parse("<><><>", 0))});
}

TEST_CASE("dotenv::should_not_parse_illegal_escape") {
  const std::string_view wrong = R"(>\f<)";
  CHECK(parse(std::format("VALUE={}", wrong)) ==
        std::vector<Item>{std::unexpected(line_parse(std::string{wrong}, wrong.find('\\') + 1))});
}

TEST_CASE("dotenv::load_sets_what_is_unset_and_never_overrides") {
  const ScratchTree tree;
  const std::string set_before = unique_name("SET_BEFORE");
  const std::string fresh = unique_name("FRESH");
  const std::string twice = unique_name("TWICE");
  const ScopedVariable before(set_before, std::string{"from the process"});
  const ScopedVariable unset_fresh(fresh, std::nullopt);
  const ScopedVariable unset_twice(twice, std::nullopt);
  tree.write(".env", std::format("{}='from the file'\nexport {}='x y'\n{}=first\n{}=second\n",
                                 set_before, fresh, twice, twice));
  load_dotenv_from(tree.root());
  CHECK(getenv_text(set_before) == "from the process");
  CHECK(getenv_text(fresh) == "x y");
  // The first occurrence wins: the second finds it set.
  CHECK(getenv_text(twice) == "first");
}

TEST_CASE("dotenv::load_searches_parent_directories") {
  const ScratchTree tree;
  const std::string name = unique_name("PARENT");
  const ScopedVariable unset(name, std::nullopt);
  tree.write(".env", std::format("{}=found\n", name));
  // A `.env` that is a directory is passed over.
  std::filesystem::create_directories(tree.root() / "a" / ".env");
  std::filesystem::create_directories(tree.root() / "a" / "b" / "c");
  load_dotenv_from(tree.root() / "a" / "b" / "c");
  CHECK(getenv_text(name) == "found");
}

TEST_CASE("dotenv::load_stops_at_the_nearest_file") {
  const ScratchTree tree;
  const std::string near = unique_name("NEAR");
  const std::string far = unique_name("FAR");
  const ScopedVariable unset_near(near, std::nullopt);
  const ScopedVariable unset_far(far, std::nullopt);
  tree.write(".env", std::format("{}=outer\n", far));
  tree.write("inner/.env", std::format("{}=inner\n", near));
  load_dotenv_from(tree.root() / "inner");
  CHECK(getenv_text(near) == "inner");
  CHECK_FALSE(getenv_text(far).has_value());
}

TEST_CASE("dotenv::load_error_leaves_earlier_variables_set") {
  const ScratchTree tree;
  const std::string first = unique_name("FIRST");
  const std::string after = unique_name("AFTER");
  const ScopedVariable unset_first(first, std::nullopt);
  const ScopedVariable unset_after(after, std::nullopt);
  tree.write(".env", std::format("{}=1\nnot a line\n{}=2\n", first, after));
  load_dotenv_from(tree.root());
  CHECK(getenv_text(first) == "1");
  CHECK_FALSE(getenv_text(after).has_value());
}

TEST_CASE("dotenv::load_skips_a_byte_order_mark") {
  const ScratchTree tree;
  const std::string name = unique_name("BOM");
  const ScopedVariable unset(name, std::nullopt);
  tree.write(".env", std::format("\xEF\xBB\xBF{}=marked\n", name));
  load_dotenv_from(tree.root());
  CHECK(getenv_text(name) == "marked");
}

TEST_CASE("dotenv::load_substitutes_from_earlier_lines_through_the_environment") {
  const ScratchTree tree;
  const std::string base = unique_name("BASE");
  const std::string derived = unique_name("DERIVED");
  const ScopedVariable set_base(base, std::string{"process"});
  const ScopedVariable unset_derived(derived, std::nullopt);
  tree.write(".env", std::format("{0}=file\n{1}=${{{0}}}/x\n", base, derived));
  load_dotenv_from(tree.root());
  CHECK(getenv_text(derived) == "process/x");
}

TEST_CASE("dotenv::load_without_a_file_changes_nothing") {
  const ScratchTree tree;
  std::filesystem::create_directories(tree.root() / "empty");
  CHECK_NOTHROW(load_dotenv_from(tree.root() / "empty"));
}

TEST_CASE("dotenv::load_refuses_a_nul_in_a_value_as_set_var_panics") {
  const ScratchTree tree;
  const std::string name = unique_name("NUL");
  const ScopedVariable unset(name, std::nullopt);
  tree.write(".env", name + "=a" + std::string(1, '\0') + "b\n");
  try {
    load_dotenv_from(tree.root());
    FAIL("no panic");
  } catch (const eros::server::RustPanic& panic) {
    CHECK(std::string_view{panic.what()} ==
          std::format("failed to set environment variable `\"{}\"` to `\"a\\0b\"`: file name "
                      "contained an unexpected NUL byte",
                      name));
    CHECK(panic.location() ==
          "/rustc/48a229ceaefd4985c50990b14116b6d856af0985/library/std/src/env.rs:362:9");
  }
  CHECK_FALSE(getenv_text(name).has_value());
}
