// SPDX-License-Identifier: MIT
// `byte_bpe.*`: detection and repair of byte-level-BPE garble.

#include "eros/llm/byte_bpe.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

namespace eros::llm::testing {

namespace {

OpTable byte_bpe_ops() {
  OpTable ops;
  ops["byte_bpe.looks_byte_garbled"] = [](const core::Value& input, CaseContext&) {
    return ok(byte_bpe::looks_byte_garbled(input.get_ref<const std::string&>()));
  };
  ops["byte_bpe.repair_byte_bpe"] = [](const core::Value& input, CaseContext&) {
    return ok(byte_bpe::repair_byte_bpe(input.get_ref<const std::string&>()));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::byte_bpe") { run_area("byte_bpe", byte_bpe_ops()); }

} // namespace eros::llm::testing
