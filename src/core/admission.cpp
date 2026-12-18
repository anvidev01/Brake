#include "core/admission.h"

namespace brake::core {

double Admission::predicted_wait_us() const {
  if (inflight_ < c_.max_inflight && q_.empty()) return 0;
  double w = static_cast<double>(c_.max_inflight);
  return (static_cast<double>(q_.size()) / w + 0.5) * ewma_service_us_;
}

ArrivalResult Admission::peek(int64_t now, const Item& it) const {
  ArrivalResult r{Verdict::Queued, false};
  double remaining = static_cast<double>(it.deadline_abs_us - now);
  bool expired = remaining <= 0;
  bool est_reject = c_.deadline_aware && have_service_ && remaining < predicted_wait_us() + ewma_service_us_;
  r.would_reject_deadline = expired || est_reject;
  // Expired requests are never processed, even in shadow mode; estimate-based rejects are
  // enforced unless shadow mode (measurement only).
  if (expired || (est_reject && !c_.shadow)) { r.verdict = Verdict::ShedDeadline; return r; }
  if (inflight_ < c_.max_inflight && q_.empty()) { r.verdict = Verdict::RunNow; return r; }
  if (q_.size() >= c_.queue_cap) { r.verdict = Verdict::ShedQueueFull; return r; }
  return r;
}

ArrivalResult Admission::on_arrival(int64_t now, const Item& in) {
  ArrivalResult r = peek(now, in);
  Item it = in;
  it.enqueued_us = now;
  if (r.verdict == Verdict::RunNow) {
    ++inflight_;
    ewma_wait_us_ += c_.alpha * (0.0 - ewma_wait_us_);  // no wait observed
  } else if (r.verdict == Verdict::Queued) {
    q_.push_back(it);
  }
  return r;
}

std::optional<Item> Admission::pop_runnable(int64_t now, std::vector<Item>& expired) {
  // Drop everything already expired at the old end first: bounded work, never processed.
  while (!q_.empty() && q_.front().deadline_abs_us <= now) {
    expired.push_back(q_.front());
    q_.pop_front();
  }
  while (inflight_ < c_.max_inflight && !q_.empty()) {
    bool newest = lifo_active();
    Item it = newest ? q_.back() : q_.front();
    if (newest) q_.pop_back(); else q_.pop_front();
    if (it.deadline_abs_us <= now) { expired.push_back(it); continue; }
    ++inflight_;
    ewma_wait_us_ += c_.alpha * (static_cast<double>(now - it.enqueued_us) - ewma_wait_us_);
    return it;
  }
  return std::nullopt;
}

void Admission::on_complete(int64_t service_us) {
  if (inflight_ > 0) --inflight_;
  double s = static_cast<double>(service_us);
  if (!have_service_) { ewma_service_us_ = s; have_service_ = true; }
  else ewma_service_us_ += c_.alpha * (s - ewma_service_us_);
}

}  // namespace brake::core
