// SPDX-License-Identifier: MIT
#pragma once

// Incremental `clean_response` of the trimmed reply. The non-streaming client gates and serves
// `clean_response(raw.trim())` (fence strip, surrounding-quote strip, trim). A streaming consumer
// that must stay byte-identical to that feeds chunks in here and may emit only `stable()`: the
// longest prefix of the final cleaned text that no later chunk can change. At the end of the
// stream `full_clean()` is the batch text.

#include <string>
#include <string_view>

namespace eros::llm::stream_clean {

class StreamCleaner {
public:
  // `chunk` is valid UTF-8, as upstream's `&str`.
  void push(std::string_view chunk);

  // `clean_response(trim(everything pushed so far))`. Authoritative only at the end of the stream;
  // before that it is a moving target that `stable()` protects against.
  [[nodiscard]] std::string full_clean() const;

  // The prefix of the final cleaned text that no later chunk can change. Three things can still
  // move the tail: trailing white space and quote runs are trimmed at the end of the stream, a
  // trailing backtick run may turn out to be a closing (or splitting) fence, and inside an
  // unterminated opening-fence line everything is still a potential language tag.
  [[nodiscard]] std::string stable() const;

private:
  std::string acc_;
};

} // namespace eros::llm::stream_clean
