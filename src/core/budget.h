#pragma once
// Service-wide retry budget (spec 4.1): ratio-based, per egress sidecar and destination, local only.
#include <cstdint>
#include <vector>

#include "util/clock.h"

namespace brake::core {

// Sliding window (1 s slots). Retries allowed while
//   withdrawals_in_window < min_per_sec * window_s + ratio * deposits_in_window.
// Every original request deposits; every retry withdraws one.
class RatioBudget {
 public:
  RatioBudget(const Clock& clock, double ratio = 0.1, int window_s = 10, double min_per_sec = 1.0);
  void deposit();
  bool try_withdraw();     // consumes one unit if available
  double available() const;

 private:
  struct Slot {
    int64_t sec = -1;
    uint64_t deposits = 0, withdrawals = 0;
  };
  void sweep() const;
  const Clock& clock_;
  double ratio_, min_per_sec_;
  int window_s_;
  mutable std::vector<Slot> slots_;
};

}  // namespace brake::core
