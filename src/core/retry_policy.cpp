#include "core/retry_policy.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "core/budget.h"

namespace brake::core {
namespace {

Decision deny(DenyReason r) { Decision d; d.deny = r; return d; }
Decision allow(int64_t delay = 0, bool spend = false) {
  Decision d; d.retry = true; d.delay_us = delay; d.spend_request_unit = spend; return d;
}

// B0
class NoRetry final : public RetryPolicy {
 public:
  std::string name() const override { return "b0"; }
  Decision on_failure(const RetryCtx&, const AttemptResult&) override { return deny(DenyReason::NotAllowedHere); }
};

// B1 / B5 (edge only) / B2 (backoff): fixed attempts, retry any failure, ignore budgets/deadlines.
class Naive final : public RetryPolicy {
 public:
  Naive(std::string n, const RetryParams& p, Uniform rng, bool jitter, bool active)
      : name_(std::move(n)), p_(p), rng_(std::move(rng)), jitter_(jitter), active_(active) {}
  std::string name() const override { return name_; }
  Decision on_failure(const RetryCtx& c, const AttemptResult& r) override {
    if (!active_) return deny(DenyReason::NotAllowedHere);
    if (c.attempts_made >= p_.max_attempts) return deny(DenyReason::MaxAttempts);
    if (!naive_retryable(r)) return deny(DenyReason::NotRetryable);
    int64_t delay = 0;
    if (jitter_) {
      double cap = std::min<double>(static_cast<double>(p_.backoff_cap_us),
                                    static_cast<double>(p_.backoff_base_us) * std::pow(2.0, c.attempts_made - 1));
      delay = static_cast<int64_t>(rng_() * cap);  // full jitter
    }
    return allow(delay);
  }
 private:
  std::string name_;
  RetryParams p_;
  Uniform rng_;
  bool jitter_, active_;
};

// B3: gRPC retry throttling (per-destination token bucket, threshold = max/2).
class GrpcThrottle final : public RetryPolicy {
 public:
  explicit GrpcThrottle(const RetryParams& p) : p_(p), tokens_(p.grpc_max_tokens) {}
  std::string name() const override { return "b3"; }
  void on_attempt_result(const AttemptResult& r) override {
    if (r.success()) tokens_ = std::min(p_.grpc_max_tokens, tokens_ + p_.grpc_token_ratio);
    else tokens_ = std::max(0.0, tokens_ - 1.0);
  }
  Decision on_failure(const RetryCtx& c, const AttemptResult& r) override {
    if (c.attempts_made >= p_.max_attempts) return deny(DenyReason::MaxAttempts);
    if (!naive_retryable(r)) return deny(DenyReason::NotRetryable);
    if (tokens_ <= p_.grpc_max_tokens / 2) return deny(DenyReason::Throttled);
    return allow();
  }
 private:
  RetryParams p_;
  double tokens_;
};

// B4: Google SRE client-side adaptive throttling. Rejects attempts locally with probability
// max(0, (requests - K*accepts)/(requests + 1)) over a sliding window.
class AdaptiveThrottle final : public RetryPolicy {
 public:
  AdaptiveThrottle(const RetryParams& p, const Clock& c, Uniform rng)
      : p_(p), clock_(c), rng_(std::move(rng)), slots_(static_cast<size_t>(p.adaptive_window_s)) {}
  std::string name() const override { return "b4"; }
  bool allow_attempt() override {
    auto [req, acc] = totals();
    double pr = std::max(0.0, (req - p_.adaptive_k * acc) / (req + 1.0));
    bool reject = rng_() < pr;
    slot().requests++;  // rejected attempts count as requests (SRE book)
    return !reject;
  }
  void on_attempt_result(const AttemptResult& r) override { if (r.success()) slot().accepts++; }
  Decision on_failure(const RetryCtx& c, const AttemptResult& r) override {
    if (c.attempts_made >= p_.max_attempts) return deny(DenyReason::MaxAttempts);
    if (r.kind == OutcomeKind::LocalReject) return deny(DenyReason::Throttled);
    if (!naive_retryable(r)) return deny(DenyReason::NotRetryable);
    return allow();
  }
 private:
  struct Slot { int64_t sec = -1; double requests = 0, accepts = 0; };
  Slot& slot() {
    int64_t s = clock_.now_us() / 1000000;
    Slot& x = slots_[static_cast<size_t>(s % p_.adaptive_window_s)];
    if (x.sec != s) x = Slot{s, 0, 0};
    return x;
  }
  std::pair<double, double> totals() {
    int64_t now = clock_.now_us() / 1000000;
    double r = 0, a = 0;
    for (auto& s : slots_) if (s.sec > now - p_.adaptive_window_s) { r += s.requests; a += s.accepts; }
    return {r, a};
  }
  RetryParams p_;
  const Clock& clock_;
  Uniform rng_;
  std::vector<Slot> slots_;
};

// K1/K2/K3(/K4): Brake. Order of checks: safe -> deadline -> per-request budget -> service-wide
// (consumed last so a denial elsewhere never wastes a token).
class Brake final : public RetryPolicy {
 public:
  Brake(std::string n, const RetryParams& p, const Clock& c, bool use_req, bool use_svc)
      : name_(std::move(n)), p_(p), use_req_(use_req), use_svc_(use_svc),
        svc_(c, p.svc_ratio, p.svc_window_s, p.svc_min_per_sec) {}
  std::string name() const override { return name_; }
  bool uses_request_budget() const override { return use_req_; }
  bool respects_deadline() const override { return true; }
  void on_original_request() override { if (use_svc_) svc_.deposit(); }
  Decision on_failure(const RetryCtx& c, const AttemptResult& r) override {
    if (r.kind == OutcomeKind::Response && !r.shed && r.status < 500) return deny(DenyReason::NotRetryable);
    if (!brake_retry_safe(c.method, c.has_idempotency_key, r))
      return deny((r.kind == OutcomeKind::Response && r.shed) ? DenyReason::NotRetryable : DenyReason::Unsafe);
    int64_t need = std::max(p_.min_attempt_us, c.est_attempt_us);
    if (c.remaining_us < need) return deny(DenyReason::Deadline);
    if (use_req_ && c.budget_remaining <= 0) return deny(DenyReason::RequestBudget);
    if (use_svc_ && !svc_.try_withdraw()) return deny(DenyReason::ServiceBudget);
    return allow(0, use_req_);
  }
 private:
  std::string name_;
  RetryParams p_;
  bool use_req_, use_svc_;
  RatioBudget svc_;
};

}  // namespace

std::unique_ptr<RetryPolicy> make_policy(const std::string& n, const RetryParams& p, const Clock& c,
                                         Uniform rng, bool is_edge) {
  if (n == "b0") return std::make_unique<NoRetry>();
  if (n == "b1") return std::make_unique<Naive>("b1", p, rng, false, true);
  if (n == "b2") return std::make_unique<Naive>("b2", p, rng, true, true);
  if (n == "b3") return std::make_unique<GrpcThrottle>(p);
  if (n == "b4") return std::make_unique<AdaptiveThrottle>(p, c, rng);
  if (n == "b5") return std::make_unique<Naive>("b5", p, rng, false, is_edge);
  if (n == "k1") return std::make_unique<Brake>("k1", p, c, true, false);
  if (n == "k2") return std::make_unique<Brake>("k2", p, c, false, true);
  if (n == "k3" || n == "k4") return std::make_unique<Brake>(n, p, c, true, true);
  return nullptr;
}

}  // namespace brake::core
