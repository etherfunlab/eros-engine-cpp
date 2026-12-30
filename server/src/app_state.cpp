// SPDX-License-Identifier: MIT
#include "app_state.hpp"

#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>

namespace eros::server {

StreamSlotGuard& StreamSlotGuard::operator=(StreamSlotGuard&& other) noexcept {
  if (this != &other) {
    release();
    slots_ = std::move(other.slots_);
    user_id_ = other.user_id_;
  }
  return *this;
}

StreamSlotGuard::~StreamSlotGuard() { release(); }

void StreamSlotGuard::release() {
  if (slots_) {
    std::exchange(slots_, nullptr)->release(user_id_);
  }
}

std::optional<StreamSlotGuard> StreamSlots::try_acquire(core::Uuid user_id, std::uint32_t cap) {
  const std::scoped_lock lock(mutex_);
  std::uint32_t& count = counts_[user_id];
  if (count >= cap) {
    return std::nullopt;
  }
  ++count;
  return StreamSlotGuard{shared_from_this(), user_id};
}

// A count that is already zero stays so, and an entry at zero is removed.
void StreamSlots::release(core::Uuid user_id) {
  const std::scoped_lock lock(mutex_);
  const auto found = counts_.find(user_id);
  if (found == counts_.end()) {
    return;
  }
  if (found->second > 0) {
    --found->second;
  }
  if (found->second == 0) {
    counts_.erase(found);
  }
}

} // namespace eros::server
