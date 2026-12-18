#include "core/budget.h"

namespace brake::core {

RatioBudget::RatioBudget(const Clock& c, double ratio, int window_s, double min_per_sec)
    : clock_(c), ratio_(ratio), min_per_sec_(min_per_sec), window_s_(window_s),
      slots_(static_cast<size_t>(window_s)) {}

void RatioBudget::sweep() const {
  int64_t now_s = clock_.now_us() / 1000000;
  for (auto& s : slots_)
    if (s.sec >= 0 && s.sec <= now_s - window_s_) s = Slot{};
}

void RatioBudget::deposit() {
  sweep();
  int64_t now_s = clock_.now_us() / 1000000;
  Slot& s = slots_[static_cast<size_t>(now_s % window_s_)];
  if (s.sec != now_s) s = Slot{now_s, 0, 0};
  s.deposits++;
}

double RatioBudget::available() const {
  sweep();
  uint64_t d = 0, w = 0;
  for (auto& s : slots_) { d += s.deposits; w += s.withdrawals; }
  return min_per_sec_ * window_s_ + ratio_ * static_cast<double>(d) - static_cast<double>(w);
}

bool RatioBudget::try_withdraw() {
  if (available() < 1.0) return false;
  int64_t now_s = clock_.now_us() / 1000000;
  Slot& s = slots_[static_cast<size_t>(now_s % window_s_)];
  if (s.sec != now_s) s = Slot{now_s, 0, 0};
  s.withdrawals++;
  return true;
}

}  // namespace brake::core
