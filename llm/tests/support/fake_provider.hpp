// SPDX-License-Identifier: MIT
#pragma once

// The fake model provider of `tools/fake-provider/fake_provider.py` as a test fixture, and a
// synchronous client to talk to it.

#include "eros/core/json.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <sys/types.h>

namespace eros::llm::testing {

// A fake provider process serving `script` ({"rules": [...]}) on a port the kernel picks. The
// destructor kills and reaps it.
class FakeProvider {
public:
  // `tls` serves HTTPS with the test certificate of `tools/fake-provider/testdata` (CA `ca.pem`).
  // Throws std::runtime_error when the process does not report its port.
  explicit FakeProvider(const core::Value& script, bool tls = false);
  ~FakeProvider();
  FakeProvider(const FakeProvider&) = delete;
  FakeProvider& operator=(const FakeProvider&) = delete;
  FakeProvider(FakeProvider&&) = delete;
  FakeProvider& operator=(FakeProvider&&) = delete;

  [[nodiscard]] std::uint16_t port() const { return port_; }

  // `http://127.0.0.1:<port>`, `https://` under TLS.
  [[nodiscard]] std::string base_url() const;

  // Every request received so far, oldest first, as the provider logged it: `{method, path,
  // headers, body, conn}`.
  [[nodiscard]] std::vector<core::Value> requests() const;

private:
  void stop() noexcept;

  pid_t pid_ = -1;
  int stdout_fd_ = -1;
  std::uint16_t port_ = 0;
  bool tls_;
  std::filesystem::path work_;
};

// `http://127.0.0.1:<port>` of a port that was bound and closed, so nothing listens on it.
std::string dead_base_url();

struct PostResult {
  unsigned status;
  std::string body;
};

// POSTs `body` as JSON to `url` (http, or https verified against the fake provider's CA) and
// returns the status and the body text. Throws boost::system::system_error on a transport error.
PostResult post_json(std::string_view url, const core::Value& body);

} // namespace eros::llm::testing
