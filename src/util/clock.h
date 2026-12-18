#pragma once
#include <chrono>
#include <cstdint>

namespace brake {

// Injected time source (microseconds, monotonic). Pure logic never reads the OS clock directly.
class Clock {
 public:
  virtual ~Clock() = default;
  virtual int64_t now_us() const = 0;
};

class SteadyClock final : public Clock {
 public:
  int64_t now_us() const override {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }
};

class ManualClock final : public Clock {
 public:
  int64_t now_us() const override { return t_; }
  void advance_us(int64_t d) { t_ += d; }
  void set_us(int64_t t) { t_ = t; }

 private:
  int64_t t_ = 0;
};

}  // namespace brake
