// SPDX-License-Identifier: MIT
#pragma once

// Rust panics of upstream that this executable reproduces: thrown where upstream panics, and
// reported by `main` as Rust 1.98.1's default panic hook reports a panic on the main thread.

#include <stdexcept>
#include <string>
#include <string_view>

namespace eros::server {

// What a Rust process that panics on its main thread exits with.
inline constexpr int kPanicExitStatus = 101;

// A panic: its message and where upstream's binary would report it, `<file>:<line>:<column>`.
class RustPanic : public std::runtime_error {
public:
  RustPanic(const std::string& message, std::string_view location)
      : std::runtime_error(message), location_(location) {}

  [[nodiscard]] const std::string& location() const { return location_; }

private:
  std::string location_;
};

// The default hook's text for `panic` on the main thread with the OS thread id `thread_id`: a
// blank line, `thread 'main' (<id>) panicked at <location>:`, the message, and, when
// `RUST_BACKTRACE` is unset or `0` (`backtrace` as the process has it), the note on how to get a
// backtrace. Any other `RUST_BACKTRACE` asks for a backtrace, which this port cannot write: the
// note is left out and nothing takes its place.
std::string panic_report(const RustPanic& panic, unsigned long long thread_id,
                         const char* backtrace);

// `thread::current_os_id()`: `gettid` on Linux, `pthread_threadid_np` on macOS.
unsigned long long current_os_thread_id();

} // namespace eros::server
