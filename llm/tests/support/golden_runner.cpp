// SPDX-License-Identifier: MIT
#include "support/golden_runner.hpp"

#include "support/fake_provider.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <ranges>
#include <set>
#include <stdexcept>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace eros::llm::testing {

namespace fs = std::filesystem;
using core::Value;

OpResult ok(Value value) { return OpResult{.ok = std::move(value), .error = std::nullopt}; }

OpResult error(std::string kind, std::optional<std::string> text) {
  Value body = Value::object({{"kind", std::move(kind)}});
  if (text) {
    body["text"] = std::move(*text);
  }
  return OpResult{.ok = std::nullopt, .error = std::move(body)};
}

OpResult refused() { return error("Refused"); }

std::string decode_base64(std::string_view text) {
  constexpr std::string_view ALPHABET =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  std::uint32_t buffer = 0;
  int bits = 0;
  for (const char c : text) {
    if (c == '=') {
      break;
    }
    const auto value = ALPHABET.find(c);
    if (value == std::string_view::npos) {
      throw std::invalid_argument("bad base64: " + std::string{text});
    }
    buffer = (buffer << 6U) | static_cast<std::uint32_t>(value);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((buffer >> static_cast<unsigned>(bits)) & 0xFFU));
    }
  }
  return out;
}

namespace {

constexpr std::string_view LOOPBACK = "http://127.0.0.1:";
constexpr std::string_view AT_LINE = " at line ";

// The variables a client reads to find a proxy; a case starts with all of them unset.
constexpr std::array<std::string_view, 9> PROXY_VARS{
    "HTTP_PROXY", "http_proxy", "HTTPS_PROXY", "https_proxy",    "ALL_PROXY",
    "all_proxy",  "NO_PROXY",   "no_proxy",    "REQUEST_METHOD",
};

// A problem with the case itself, not a wrong answer.
struct CaseError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

const Value* field(const Value& object, std::string_view key) {
  const auto found = object.find(std::string{key});
  return found == object.end() ? nullptr : &*found;
}

const std::string& text_of(const Value& value) {
  if (!value.is_string()) {
    throw CaseError("expected a string, found " + value.dump());
  }
  return value.get_ref<const std::string&>();
}

std::string replace_all(std::string text, std::string_view from, std::string_view to) {
  if (from.empty()) {
    return text;
  }
  for (std::size_t at = text.find(from); at != std::string::npos;
       at = text.find(from, at + to.size())) {
    text.replace(at, from.size(), to);
  }
  return text;
}

std::string origin(std::uint16_t port) { return std::string{LOOPBACK} + std::to_string(port); }

std::uint16_t port_of(std::string_view origin_text) {
  const std::string_view digits = origin_text.substr(origin_text.rfind(':') + 1);
  std::uint16_t port = 0;
  std::from_chars(digits.data(), digits.data() + digits.size(), port);
  return port;
}

// A scratch directory tree, removed when destroyed.
class Scratch {
public:
  Scratch() {
    static std::atomic<unsigned> counter{0};
    const auto name =
        "llm-golden-cpp-" + std::to_string(getpid()) + "-" + std::to_string(counter.fetch_add(1));
    const fs::path root = fs::temp_directory_path() / name;
    fs::create_directories(root);
    // The canonical path, so a result that holds a resolved path still reads `{{dir}}`.
    root_ = fs::canonical(root);
  }
  ~Scratch() {
    std::error_code ignored;
    fs::remove_all(root_, ignored);
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  Scratch(Scratch&&) = delete;
  Scratch& operator=(Scratch&&) = delete;

  [[nodiscard]] fs::path subdir(const std::string& name) const {
    fs::path path = root_ / name;
    fs::create_directory(path);
    return path;
  }

private:
  fs::path root_;
};

// The values behind the placeholders of one case.
struct Placeholders {
  std::optional<std::uint16_t> base;
  std::optional<std::uint16_t> base2;
  std::uint16_t dead = 0;
  std::string dir;

  [[nodiscard]] std::string forward(std::string_view text) const {
    std::string out =
        replace_all(replace_all(std::string{text}, "{{dir}}", dir), "{{dead}}", origin(dead));
    if (base) {
      out = replace_all(std::move(out), "{{base}}", origin(*base));
    }
    if (base2) {
      out = replace_all(std::move(out), "{{base2}}", origin(*base2));
    }
    return out;
  }

  // `text` with every origin of a known port, and the scratch directory, put back as their
  // placeholders. An origin is read to the end of its digits, so port 1234 never eats the front
  // of port 12345.
  [[nodiscard]] std::string restore(std::string_view text) const {
    std::string out;
    std::string_view rest = text;
    for (auto at = rest.find(LOOPBACK); at != std::string_view::npos; at = rest.find(LOOPBACK)) {
      out.append(rest.substr(0, at));
      const std::size_t digits_from = at + LOOPBACK.size();
      std::size_t end = digits_from;
      while (end < rest.size() && rest[end] >= '0' && rest[end] <= '9') {
        ++end;
      }
      std::uint16_t port = 0;
      const auto digits = rest.substr(digits_from, end - digits_from);
      const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), port);
      const bool whole = parsed.ec == std::errc{} && parsed.ptr == digits.data() + digits.size();
      if (whole && base == port) {
        out.append("{{base}}");
      } else if (whole && base2 == port) {
        out.append("{{base2}}");
      } else if (whole && dead == port) {
        out.append("{{dead}}");
      } else {
        out.append(rest.substr(at, end - at));
      }
      rest = rest.substr(end);
    }
    out.append(rest);
    return replace_all(std::move(out), dir, "{{dir}}");
  }
};

// `value` with `f` applied to every string and every object key.
template <class F> Value map_strings(const Value& value, const F& f) {
  if (value.is_string()) {
    return Value(f(value.get_ref<const std::string&>()));
  }
  if (value.is_array()) {
    Value out = Value::array();
    for (const auto& item : value) {
      out.push_back(map_strings(item, f));
    }
    return out;
  }
  if (value.is_object()) {
    Value out = Value::object();
    for (const auto& [key, item] : value.items()) {
      out[f(key)] = map_strings(item, f);
    }
    return out;
  }
  return value;
}

// Writes the case's `files` under `dir`: a text string, or `{"b64": ...}` for bytes.
template <class Sub> void write_files(const fs::path& dir, const Value* files, const Sub& sub) {
  if (files == nullptr) {
    return;
  }
  for (const auto& [name, body] : files->items()) {
    const fs::path target = dir / name;
    fs::create_directories(target.parent_path());
    std::ofstream out{target, std::ios::binary};
    if (body.is_string()) {
      out << sub(body.get_ref<const std::string&>());
    } else if (const Value* b64 = field(body, "b64"); b64 != nullptr) {
      out << decode_base64(text_of(*b64));
    } else {
      throw CaseError("file " + name + " is neither text nor {\"b64\": ...}");
    }
    if (!out) {
      throw CaseError("cannot write " + target.string());
    }
  }
}

// Changes the working directory when given one; puts it back when destroyed.
class CwdGuard {
public:
  explicit CwdGuard(const std::optional<fs::path>& to) {
    if (to) {
      old_ = fs::current_path();
      fs::current_path(*to);
    }
  }
  ~CwdGuard() {
    if (old_) {
      std::error_code ignored;
      fs::current_path(*old_, ignored);
    }
  }
  CwdGuard(const CwdGuard&) = delete;
  CwdGuard& operator=(const CwdGuard&) = delete;
  CwdGuard(CwdGuard&&) = delete;
  CwdGuard& operator=(CwdGuard&&) = delete;

private:
  std::optional<fs::path> old_;
};

Value requests_of(const FakeProvider& provider, const Placeholders& placeholders) {
  Value requests = Value::array();
  for (Value request : provider.requests()) {
    request.erase("conn");
    requests.push_back(
        map_strings(request, [&](const std::string& text) { return placeholders.restore(text); }));
  }
  return requests;
}

// Runs one case and returns the golden line the C++ port produces for it.
Value run_one(const Value& the_case, const Value& golden, const OpTable& ops) {
  const std::string& op = text_of(the_case.at("op"));
  const auto entry = ops.find(op);
  if (entry == ops.end()) {
    throw CaseError("unknown op \"" + op + "\"");
  }

  // Declared first so it is destroyed last: the guards and the providers go before it.
  const Scratch scratch;
  const fs::path dir = scratch.subdir("dir");
  std::optional<FakeProvider> fake;
  std::optional<FakeProvider> fake2;
  if (const Value* script = field(the_case, "script"); script != nullptr) {
    fake.emplace(*script);
  }
  if (const Value* script = field(the_case, "script2"); script != nullptr) {
    fake2.emplace(*script);
  }
  // Bound after the providers, so it cannot be one of their ports.
  const std::string dead = dead_base_url();

  Placeholders placeholders;
  if (fake) {
    placeholders.base = fake->port();
  }
  if (fake2) {
    placeholders.base2 = fake2->port();
  }
  placeholders.dead = port_of(dead);
  placeholders.dir = dir.string();

  bool unresolved = false;
  const auto sub = [&](std::string_view text) {
    std::string out = placeholders.forward(text);
    unresolved = unresolved || out.contains("{{base");
    return out;
  };
  const Value input = map_strings(the_case.at("input"), sub);
  std::map<std::string, std::optional<std::string>> env;
  if (const Value* set = field(the_case, "env"); set != nullptr) {
    for (const auto& [name, value] : set->items()) {
      env[name] = value.is_null() ? std::nullopt : std::optional{sub(text_of(value))};
    }
  }
  write_files(dir, field(the_case, "files"), sub);
  if (unresolved) {
    throw CaseError("uses {{base}} or {{base2}} without the script that starts it");
  }

  const EnvGuard env_guard{env};
  std::optional<fs::path> cwd;
  if (const Value* to = field(the_case, "cwd"); to != nullptr) {
    cwd = fs::path{EROS_REPO_ROOT} / text_of(*to);
  }
  const CwdGuard cwd_guard{cwd};

  CaseContext context{
      .golden = golden,
      .repo_root = EROS_REPO_ROOT,
      .scratch = dir,
      .base = fake ? fake->base_url() : "",
      .base2 = fake2 ? fake2->base_url() : "",
      .dead = dead,
  };
  const auto restore = [&](const std::string& text) { return placeholders.restore(text); };
  struct Answer {
    bool is_error;
    Value value;
  };
  const auto call = [&] {
    OpResult result = entry->second(input, context);
    if (result.ok && !result.error) {
      return Answer{.is_error = false, .value = std::move(*result.ok)};
    }
    if (result.error && !result.ok) {
      return Answer{.is_error = true, .value = std::move(*result.error)};
    }
    throw CaseError("the op returned " +
                    std::string{result.ok ? "both an answer and an error" : "nothing"});
  };

  Value line = Value::object({{"id", the_case.at("id")}});
  const Value* check = field(the_case, "check");
  if (check != nullptr && text_of(*check) == "structure") {
    // The distinct values, sorted bytewise by their compact JSON text.
    std::map<std::string, Value> distinct;
    const auto draws = the_case.at("draws").get<std::uint32_t>();
    for (std::uint32_t draw = 0; draw < draws; ++draw) {
      const Answer answer = call();
      if (answer.is_error) {
        throw CaseError("a draw ended in error " + answer.value.dump());
      }
      Value outcome = map_strings(answer.value, restore);
      distinct.emplace(outcome.dump(), std::move(outcome));
    }
    Value outcomes = Value::array();
    for (auto& [text, outcome] : distinct) {
      outcomes.push_back(std::move(outcome));
    }
    line["outcomes"] = std::move(outcomes);
    line["draws"] = draws;
  } else {
    const Answer answer = call();
    line[answer.is_error ? "error" : "ok"] = map_strings(answer.value, restore);
  }
  if (fake) {
    line["requests"] = requests_of(*fake, placeholders);
  }
  if (fake2) {
    line["requests2"] = requests_of(*fake2, placeholders);
  }
  return line;
}

// Texts that contain ` at line ` (serde_json's and toml's position suffix) agree when what comes
// before it does; any other pair of texts must be equal.
bool texts_agree(const std::string& golden, const std::string& actual) {
  const auto in_golden = golden.find(AT_LINE);
  const auto in_actual = actual.find(AT_LINE);
  if (in_golden != std::string::npos && in_actual != std::string::npos) {
    return golden.substr(0, in_golden) == actual.substr(0, in_actual);
  }
  return golden == actual;
}

// Why the error of a case differs from the golden's, or nothing when they agree: the kind must
// be equal, `text` equal (as `texts_agree`), `text_prefix` a prefix of the text; a golden with
// neither leaves the text free.
std::optional<std::string> error_difference(const Value& golden, const Value& actual) {
  const std::string kind = actual.value("kind", "");
  if (golden.value("kind", "") != kind) {
    return "the error kind is " + kind;
  }
  const Value* text = field(actual, "text");
  const Value* expected = field(golden, "text");
  if (expected != nullptr &&
      (text == nullptr || !texts_agree(text_of(*expected), text_of(*text)))) {
    return "the error text differs";
  }
  if (const Value* prefix = field(golden, "text_prefix"); prefix != nullptr) {
    if (text == nullptr || !text_of(*text).starts_with(text_of(*prefix))) {
      return "the error text does not start with the golden's prefix";
    }
  }
  return std::nullopt;
}

std::optional<std::string> structure_difference(const Value& golden, const Value& actual) {
  const Value* allowed = field(golden, "outcomes");
  if (allowed == nullptr || field(golden, "draws") == nullptr ||
      golden.at("draws") != actual.at("draws")) {
    return "the golden holds no outcomes for these draws; regenerate goldens";
  }
  if (actual.at("outcomes").empty()) {
    return "the case drew no outcome";
  }
  for (const char* key : {"requests", "requests2"}) {
    const Value* expected = field(golden, key);
    const Value* got = field(actual, key);
    if ((expected == nullptr) != (got == nullptr) ||
        (expected != nullptr && expected->dump() != got->dump())) {
      return std::string{"the "} + key + " differ: expected " +
             (expected == nullptr ? "none" : expected->dump()) + ", got " +
             (got == nullptr ? "none" : got->dump());
    }
  }
  std::set<std::string> known;
  for (const auto& outcome : *allowed) {
    known.insert(outcome.dump());
  }
  for (const auto& outcome : actual.at("outcomes")) {
    if (!known.contains(outcome.dump())) {
      return "the outcome " + outcome.dump() + " is not among the golden's " + allowed->dump();
    }
  }
  return std::nullopt;
}

// Why `actual` differs from `golden` for `the_case`, or nothing when it passes.
std::optional<std::string> difference(const Value& the_case, const Value& golden,
                                      const Value& actual) {
  if (const Value* check = field(the_case, "check"); check != nullptr) {
    return structure_difference(golden, actual);
  }
  if (const Value* cpp = field(the_case, "cpp"); cpp != nullptr && text_of(*cpp) == "refused") {
    const Value* err = field(actual, "error");
    if (err != nullptr && err->value("kind", "") == "Refused") {
      return std::nullopt;
    }
    return "expected the port to refuse the case, got " + actual.dump();
  }
  Value expected = golden;
  Value got = actual;
  const Value* expected_error = field(golden, "error");
  const Value* got_error = field(actual, "error");
  expected.erase("error");
  got.erase("error");
  if (expected.dump() != got.dump() || (expected_error == nullptr) != (got_error == nullptr)) {
    return "expected " + golden.dump() + ", got " + actual.dump();
  }
  const auto why =
      expected_error == nullptr ? std::nullopt : error_difference(*expected_error, *got_error);
  if (why) {
    return *why + ": expected " + golden.dump() + ", got " + actual.dump();
  }
  return std::nullopt;
}

std::string id_of(const Value& line) {
  const Value* id = field(line, "id");
  return id != nullptr && id->is_string() ? id->get<std::string>() : "?";
}

std::vector<Value> parse_lines(const std::vector<std::string>& lines) {
  std::vector<Value> parsed;
  for (const auto& line : lines) {
    if (line.find_first_not_of(" \t\r\n") != std::string::npos) {
      parsed.push_back(Value::parse(line));
    }
  }
  return parsed;
}

std::vector<std::string> read_lines(const fs::path& path) {
  std::ifstream file{path};
  if (!file) {
    throw std::runtime_error("cannot read " + path.string());
  }
  std::vector<std::string> lines;
  for (std::string line; std::getline(file, line);) {
    lines.push_back(std::move(line));
  }
  return lines;
}

} // namespace

EnvGuard::EnvGuard(const std::map<std::string, std::optional<std::string>>& set) {
  std::vector<std::string> names;
  names.reserve(PROXY_VARS.size() + set.size());
  for (const auto name : PROXY_VARS) {
    names.emplace_back(name);
  }
  for (const auto& entry : set) {
    names.push_back(entry.first);
  }
  for (auto& name : names) {
    const char* old = std::getenv(name.c_str());
    saved_.emplace_back(std::move(name),
                        old == nullptr ? std::nullopt : std::optional<std::string>{old});
  }
  for (const auto name : PROXY_VARS) {
    unsetenv(std::string{name}.c_str());
  }
  for (const auto& [name, value] : set) {
    if (value) {
      setenv(name.c_str(), value->c_str(), 1);
    } else {
      unsetenv(name.c_str());
    }
  }
}

EnvGuard::~EnvGuard() {
  for (const auto& [name, value] : std::views::reverse(saved_)) {
    if (value) {
      setenv(name.c_str(), value->c_str(), 1);
    } else {
      unsetenv(name.c_str());
    }
  }
}

std::vector<std::string> run_cases(const std::vector<std::string>& case_lines,
                                   const std::vector<std::string>& golden_lines,
                                   const OpTable& ops) {
  const std::vector<Value> cases = parse_lines(case_lines);
  const std::vector<Value> goldens = parse_lines(golden_lines);
  for (std::size_t i = 0; i < std::max(cases.size(), goldens.size()); ++i) {
    const std::string have = i < cases.size() ? id_of(cases[i]) : "(none)";
    const std::string held = i < goldens.size() ? id_of(goldens[i]) : "(none)";
    if (have != held) {
      std::string why = "the golden ids differ from the case ids at line ";
      why += std::to_string(i + 1);
      why += " (case " + have;
      why += ", golden " + held;
      why += "); regenerate goldens";
      return {why};
    }
  }

  std::vector<std::string> failures;
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const std::string prefix = "case " + id_of(cases[i]) + ": ";
    try {
      const Value actual = run_one(cases[i], goldens[i], ops);
      if (auto why = difference(cases[i], goldens[i], actual)) {
        failures.push_back(prefix + *why);
      }
    } catch (const std::exception& e) {
      failures.push_back(prefix + e.what());
    }
  }
  return failures;
}

void run_area(std::string_view area, const OpTable& ops) {
  const fs::path root{EROS_REPO_ROOT};
  const std::string file = std::string{area} + ".jsonl";
  const auto cases = read_lines(root / "llm" / "tests" / "cases" / file);
  const auto goldens = read_lines(root / "llm" / "tests" / "golden" / file);
  REQUIRE(!cases.empty());
  for (const auto& failure : run_cases(cases, goldens, ops)) {
    FAIL_CHECK(failure);
  }
}

} // namespace eros::llm::testing
