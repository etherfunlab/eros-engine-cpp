// SPDX-License-Identifier: MIT
#pragma once

// The random source upstream draws from with `rand` 0.8, reduced to the raw draws the distributions
// it uses are built on. A die maps its draw to its result as rand does, so a scripted source drives
// a test through exactly the values upstream's `StepRng` would.

#include <cstdint>
#include <random>

namespace eros::server {

// rand's `RngCore`, as far as upstream reads it: `next_u32` and `next_u64`.
class Rng {
public:
  Rng() = default;
  Rng(const Rng&) = delete;
  Rng& operator=(const Rng&) = delete;
  Rng(Rng&&) = delete;
  Rng& operator=(Rng&&) = delete;
  virtual ~Rng() = default;

  virtual std::uint32_t next_u32() = 0;
  virtual std::uint64_t next_u64() = 0;
};

// `rng.gen::<f64>()`: rand 0.8's `Standard` for `f64`, one `next_u64` whose top 53 bits are scaled
// into [0, 1). A draw of 0 reads 0.0; a draw of `u64::MAX` reads the largest double below 1.
inline double gen_f64(Rng& rng) {
  constexpr double scale = 1.0 / static_cast<double>(std::uint64_t{1} << 53U);
  return scale * static_cast<double>(rng.next_u64() >> 11U);
}

// `rng.gen::<bool>()`: rand 0.8's `Standard` for `bool`, the sign bit of one `next_u32`.
inline bool gen_bool(Rng& rng) { return static_cast<std::int32_t>(rng.next_u32()) < 0; }

// Upstream's `rand::thread_rng()`: an unseeded source. Its stream is not rand's ChaCha stream; what
// the port keeps is which draws are made, in which order, with which distribution.
class ThreadRng final : public Rng {
public:
  ThreadRng() : engine_(std::random_device{}()) {}

  std::uint32_t next_u32() override { return static_cast<std::uint32_t>(engine_() >> 32U); }
  std::uint64_t next_u64() override { return engine_(); }

private:
  std::mt19937_64 engine_;
};

} // namespace eros::server
