// SPDX-License-Identifier: MIT
#include "eros/llm/error.hpp"

#include "eros/llm/failure.hpp"
#include "eros/llm/http_error.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <string>
#include <variant>

namespace eros::llm::error {

std::string to_string(const LlmError& e) {
  struct Display {
    std::string operator()(const LlmError::Http& http) const {
      return "http transport error: " + http::to_string(http._0);
    }
    std::string operator()(const LlmError::Status& status) const {
      return "non-success status " + http::status_display(status._0) + ": " +
             openrouter::to_string(status._1);
    }
    std::string operator()(const LlmError::Decode& decode) const {
      return "response decode error: " + to_string(decode._0);
    }
    std::string operator()(const LlmError::TomlDecode& toml) const {
      return "toml parse error: " + toml._0;
    }
    std::string operator()(const LlmError::Io& io) const { return "io error: " + io._0; }
    std::string operator()(const LlmError::Config& config) const {
      return "config error: " + config._0;
    }
    std::string operator()(const LlmError::Provider& provider) const {
      return "provider error: " + openrouter::to_string(provider._0);
    }
    std::string operator()(const LlmError::StreamParse& parse) const {
      return "openrouter stream parse error: " + parse._0;
    }
    std::string operator()(const LlmError::Stream& stream) const {
      return "openrouter stream transport error: " + stream._0;
    }
    std::string operator()(const LlmError::Garbled& garbled) const {
      return "openrouter: model " + garbled.model + " returned byte-BPE garbled output";
    }
    // The last failure rides along with the count: a bare count tells an operator nothing about
    // why the turn died.
    std::string operator()(const LlmError::Chain& chain) const {
      return "openrouter: all " + std::to_string(chain.failures.size()) +
             " candidates failed; last: " +
             (chain.failures.empty() ? std::string{"(none)"}
                                     : failure::to_string(chain.failures.back()));
    }
  };
  return std::visit(Display{}, e.value);
}

} // namespace eros::llm::error
