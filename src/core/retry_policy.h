#pragma once
// Retry strategies B0-B5 and K1-K3 behind one interface (spec section 6). Pure logic: no I/O,
// time via injected Clock, randomness via injected uniform [0,1) source.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "core/safe_retry.h"
#include "util/clock.h"

namespace brake::core {

struct RetryParams {
  int max_attempts = 3;                 // naive/B-style policies: total attempts per request
  int64_t backoff_base_us = 20000;      // B2
  int64_t backoff_cap_us = 1000000;     // B2
  double svc_ratio = 0.1;               // K2/K3/K4: service-wide ratio
  int svc_window_s = 10;
  double svc_min_per_sec = 1.0;
  int local_budget_cap = 4;             // K1/K3/K4: clamp on per-request budget
  int64_t min_attempt_us = 20000;       // deadline must cover at least this much for a retry
  double grpc_max_tokens = 10, grpc_token_ratio = 0.1;  // B3
  double adaptive_k = 2.0;              // B4
  int adaptive_window_s = 30;
};

struct RetryCtx {
  std::string_view method;
  bool has_idempotency_key = false;
  int attempts_made = 0;          // attempts already sent (>= 1 when deciding a retry)
  int budget_remaining = 0;       // per-request units left at this hop
  int64_t remaining_us = 0;       // time left on the deadline
  int64_t est_attempt_us = 0;     // estimated duration of one more attempt (0 = unknown)
  bool is_edge = false;
};

enum class DenyReason { None, NotRetryable, Unsafe, Deadline, RequestBudget, ServiceBudget,
                        MaxAttempts, NotAllowedHere, Throttled };

struct Decision {
  bool retry = false;
  int64_t delay_us = 0;
  bool spend_request_unit = false;  // engine decrements the per-request budget
  DenyReason deny = DenyReason::None;
};

class RetryPolicy {
 public:
  virtual ~RetryPolicy() = default;
  virtual std::string name() const = 0;
  // Called once per original request arriving at this egress.
  virtual void on_original_request() {}
  // Called before every attempt (including the first). false => reject locally (B4 only).
  virtual bool allow_attempt() { return true; }
  virtual void on_attempt_result(const AttemptResult&) {}
  // Called after a failed attempt.
  virtual Decision on_failure(const RetryCtx&, const AttemptResult&) = 0;
  // Policy-specific: should the engine spend/propagate the per-request budget header? (K1/K3/K4)
  virtual bool uses_request_budget() const { return false; }
  // Brake policies gate retries on the propagated deadline; baselines ignore deadlines.
  virtual bool respects_deadline() const { return false; }
};

using Uniform = std::function<double()>;  // uniform in [0,1)

// names: b0 b1 b2 b3 b4 b5 k1 k2 k3 k4. For b5, is_edge selects who retries.
std::unique_ptr<RetryPolicy> make_policy(const std::string& name, const RetryParams& p,
                                         const Clock& clock, Uniform rng, bool is_edge);

}  // namespace brake::core
