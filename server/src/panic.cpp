// SPDX-License-Identifier: MIT
#include "panic.hpp"

#ifdef __linux__
#include <sys/syscall.h>
#include <unistd.h>
#else
#include <pthread.h>
#endif

#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace eros::server {

std::string panic_report(const RustPanic& panic, unsigned long long thread_id,
                         const char* backtrace) {
  std::string text = std::format("\nthread 'main' ({}) panicked at {}:\n{}\n", thread_id,
                                 panic.location(), panic.what());
  if (backtrace == nullptr || std::string_view{backtrace} == "0") {
    text += "note: run with `RUST_BACKTRACE=1` environment variable to display a backtrace\n";
  }
  return text;
}

unsigned long long current_os_thread_id() {
#ifdef __linux__
  return static_cast<unsigned long long>(::syscall(SYS_gettid));
#else
  std::uint64_t id = 0;
  pthread_threadid_np(nullptr, &id);
  return id;
#endif
}

} // namespace eros::server
