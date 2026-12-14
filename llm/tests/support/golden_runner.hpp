// SPDX-License-Identifier: MIT
#pragma once

// The golden runner: runs the C++ port over the cases of `llm/tests/cases/<area>.jsonl` and
// compares each result with the line the Rust generator wrote to `llm/tests/golden/<area>.jsonl`.
// The case and golden formats are described in `tools/llm-golden/src/case.rs`.

#include "eros/core/json.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::testing {

// What an op may look at besides its input: the golden line of its case, the repository, the
// scratch directory holding the case's `files` (`{{dir}}`), and the origins of the fake providers
// (`{{base}}`, `{{base2}}`) and of a closed port (`{{dead}}`), empty when the case has none.
struct CaseContext {
  const core::Value& golden;
  std::filesystem::path repo_root;
  std::filesystem::path scratch;
  std::string base;
  std::string base2;
  std::string dead;
};

// An op's result: exactly one of a value, or an error `{"kind", "text"?}` (`text` is the whole
// Display text; the golden says how much of it is compared).
struct OpResult {
  std::optional<core::Value> ok;
  std::optional<core::Value> error;
};

OpResult ok(core::Value value);
OpResult error(std::string kind, std::optional<std::string> text = std::nullopt);
// The answer of a `cpp: "refused"` case: error kind `Refused`.
OpResult refused();

// The bytes of standard base64 text, as a case holds raw bytes in `{"b64": ...}`.
std::string decode_base64(std::string_view text);

// Clears every proxy variable (`ALL_PROXY`, `HTTP_PROXY`, `HTTPS_PROXY`, `NO_PROXY`, their
// lower-case names, `REQUEST_METHOD`), then sets the variables of `set` and unsets the ones it
// gives no value; puts the environment back when destroyed. The runner holds one for each case.
class EnvGuard {
public:
  explicit EnvGuard(const std::map<std::string, std::optional<std::string>>& set);
  ~EnvGuard();
  EnvGuard(const EnvGuard&) = delete;
  EnvGuard& operator=(const EnvGuard&) = delete;
  EnvGuard(EnvGuard&&) = delete;
  EnvGuard& operator=(EnvGuard&&) = delete;

private:
  std::vector<std::pair<std::string, std::optional<std::string>>> saved_;
};

using OpFn = std::function<OpResult(const core::Value& input, CaseContext&)>;
using OpTable = std::map<std::string, OpFn, std::less<>>;

// Runs the cases against the goldens, one JSON line each, and returns one message per failure,
// empty when all pass. Failures: ids or order that differ between the two (the goldens must be
// regenerated), an unknown op, a case the runner cannot set up, an op that throws, and a result
// that differs from the golden.
std::vector<std::string> run_cases(const std::vector<std::string>& case_lines,
                                   const std::vector<std::string>& golden_lines,
                                   const OpTable& ops);

// `run_cases` over the files of `area`; each failure fails the Catch2 test.
void run_area(std::string_view area, const OpTable& ops);

} // namespace eros::llm::testing
