// SPDX-License-Identifier: MIT
#include "support/fake_provider.hpp"
#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using eros::core::Value;
using namespace eros::llm::testing;

namespace {

namespace fs = std::filesystem;

std::string read_text(const std::string& path) {
  std::ifstream in{path, std::ios::binary};
  return {std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

// Ops that show what the runner set up around them.
OpTable probe_ops() {
  OpTable ops;
  ops["probe.echo"] = [](const Value& input, CaseContext&) { return ok(input); };
  ops["probe.error"] = [](const Value& input, CaseContext&) {
    return error(input.at("kind"), input.contains("text")
                                       ? std::optional<std::string>{input.at("text")}
                                       : std::nullopt);
  };
  ops["probe.refuse"] = [](const Value&, CaseContext&) { return refused(); };
  ops["probe.throw"] = [](const Value&, CaseContext&) -> OpResult {
    throw std::runtime_error("boom");
  };
  ops["probe.nothing"] = [](const Value&, CaseContext&) { return OpResult{}; };
  // 0, 1, 2, 0, 1, 2, ...
  ops["probe.cycle"] = [](const Value&, CaseContext&) {
    static std::atomic<int> next{0};
    return ok(next.fetch_add(1) % 3);
  };
  // The values of the environment variables named in the input, null for unset.
  ops["probe.env"] = [](const Value& input, CaseContext&) {
    Value values = Value::array();
    for (const auto& name : input) {
      const char* value = std::getenv(name.get<std::string>().c_str());
      values.push_back(value == nullptr ? Value(nullptr) : Value(std::string{value}));
    }
    return ok(values);
  };
  // The last component of the working directory.
  ops["probe.cwd"] = [](const Value&, CaseContext&) {
    return ok(fs::current_path().filename().string());
  };
  ops["probe.read_text"] = [](const Value& input, CaseContext&) {
    const std::string text = read_text(input.get<std::string>());
    return ok(Value::object({{"text", text}, {"has_origin", text.contains("http://127.0.0.1:")}}));
  };
  ops["probe.read_bytes"] = [](const Value& input, CaseContext&) {
    Value bytes = Value::array();
    for (const char c : read_text(input.get<std::string>())) {
      bytes.push_back(static_cast<unsigned char>(c));
    }
    return ok(bytes);
  };
  ops["probe.post"] = [](const Value& input, CaseContext&) {
    return ok(post_json(input.at("url").get<std::string>(), input.at("body")).status);
  };
  return ops;
}

std::vector<std::string> run(const std::string& the_case, const std::string& golden) {
  return run_cases({the_case}, {golden}, probe_ops());
}

} // namespace

TEST_CASE("golden_runner::a matching case passes") {
  const auto failures =
      run(R"({"id":"a","op":"probe.echo","input":{"z":[1,2.5,-3,1.0,true,null,"é"],"a":{}}})",
          R"({"id":"a","ok":{"a":{},"z":[1,2.5,-3,1.0,true,null,"é"]}})");
  REQUIRE(failures.empty());
}

TEST_CASE("golden_runner::numbers compare by kind, not by spelling") {
  const std::string echo = R"({"id":"a","op":"probe.echo","input":)";
  REQUIRE(run(echo + R"(1.5})", R"({"id":"a","ok":1.50})").empty());
  REQUIRE(run(echo + R"(100.0})", R"({"id":"a","ok":1e2})").empty());
  REQUIRE(run(echo + R"(1.0})", R"({"id":"a","ok":1})").size() == 1);
  REQUIRE(run(echo + R"(1})", R"({"id":"a","ok":1.0})").size() == 1);
}

TEST_CASE("golden_runner::a mismatch names the case and holds both dumps") {
  const auto failures = run(R"({"id":"the.case","op":"probe.echo","input":"got"})",
                            R"({"id":"the.case","ok":"want"})");
  REQUIRE(failures.size() == 1);
  REQUIRE_THAT(failures[0], ContainsSubstring("case the.case"));
  REQUIRE_THAT(failures[0], ContainsSubstring(R"("ok":"want")"));
  REQUIRE_THAT(failures[0], ContainsSubstring(R"("ok":"got")"));
}

TEST_CASE("golden_runner::each failing case is reported once") {
  const std::string a = R"({"id":"a","op":"probe.echo","input":1})";
  const std::string b = R"({"id":"b","op":"probe.echo","input":2})";
  const std::string c = R"({"id":"c","op":"probe.echo","input":3})";
  const std::string wrong_a = R"({"id":"a","ok":9})";
  const std::string right_b = R"({"id":"b","ok":2})";
  const std::string wrong_c = R"({"id":"c","ok":9})";
  const auto failures = run_cases({a, b, c}, {wrong_a, right_b, wrong_c}, probe_ops());
  REQUIRE(failures.size() == 2);
  REQUIRE_THAT(failures[0], ContainsSubstring("case a"));
  REQUIRE_THAT(failures[1], ContainsSubstring("case c"));
}

TEST_CASE("golden_runner::ids and order must equal the goldens'") {
  const std::string a = R"({"id":"a","op":"probe.echo","input":1})";
  const std::string b = R"({"id":"b","op":"probe.echo","input":1})";
  const std::string ga = R"({"id":"a","ok":1})";
  const std::string gb = R"({"id":"b","ok":1})";
  REQUIRE(run_cases({a, b}, {ga, gb}, probe_ops()).empty());
  const auto swapped = run_cases({a, b}, {gb, ga}, probe_ops());
  const auto fewer = run_cases({a, b}, {ga}, probe_ops());
  const auto more = run_cases({a}, {ga, gb}, probe_ops());
  for (const auto* failures : {&swapped, &fewer, &more}) {
    REQUIRE(failures->size() == 1);
    REQUIRE_THAT((*failures)[0], ContainsSubstring("regenerate goldens"));
  }
}

TEST_CASE("golden_runner::a case the runner cannot run is a failure of that case") {
  const auto unknown = run(R"({"id":"a","op":"no.such_op","input":1})", R"({"id":"a","ok":1})");
  REQUIRE(unknown.size() == 1);
  REQUIRE_THAT(unknown[0], ContainsSubstring("case a: unknown op \"no.such_op\""));

  const auto thrown = run(R"({"id":"a","op":"probe.throw","input":1})", R"({"id":"a","ok":1})");
  REQUIRE(thrown.size() == 1);
  REQUIRE_THAT(thrown[0], ContainsSubstring("case a: boom"));

  const auto nothing = run(R"({"id":"a","op":"probe.nothing","input":1})", R"({"id":"a","ok":1})");
  REQUIRE(nothing.size() == 1);
  REQUIRE_THAT(nothing[0], ContainsSubstring("the op returned nothing"));
}

TEST_CASE("golden_runner::an error needs the kind and the text the golden holds") {
  const auto err = [](const std::string& kind, const std::string& text) {
    return R"({"id":"a","op":"probe.error","input":{"kind":")" + kind + R"(","text":")" + text +
           R"("}})";
  };
  const auto golden = [](const std::string& error) {
    return R"({"id":"a","error":)" + error + "}";
  };

  SECTION("text is compared whole") {
    const auto want = golden(R"({"kind":"Timeout","text":"took too long"})");
    REQUIRE(run(err("Timeout", "took too long"), want).empty());
    REQUIRE(run(err("Timeout", "took too short"), want).size() == 1);
    REQUIRE(run(err("Other", "took too long"), want).size() == 1);
  }
  SECTION("text that carries a position is compared up to it") {
    const auto want = golden(R"({"kind":"Decode","text":"bad value at line 1 column 7"})");
    REQUIRE(run(err("Decode", "bad value at line 3 column 20"), want).empty());
    REQUIRE(run(err("Decode", "other value at line 1 column 7"), want).size() == 1);
    REQUIRE(run(err("Decode", "bad value"), want).size() == 1);
  }
  SECTION("text_prefix is a prefix of the text") {
    const auto want = golden(R"({"kind":"Toml","text_prefix":"bad toml: "})");
    REQUIRE(run(err("Toml", "bad toml: expected '=' at line 2"), want).empty());
    REQUIRE(run(err("Toml", "bad xml: expected"), want).size() == 1);
  }
  SECTION("a golden with neither leaves the text free") {
    const auto want = golden(R"({"kind":"Io"})");
    REQUIRE(run(err("Io", "whatever the system says"), want).empty());
    REQUIRE(run(err("Other", "whatever the system says"), want).size() == 1);
  }
  SECTION("an answer is not an error") {
    REQUIRE(run(err("Io", "x"), R"({"id":"a","ok":1})").size() == 1);
    REQUIRE(run(R"({"id":"a","op":"probe.echo","input":1})", golden(R"({"kind":"Io"})")).size() ==
            1);
  }
}

TEST_CASE("golden_runner::a refused case passes only when the port refuses") {
  const std::string golden = R"({"id":"a","ok":"upstream accepts"})";
  const std::string refused_case = R"({"id":"a","op":"probe.refuse","input":1,"cpp":"refused"})";
  REQUIRE(run(refused_case, golden).empty());

  const auto accepted = run(R"({"id":"a","op":"probe.echo","input":1,"cpp":"refused"})", golden);
  REQUIRE(accepted.size() == 1);
  REQUIRE_THAT(accepted[0], ContainsSubstring("refuse"));

  // Without `cpp`, a refusal is just a wrong answer.
  REQUIRE(run(R"({"id":"a","op":"probe.refuse","input":1})", golden).size() == 1);
}

TEST_CASE("golden_runner::a structure case needs every outcome in the golden set") {
  const std::string structure =
      R"({"id":"a","op":"probe.cycle","input":null,"check":"structure","draws":7})";
  REQUIRE(run(structure, R"({"id":"a","outcomes":[0,1,2],"draws":7})").empty());
  // A golden set may hold more than the draws reached.
  REQUIRE(run(structure, R"({"id":"a","outcomes":[0,1,2,3],"draws":7})").empty());

  const auto outside = run(structure, R"({"id":"a","outcomes":[0,1],"draws":7})");
  REQUIRE(outside.size() == 1);
  REQUIRE_THAT(outside[0], ContainsSubstring("outcome 2 is not among"));

  const auto stale = run(structure, R"({"id":"a","outcomes":[0,1,2],"draws":50})");
  REQUIRE(stale.size() == 1);
  REQUIRE_THAT(stale[0], ContainsSubstring("regenerate goldens"));

  const auto errors =
      run(R"({"id":"a","op":"probe.error","input":{"kind":"X"},"check":"structure","draws":3})",
          R"({"id":"a","outcomes":[],"draws":3})");
  REQUIRE(errors.size() == 1);
  REQUIRE_THAT(errors[0], ContainsSubstring("a draw ended in error"));
}

TEST_CASE("golden_runner::a structure case with no draws fails") {
  const auto none =
      run(R"({"id":"a","op":"probe.cycle","input":null,"check":"structure","draws":0})",
          R"({"id":"a","outcomes":[],"draws":0})");
  REQUIRE(none.size() == 1);
  REQUIRE_THAT(none[0], ContainsSubstring("no outcome"));
}

TEST_CASE("golden_runner::a structure case compares the requests a provider received") {
  const std::string body = R"({"model":"m","messages":[{"role":"user","content":"hi"}]})";
  const std::string request =
      R"({"body":)" + body +
      R"(,"headers":{"content-type":"application/json"},"method":"POST","path":"/v1/chat/completions"})";
  const std::string structure =
      R"({"id":"a","op":"probe.post","input":{"url":"{{base}}/v1/chat/completions","body":)" +
      body + R"(},"script":{"rules":[]},"check":"structure","draws":2})";
  const std::string golden = R"({"id":"a","outcomes":[200],"draws":2,"requests":[)";
  const std::string both = request + "," + request;
  REQUIRE(run(structure, golden + both + "]}").empty());

  const auto wrong = run(structure, golden + request + "]}");
  REQUIRE(wrong.size() == 1);
  REQUIRE_THAT(wrong[0], ContainsSubstring("requests"));

  const auto missing = run(structure, R"({"id":"a","outcomes":[200],"draws":2})");
  REQUIRE(missing.size() == 1);
  REQUIRE_THAT(missing[0], ContainsSubstring("requests"));
}

TEST_CASE("golden_runner::placeholders go in and come back out") {
  const std::string input =
      R"(["{{base}}/a","{{base2}}/b","{{dead}}/c","{{dir}}/d",{"{{base}}":1}])";
  const auto failures = run(R"({"id":"a","op":"probe.echo","input":)" + input +
                                R"(,"script":{"rules":[]},"script2":{"rules":[]}})",
                            R"({"id":"a","ok":)" + input + R"(,"requests":[],"requests2":[]})");
  REQUIRE(failures.empty());
}

TEST_CASE("golden_runner::an origin is read to the end of its digits") {
  // The digit after the port makes it another port, which is not the provider's.
  const auto failures =
      run(R"({"id":"a","op":"probe.echo","input":"{{base}}9","script":{"rules":[]}})",
          R"({"id":"a","ok":"{{base}}9","requests":[]})");
  REQUIRE(failures.size() == 1);
}

TEST_CASE("golden_runner::a base placeholder needs the script that starts it") {
  const auto one =
      run(R"({"id":"a","op":"probe.echo","input":"{{base}}"})", R"({"id":"a","ok":1})");
  REQUIRE(one.size() == 1);
  REQUIRE_THAT(one[0], ContainsSubstring("without the script"));
  const auto two = run(R"({"id":"a","op":"probe.echo","input":"{{base2}}","script":{"rules":[]}})",
                       R"({"id":"a","ok":1})");
  REQUIRE(two.size() == 1);
  REQUIRE_THAT(two[0], ContainsSubstring("without the script"));
}

TEST_CASE("golden_runner::the requests a provider received are the result's") {
  const std::string body = R"({"model":"m","messages":[{"role":"user","content":"hi"}]})";
  const std::string request =
      R"({"body":)" + body +
      R"(,"headers":{"content-type":"application/json"},"method":"POST","path":"/v1/chat/completions"})";
  const auto failures =
      run(R"({"id":"a","op":"probe.post","input":{"url":"{{base}}/v1/chat/completions","body":)" +
              body + R"(},"script":{"rules":[]}})",
          R"({"id":"a","ok":200,"requests":[)" + request + "]}");
  REQUIRE(failures.empty());

  // A golden with a different request list is a mismatch.
  REQUIRE(
      run(R"({"id":"a","op":"probe.post","input":{"url":"{{base}}/v1/chat/completions","body":)" +
              body + R"(},"script":{"rules":[]}})",
          R"({"id":"a","ok":200,"requests":[]})")
          .size() == 1);
}

TEST_CASE("golden_runner::the environment is the case's own and comes back") {
  setenv("HTTP_PROXY", "http://proxy.invalid:1", 1);
  unsetenv("HTTPS_PROXY");
  unsetenv("LLM_GOLDEN_PROBE");
  const auto failures = run(
      R"({"id":"a","op":"probe.env","input":["HTTPS_PROXY","HTTP_PROXY","LLM_GOLDEN_PROBE"],
          "script":{"rules":[]},"env":{"HTTPS_PROXY":"{{base}}","LLM_GOLDEN_PROBE":"v"}})",
      R"({"id":"a","ok":["{{base}}",null,"v"],"requests":[]})");
  REQUIRE(failures.empty());
  const char* restored = std::getenv("HTTP_PROXY");
  REQUIRE(restored != nullptr);
  REQUIRE(std::string_view{restored} == "http://proxy.invalid:1");
  REQUIRE(std::getenv("HTTPS_PROXY") == nullptr);
  REQUIRE(std::getenv("LLM_GOLDEN_PROBE") == nullptr);
  unsetenv("HTTP_PROXY");
}

TEST_CASE("golden_runner::a null value unsets a variable and the machine's value comes back") {
  setenv("LLM_GOLDEN_PROBE", "machine", 1);
  setenv("LLM_GOLDEN_PROBE_EMPTY", "machine", 1);
  unsetenv("LLM_GOLDEN_PROBE_ABSENT");
  const auto failures = run(
      R"({"id":"a","op":"probe.env",
          "input":["LLM_GOLDEN_PROBE","LLM_GOLDEN_PROBE_EMPTY","LLM_GOLDEN_PROBE_ABSENT"],
          "env":{"LLM_GOLDEN_PROBE":null,"LLM_GOLDEN_PROBE_EMPTY":"","LLM_GOLDEN_PROBE_ABSENT":null}})",
      R"({"id":"a","ok":[null,"",null]})");
  REQUIRE(failures.empty());
  const char* restored = std::getenv("LLM_GOLDEN_PROBE");
  REQUIRE(restored != nullptr);
  REQUIRE(std::string_view{restored} == "machine");
  const char* restored_empty = std::getenv("LLM_GOLDEN_PROBE_EMPTY");
  REQUIRE(restored_empty != nullptr);
  REQUIRE(std::string_view{restored_empty} == "machine");
  REQUIRE(std::getenv("LLM_GOLDEN_PROBE_ABSENT") == nullptr);
  unsetenv("LLM_GOLDEN_PROBE");
  unsetenv("LLM_GOLDEN_PROBE_EMPTY");
}

TEST_CASE("golden_runner::files are written with their placeholders filled") {
  const auto failures = run(
      R"({"id":"a","op":"probe.read_text","input":"{{dir}}/a/b.toml","script":{"rules":[]},
          "files":{"a/b.toml":"x = \"{{base}}\"\n"}})",
      R"({"id":"a","ok":{"has_origin":true,"text":"x = \"{{base}}\"\n"},"requests":[]})");
  REQUIRE(failures.empty());

  const auto bytes = run(
      R"({"id":"a","op":"probe.read_bytes","input":"{{dir}}/c.bin","files":{"c.bin":{"b64":"/wA="}}})",
      R"({"id":"a","ok":[255,0]})");
  REQUIRE(bytes.empty());
}

TEST_CASE("golden_runner::the working directory is repo relative and comes back") {
  const fs::path before = fs::current_path();
  REQUIRE(
      run(R"({"id":"a","op":"probe.cwd","input":null,"cwd":"tools"})", R"({"id":"a","ok":"tools"})")
          .empty());
  REQUIRE(fs::current_path() == before);
}

TEST_CASE("golden_runner::every case starts in a fresh scratch directory") {
  const std::string write =
      R"({"id":"a","op":"probe.read_text","input":"{{dir}}/x","files":{"x":"one"}})";
  const std::string read = R"({"id":"b","op":"probe.read_text","input":"{{dir}}/x"})";
  const std::string wrote = R"({"id":"a","ok":{"has_origin":false,"text":"one"}})";
  const std::string found = R"({"id":"b","ok":{"has_origin":false,"text":""}})";
  const auto failures = run_cases({write, read}, {wrote, found}, probe_ops());
  REQUIRE(failures.empty());
}
