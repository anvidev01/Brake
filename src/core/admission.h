#pragma once
// Deadline-aware admission control with a bounded queue (spec 4.3). Pure logic.
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

namespace brake::core {

struct Item {
  uint64_t id = 0;
  int64_t deadline_abs_us = 0;
  int64_t enqueued_us = 0;
};

enum class Sched { Fifo, AdaptiveLifo };

struct AdmissionConfig {
  int max_inflight = 8;               // = app worker count
  size_t queue_cap = 64;
  Sched sched = Sched::Fifo;
  bool deadline_aware = true;
  bool shadow = false;                // measure would-be deadline rejects without enforcing them
  double alpha = 0.2;                 // EWMA smoothing
  int64_t lifo_threshold_us = 20000;  // switch to newest-first when EWMA queue wait exceeds this
};

enum class Verdict { RunNow, Queued, ShedQueueFull, ShedDeadline };

struct ArrivalResult {
  Verdict verdict;
  bool would_reject_deadline = false;  // deadline-aware estimate said reject (also set in shadow mode)
};

class Admission {
 public:
  explicit Admission(AdmissionConfig c) : c_(c) {}

  // Same decision as on_arrival without changing state (used to shed before reading the body).
  ArrivalResult peek(int64_t now_us, const Item& it) const;
  // RunNow increments inflight: the caller must start the request and later call on_complete.
  ArrivalResult on_arrival(int64_t now_us, const Item& it);
  // Next runnable item if capacity allows. Expired items met on the way are appended to `expired`
  // (they are never processed). Increments inflight when returning an item.
  std::optional<Item> pop_runnable(int64_t now_us, std::vector<Item>& expired);
  // Request finished (success or not). service_us: time from start to finish.
  void on_complete(int64_t service_us);
  // Free an inflight slot without a service-time sample (request vanished before it ran).
  void release_slot() { if (inflight_ > 0) --inflight_; }

  size_t queue_len() const { return q_.size(); }
  int inflight() const { return inflight_; }
  double est_service_us() const { return ewma_service_us_; }
  double est_queue_wait_us() const { return ewma_wait_us_; }
  double predicted_wait_us() const;
  bool lifo_active() const { return c_.sched == Sched::AdaptiveLifo && ewma_wait_us_ > static_cast<double>(c_.lifo_threshold_us); }
  const AdmissionConfig& config() const { return c_; }

 private:
  AdmissionConfig c_;
  std::deque<Item> q_;
  int inflight_ = 0;
  double ewma_service_us_ = 0, ewma_wait_us_ = 0;
  bool have_service_ = false;
};

}  // namespace brake::core
